// SPDX-License-Identifier: MIT
#pragma once

#include "Events/QuestProgressEvent.h"
#include "Events/QuestStartedEvent.h"
#include "Nodes/QuestlineNode_Step.h"
#include "QuestEditingTestNode.generated.h"

/** Extension node with no editor/menu registration. Its identity must stay unique across a cut. */
UCLASS(Transient, NotBlueprintable, Hidden, HideDropdown)
class UQuestEditingTestNode : public UQuestlineNode_Step
{
	GENERATED_BODY()
public:
	virtual bool CanDuplicateNode() const override { return false; }
};

UCLASS(Transient)
class UQuestEditingProgressObserver : public UObject
{
	GENERATED_BODY()
public:
	int32 Reports = 0;
	FQuestEventPayload Progress;

	void Observe(FGameplayTag, const FQuestProgressEvent& Event)
	{
		++Reports;
		Progress = Event.Payload;
	}
};

UCLASS(Transient)
class UQuestEditingStartObserver : public UObject
{
	GENERATED_BODY()
public:
	TFunction<void()> FirstStart;

	void Observe(FGameplayTag, const FQuestStartedEvent&)
	{
		auto Action = MoveTemp(FirstStart);
		if (Action) Action();
	}
};
