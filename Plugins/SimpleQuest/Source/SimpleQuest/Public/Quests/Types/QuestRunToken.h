// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "QuestRunToken.generated.h"

class UQuestlineGraph;
class UQuestManagerSubsystem;
class UQuestStep;

/** The entire synchronous operation, including listeners and nested actions, blocks a partial snapshot. */
class SIMPLEQUEST_API FQuestStateChange
{
public:
	explicit FQuestStateChange(UQuestManagerSubsystem* InManager);
	~FQuestStateChange();
	FQuestStateChange(const FQuestStateChange&) = delete;
	FQuestStateChange& operator=(const FQuestStateChange&) = delete;
private:
	UQuestManagerSubsystem* Manager;
};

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

    // A step may restart without restarting its root.
    UPROPERTY(Transient)
    TWeakObjectPtr<UQuestStep> Step;

    UPROPERTY(Transient)
    uint64 Activation = 0;
};

using FQuestDispatchTargets = TArray<TPair<FGameplayTag, FQuestRunToken>>;
