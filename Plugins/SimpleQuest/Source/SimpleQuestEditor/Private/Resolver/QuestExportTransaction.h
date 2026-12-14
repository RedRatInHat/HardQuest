// SPDX-License-Identifier: MIT
#pragma once
#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"

struct FQuestExportMarker;

// A reader sees the last committed version under a lease. Only writers repair disk state.
class FQuestExportTransaction final
{
public:
    explicit FQuestExportTransaction(FString Folder);
    ~FQuestExportTransaction();
    struct FReadView
    {
        FString MarkerFolder;
        TMap<FString, FString> Paths;
    };
    bool OpenForRead(FReadView& View, FString& Error);
    bool Open(FString& Error);
    bool Publish(const TMap<FString, FString>& Files, const FQuestExportMarker& Old,
        FQuestExportMarker& Next, int32& Removed, FString& Error);
#if WITH_DEV_AUTOMATION_TESTS
    TFunction<bool(int32)> Interrupt;
#endif
private:
    FString Dir, Journal, Key;
    TUniquePtr<FSystemWideCriticalSection> Lease;
    bool bHeld = false;
    bool bWritable = false;
    bool Acquire(FString& Error);
    bool Inspect(FString& Work, TArray<FString>& Names, FString& Error) const;
    bool RollBack(FString& Error);
};
