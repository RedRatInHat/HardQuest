// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "QuestRunToken.generated.h"

class UQuestlineGraph;
class UQuestManagerSubsystem;

/** Lifetime of one registered run in the current session. An unstamped external signal has no run owner. */
USTRUCT()
struct FQuestRunToken
{
    GENERATED_BODY()

private:
    friend class UQuestManagerSubsystem;

    UPROPERTY(Transient)
    TWeakObjectPtr<UQuestlineGraph> Root;

    UPROPERTY(Transient)
    uint64 Run = 0;

    UPROPERTY(Transient)
    uint64 Session = 0;

    UPROPERTY(Transient)
    bool bCaptured = false;
};
