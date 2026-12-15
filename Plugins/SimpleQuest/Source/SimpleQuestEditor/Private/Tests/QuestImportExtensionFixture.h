// SPDX-License-Identifier: MIT
#pragma once
#include "Graph/QuestlineGraphSchema.h"
#include "Nodes/QuestlineNode_Step.h"
#include "QuestImportExtensionFixture.generated.h"

UCLASS(Transient, Hidden, HideDropdown)
class UQuestImportExtensionStep : public UQuestlineNode_Step
{
	GENERATED_BODY()
public:
	static inline TFunction<void()> OnWrite;
	virtual void PostEditChangeProperty(FPropertyChangedEvent& Event) override
	{
		if (Event.GetPropertyName() == TEXT("NumberOfElements") && OnWrite) OnWrite();
		Super::PostEditChangeProperty(Event);
	}
	virtual void AllocateDefaultPins() override
	{
		Super::AllocateDefaultPins();
		CreatePin(EGPD_Output, TEXT("QuestPrerequisite"), TEXT("ConditionOut"));
		CreatePin(EGPD_Output, TEXT("ProjectFlow"), TEXT("Go"));
		CreatePin(EGPD_Input, TEXT("ProjectFlow"), TEXT("Receive"));
	}
};

UCLASS(Transient)
class UQuestImportExtensionSchema : public UQuestlineGraphSchema
{
	GENERATED_BODY()
public:
	virtual const FPinConnectionResponse CanCreateConnection(const UEdGraphPin* A, const UEdGraphPin* B) const override
	{
		if (A && B && A->Direction != B->Direction && A->GetOwningNode() != B->GetOwningNode())
		{
			const auto Type = (A->Direction == EGPD_Input ? A : B)->PinType.PinCategory;
			if (Type == TEXT("QuestPrerequisite") || Type == TEXT("ProjectFlow"))
				return FPinConnectionResponse(CONNECT_RESPONSE_MAKE, FText::GetEmpty());
		}
		return Super::CanCreateConnection(A,B);
	}
};
