// SPDX-License-Identifier: MIT
#pragma once
#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"

struct FQuestExportMarker;

// Readers take the same lease as writers. A journal always means undo,
// including a crash after the marker copy but before commit.
class FQuestExportTransaction final
{
public:
    explicit FQuestExportTransaction(FString Folder);
    ~FQuestExportTransaction();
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
    bool RollBack(FString& Error);
};
