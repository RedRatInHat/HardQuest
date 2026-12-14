// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Quests/Types/QuestRewardContext.h"
#include "Events/QuestGiverRegisteredEvent.h"
#include "QuestReceipt.generated.h"

/** A foreign Blueprint event must reach an actual subscriber once. */
UCLASS()
class UCompatibilityReceipt final : public UObject
{
	GENERATED_BODY()
public:
	int32 Calls = 0;
	TArray<FGameplayTag> Declarations;

	void ObserveRegistration(FGameplayTag, const FQuestGiverRegisteredEvent& Event)
	{
		Declarations.Add(Event.GetQuestTag());
	}

	UFUNCTION()
	void Receive(FQuestRewardContext Grant) { ++Calls; }
};
