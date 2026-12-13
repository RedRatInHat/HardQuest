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

    // Bind the recovery record to the complete old file set and the proposed ownership marker.
    // No destination is touched if even one original cannot be authenticated.
    bool DescribeBackup(const FString& Work, const FString& Token, FString& Out)
    {
        const FString Before = Work / TEXT("before");
        TArray<FString> Files = QuestExportFilesIn(Before);
        Files.Sort();
        Out = Token;
        auto Include = [&](const FString& Name, const FString& Path)
        {
            TArray<uint8> Bytes;
            if (!FFileHelper::LoadFileToArray(Bytes, *Path)) return false;
            FSHAHash Digest;
            FSHA1::HashBuffer(Bytes.GetData(), Bytes.Num(), Digest.Hash);
            Out += TEXT("\n") + Digest.ToString() + TEXT(" ") + Name;
            return true;
        };
        for (const FString& Name : Files) if (!Include(Name, Before / Name)) return false;
        return Include(TEXT("next"), Work / TEXT("next") / GQuestExportMarkerName);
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

bool FQuestExportTransaction::Open(FString& Error)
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
    return RollBack(Error);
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

bool FQuestExportTransaction::RollBack(FString& Error)
{
    IFileManager& IO = IFileManager::Get();
    if (!IO.FileExists(*Journal)) return true;
    Error = TEXT("Incomplete publication. Keep journal and recovery copies at ") + Journal;
    FString Token;
    FGuid Id;
    if (!FFileHelper::LoadFileToString(Token, *Journal) || !FGuid::ParseExact(Token, EGuidFormats::Digits, Id)) return false;
    const FString Work = Dir + TEXT(".quest-") + Token;
    const FString Before = Work / TEXT("before");
    FQuestExportMarker Next;
    if (!ReadQuestExportMarker(Work / TEXT("next"), Next) || !Next.bOwned ||
        !IO.DirectoryExists(*Before) || !IO.FileExists(*(Work / TEXT("ready")))) return false;
    // Replay from copies, never consume the only backup. Repeating this after
    // a second interruption has the same effect, including absent old files.
    FString Manifest, Observed;
    if (!FFileHelper::LoadFileToString(Manifest, *(Work / TEXT("ready"))) ||
        !QuestPublication::DescribeBackup(Work, Token, Observed) || Observed != Manifest) return false;
    TArray<FString> Names = QuestExportFilesIn(Before);
    Names.Remove(GQuestExportMarkerName);
    for (const FString& File : Next.Files) Names.AddUnique(File);
    for (const FString& File : Names) if (!QuestPublication::ValidName(File)) return false;
    Names.Add(GQuestExportMarkerName);
    for (const FString& File : Names)
    {
        const FString Saved = Before / File;
        const FString Dest = Dir / File;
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
    if (!bHeld || Files.IsEmpty() || !IO.MakeDirectory(*Dir, true))
    {
        Error = TEXT("Cannot prepare export to ") + Dir;
        return false;
    }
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
