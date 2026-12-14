// SPDX-License-Identifier: MIT
#include "Resolver/QuestExportTransaction.h"
#include "Resolver/QuestDataFormatIO.h"
#include "Resolver/QuestExportOutput.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"

namespace QuestPublication
{
    FCriticalSection Guard;
    TSet<FString> Held;
    bool ValidName(const FString& Name)
    {
        return !Name.IsEmpty() && FPaths::ValidatePath(Name) && Name == FPaths::GetCleanFilename(Name)
            && !Name.Equals(GQuestExportMarkerName, ESearchCase::IgnoreCase)
            && !Name.Contains(TEXT(":")) && !Name.EndsWith(TEXT(".")) && Name == Name.TrimStartAndEnd();
    }

    // Cover both images, including the marker. Staged data is evidence of ownership too.
    bool DescribeBackup(const FString& Work, const FString& Token, FString& Out)
    {
        Out = Token;
        for (const TCHAR* Image : {TEXT("before"), TEXT("next")})
        {
            const FString Dir = Work / Image;
            auto Files = QuestExportFilesIn(Dir);
            Files.Sort();
            for (const auto& Name : Files)
            {
                TArray<uint8> Bytes;
                if (!FFileHelper::LoadFileToArray(Bytes, *(Dir / Name))) return false;
                FSHAHash Hash;
                FSHA1::HashBuffer(Bytes.GetData(), Bytes.Num(), Hash.Hash);
                Out += FString::Printf(TEXT("\n%s %s/%s"), *Hash.ToString(), Image, *Name);
            }
        }
        return true;
    }

    bool MatchesImage(const FString& Path, const FString& Image)
    {
        auto& IO = IFileManager::Get();
        if (IO.DirectoryExists(*Path)) return false;
        const bool HasImage = IO.FileExists(*Image);
        if (!IO.FileExists(*Path)) return !HasImage;
        if (!HasImage) return false;
        TArray<uint8> Actual, Expected;
        return FFileHelper::LoadFileToArray(Actual, *Path) && FFileHelper::LoadFileToArray(Expected, *Image)
            && Actual == Expected;
    }

    bool Copy(const FString& From, const FString& To)
    {
        return IFileManager::Get().Copy(*To, *From, true, false, false) == COPY_OK;
    }
}

FQuestExportTransaction::FQuestExportTransaction(FString Folder)
    : Dir(FPaths::ConvertRelativePathToFull(Folder))
{
    FPaths::NormalizeDirectoryName(Dir);
    Journal = Dir + TEXT(".quest-pending");
    Key = TEXT("QuestPublication-") + FMD5::HashAnsiString(*Dir.ToLower());
}

bool FQuestExportTransaction::Acquire(FString& Error)
{
    {
        FScopeLock Lock(&QuestPublication::Guard);
        if (!QuestPublication::Held.Contains(Key))
        {
            Lease = MakeUnique<FSystemWideCriticalSection>(Key);
            if (Lease->IsValid())
            {
                QuestPublication::Held.Add(Key);
                bHeld = true;
            }
        }
    }
    if (!bHeld)
    {
        Error = TEXT("Export folder already in use: ") + Dir;
        return false;
    }
    Error.Reset();
    return true;
}

bool FQuestExportTransaction::OpenForRead(FReadView& View, FString& Error)
{
    FString Work;
    TArray<FString> Names;
    bWritable = false;
    if (!Acquire(Error) || !Inspect(Work, Names, Error)) return false;
    View = {};
    View.MarkerFolder = Work.IsEmpty() ? Dir : Work / TEXT("before");
    // Only the journal's write set is virtualized. New files are hidden until commit,
    // removed files read from the backup, unrelated files come from the live folder.
    TSet<FString> Reserved;
    for (const auto& Name : Names)
    {
        Reserved.Add(Name.ToLower());
        const auto Prior = View.MarkerFolder / Name;
        if (IFileManager::Get().FileExists(*Prior)) View.Paths.Add(Name, Prior);
    }
    TArray<FString> Live;
    IFileManager::Get().FindFiles(Live, *(Dir / TEXT("*")), true, false);
    for (const auto& Name : Live)
        if (!Reserved.Contains(Name.ToLower())) View.Paths.Add(Name, Dir / Name);
    return true;
}

bool FQuestExportTransaction::Open(FString& Error)
{
    bWritable = Acquire(Error) && RollBack(Error);
    return bWritable;
}

FQuestExportTransaction::~FQuestExportTransaction()
{
    if (bHeld)
    {
        FScopeLock Lock(&QuestPublication::Guard);
        Lease.Reset();
        QuestPublication::Held.Remove(Key);
    }
}

bool FQuestExportTransaction::Inspect(FString& Work, TArray<FString>& Names, FString& Error) const
{
    IFileManager& IO = IFileManager::Get();
    if (!IO.FileExists(*Journal)) return true;
    Error = TEXT("Incomplete publication. Keep journal and recovery copies at ") + Journal;
    FString Token;
    FGuid Id;
    if (!FFileHelper::LoadFileToString(Token, *Journal) || !FGuid::ParseExact(Token, EGuidFormats::Digits, Id)) return false;
    Work = Dir + TEXT(".quest-") + Token;
    const FString Before = Work / TEXT("before");
    FQuestExportMarker Next;
    if (!ReadQuestExportMarker(Work / TEXT("next"), Next) || !Next.bOwned ||
        !IO.DirectoryExists(*Before) || !IO.FileExists(*(Work / TEXT("ready")))) return false;
    // Replay from copies, never consume the only backup. Repeating this after
    // a second interruption has the same effect, including absent old files.
    FString Manifest, Observed;
    if (!FFileHelper::LoadFileToString(Manifest, *(Work / TEXT("ready"))) ||
        !QuestPublication::DescribeBackup(Work, Token, Observed) || !Observed.Equals(Manifest, ESearchCase::CaseSensitive)) return false;
    Names = QuestExportFilesIn(Before);
    Names.Remove(GQuestExportMarkerName);
    for (const FString& File : Next.Files) Names.AddUnique(File);
    for (const FString& File : Names) if (!QuestPublication::ValidName(File)) return false;
    Names.Add(GQuestExportMarkerName);
    // Reject the whole recovery before the first write if any destination belongs to someone else.
    for (const FString& Name : Names)
    {
        const auto Current = Dir / Name;
        if (!QuestPublication::MatchesImage(Current, Before / Name) &&
            !QuestPublication::MatchesImage(Current, Work / TEXT("next") / Name))
        {
            Error = TEXT("Recovery conflict at ") + Current + TEXT(". Keep the edits and the journal at ") + Journal;
            return false;
        }
    }
    Error.Reset();
    return true;
}

