// SPDX-License-Identifier: MIT
#pragma once

#include "Events/QuestEndedEvent.h"
#include "Events/QuestDeactivatedEvent.h"
#include "Events/QuestTriggerDeactivatedEvent.h"
#include "Components/QuestGiverComponent.h"
#include "Events/QuestBlockedEvent.h"
#include "Events/QuestProgressEvent.h"
#include "Events/QuestResolutionRecordedEvent.h"
#include "Events/QuestStartedEvent.h"
#include "GameplayTagContainer.h"
#include "Objectives/CountingQuestObjective.h"
#include "Nodes/QuestlineNode_Step.h"
#include "QuestEditingTestNode.generated.h"

struct FWorldStateFactAddedEvent;
struct FWorldStateFactRemovedEvent;
struct FQuestGivenEvent;
struct FQuestUnblockedEvent;
UCLASS(Transient)
class UQuestEditingStartObserver : public UObject
{
	GENERATED_BODY()
public:
	TFunction<void()> FirstStart;
	TFunction<void()> OnAvailability;
	UFUNCTION()
	void OnOffersChanged(FGiveAvailabilityChange Change)
	{
		++OffersChanged;
		auto Action = MoveTemp(OnAvailability);
		if (Action) Action();
	}
	UFUNCTION()
	void OnObservedActivation(FGameplayTag Tag, FGameplayTag Channel, FQuestEventPayload Payload, FQuestPrereqStatus Status) { RunOnce(); }

	int32 Starts = 0;
	int32 OffersChanged = 0;
	UFUNCTION()
	void OnObservedStart(FGameplayTag Tag, FGameplayTag Channel, FQuestEventPayload Payload, AActor* Giver) { ++Starts; RunOnce(); }
	TArray<FGameplayTag> AddedFacts;
	TArray<FGameplayTag> RemovedFacts;
	TArray<TPair<FGameplayTag, TWeakObjectPtr<AActor>>> QuestGives;
	TFunction<void(const FQuestGivenEvent&)> OnGiveRequest;

	UFUNCTION()
	void OnQuestGiven(FGameplayTag Tag, FQuestEventPayload Payload)
	{
		QuestGives.Emplace(Tag, Payload.Instigator);
		RunOnce();
	}

	void ObserveGiveRequest(FGameplayTag, const FQuestGivenEvent& Event)
	{
		if (OnGiveRequest) OnGiveRequest(Event);
	}

	UFUNCTION()
	void OnFactAdded(FGameplayTag Fact, bool bCatchUp) { AddedFacts.Add(Fact); RunOnce(); }

	UFUNCTION()
	void OnFactRemoved(FGameplayTag Fact) { RemovedFacts.Add(Fact); }

	FQuestDeactivatedEvent LastDeactivation;
	void ObserveDeactivation(FGameplayTag, const FQuestDeactivatedEvent& Event) { LastDeactivation = Event; }

	FQuestEventPayload LastStarted;
	void Observe(FGameplayTag, const FQuestStartedEvent& Event)
	{
		LastStarted = Event.Payload;
		++Starts;
		RunOnce();
	}

	UFUNCTION()
	void OnTriggerRemoved(FGameplayTag Tag, FGameplayTag Channel, FQuestTriggerDeactivatedEvent Event) { RunOnce(); }
	int32 TriggerFeedback = 0;
	void CountFeedback(FGameplayTag, const FInstancedStruct&) { ++TriggerFeedback; }

	void ObserveEnded(FGameplayTag, const FQuestEndedEvent&)
	{
		RunOnce();
	}

	void ObserveResolution(FGameplayTag, const FQuestResolutionRecordedEvent&)
	{
		RunOnce();
	}

	void ObserveFact(FGameplayTag, const FWorldStateFactAddedEvent&)
	{
		RunOnce();
	}

	void ObserveFactRemoved(FGameplayTag, const FWorldStateFactRemovedEvent&)
	{
		RunOnce();
	}

	void ObserveBlocked(FGameplayTag, const FQuestBlockedEvent&)
	{
		RunOnce();
	}

	void ObserveUnblocked(FGameplayTag, const FQuestUnblockedEvent&)
	{
		RunOnce();
	}

private:
	void RunOnce()
	{
		auto Action = MoveTemp(FirstStart);
		if (Action) Action();
	}
};