bool FQuestExportTransaction::RollBack(FString& Error)
{
    FString Work;
    TArray<FString> Names;
    if (!Inspect(Work, Names, Error)) return false;
    if (Work.IsEmpty()) return true;
    Error = TEXT("Recovery incomplete. Keep ") + Journal;
    auto& IO = IFileManager::Get();
    const FString Before = Work / TEXT("before");
    for (const FString& File : Names)
    {
        const FString Saved = Before / File;
        const FString Dest = Dir / File;
        if (QuestPublication::MatchesImage(Dest, Saved)) continue;
        if (!QuestPublication::MatchesImage(Dest, Work / TEXT("next") / File)) return false;
        if (IO.FileExists(*Saved))
        {
            if (!QuestPublication::Copy(Saved, Dest)) return false;
        }
        else if (!IO.Delete(*Dest, false, false, true)) return false;
    }
    if (!IO.Delete(*Journal, true)) return false;
    IO.DeleteDirectory(*Work, false, true);
    Error.Reset();
    return true;
}

bool FQuestExportTransaction::Publish(const TMap<FString, FString>& Files, const FQuestExportMarker& Old,
    FQuestExportMarker& Next, int32& Removed, FString& Error)
{
    IFileManager& IO = IFileManager::Get();
    if (!bWritable || Files.IsEmpty() || !IO.MakeDirectory(*Dir, true))
    {
        Error = TEXT("Cannot prepare export to ") + Dir;
        return false;
    }
    bWritable = false; // Publishing consumes this one validated writer lease.
    TSet<FString> Owned, Output;
    for (const FString& Name : Old.Files)
    {
        if (!QuestPublication::ValidName(Name)) { Error = TEXT("Invalid marker entry: ") + Name; return false; }
        Owned.Add(Name.ToLower());
    }
    Files.GetKeys(Next.Files);
    Next.Files.Sort();
    for (const FString& Name : Next.Files)
    {
        if (!QuestPublication::ValidName(Name) || Output.Contains(Name.ToLower()) ||
            IO.DirectoryExists(*(Dir / Name)) || (IO.FileExists(*(Dir / Name)) && !Owned.Contains(Name.ToLower())))
        {
            Error = TEXT("Invalid or unowned destination: ") + Name;
            return false;
        }
        Output.Add(Name.ToLower());
    }

    const FString Token = FGuid::NewGuid().ToString();
    const FString Work = Dir + TEXT(".quest-") + Token;
    const FString Before = Work / TEXT("before"), After = Work / TEXT("next");
    Error = TEXT("Cannot stage complete export or backup for ") + Dir;
    if (IO.DirectoryExists(*Work) || !IO.MakeDirectory(*Before, true)) return false;
    bool bPrepared = false;
    ON_SCOPE_EXIT { if (!bPrepared) IO.DeleteDirectory(*Work, false, true); };
    FString Why;
    if (!QuestDataFormatIO::WriteFilesToFolder(Files, After, Why) || !WriteQuestExportMarker(After, Next)) return false;
    TArray<FString> Previous = Old.Files;
    Previous.Add(GQuestExportMarkerName);
    for (const FString& Name : Previous)
    {
        const FString File = Dir / Name;
        if (IO.FileExists(*File) && (IO.IsReadOnly(*File) || !QuestPublication::Copy(File, Before / Name))) return false;
    }
    const FString Ready = Work / TEXT("ready");
    FString Manifest;
    const FString Pending = Work / TEXT("pending");
    if (!QuestPublication::DescribeBackup(Work, Token, Manifest) ||
        !FFileHelper::SaveStringToFile(Manifest, *Ready) || !FFileHelper::SaveStringToFile(Token, *Pending) ||
        !IO.Move(*Journal, *Pending, false, false, false, true)) return false;
    bPrepared = true;
    auto Abort = [&]()
    {
        if (RollBack(Error)) Error = TEXT("Export failed. Previous files restored in ") + Dir;
        return false;
    };
    Removed = 0;
    for (const FString& Name : Old.Files)
    {
        if (!IO.FileExists(*(Dir / Name))) continue;
        if (!Output.Contains(Name.ToLower()) && !IO.Delete(*(Dir / Name), true)) return Abort();
        ++Removed;
    }
    TArray<FString> Ordered = Next.Files;
    Ordered.Add(GQuestExportMarkerName);
    for (int32 Index = 0; Index < Ordered.Num(); ++Index)
    {
#if WITH_DEV_AUTOMATION_TESTS
        if (Interrupt && Interrupt(Index)) return false;
#endif
        const FString& Name = Ordered[Index];
        if (!QuestPublication::Copy(After / Name, Dir / Name)) return Abort();
    }
    if (!IO.Delete(*Journal, true)) return Abort();
    bPrepared = false;
    Error.Reset();
    return true;
}
