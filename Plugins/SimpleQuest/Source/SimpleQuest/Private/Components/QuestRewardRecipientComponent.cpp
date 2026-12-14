// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Components/QuestRewardRecipientComponent.h"

#include "Subsystems/QuestManagerSubsystem.h"
#include "GameFramework/Actor.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"

void UQuestRewardRecipientComponent::BeginPlay()
{
	Super::BeginPlay();
	if (auto* GI = GetWorld()->GetGameInstance())
		if (auto* Manager = GI->GetSubsystem<UQuestManagerSubsystem>()) Manager->RegisterRecipient(*this, true);
}

void UQuestRewardRecipientComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (auto* GI = GetWorld() ? GetWorld()->GetGameInstance() : nullptr)
		if (auto* Manager = GI->GetSubsystem<UQuestManagerSubsystem>()) Manager->RegisterRecipient(*this, false);
	Super::EndPlay(EndPlayReason);
}

bool UQuestRewardRecipientComponent::ListensTo(FGameplayTag Type) const
{
	for (const auto& Pair : ReactsToRewardTypes)
	{
		const auto Mode = Pair.Value.Routing;
		if (Type == Pair.Key || (FSignalRoutingDefaults::IncludesDescendants(Mode) && Type.MatchesTag(Pair.Key)) ||
			(FSignalRoutingDefaults::IncludesAncestors(Mode) && Pair.Key.MatchesTag(Type))) return true;
	}
	return false;
}

bool UQuestRewardRecipientComponent::ApplyQuestReward_Implementation(const FQuestRewardContext& Grant)
{
	// An opted-in component still has to confirm that it actually applied the grant.
	return false;
}

bool UQuestRewardRecipientComponent::DoesRewardTargetMe_Implementation(const FQuestRewardContext& Grant) const
{
	// The manager resolves ambiguity across matching receivers.
	if (!Grant.Recipient.IsValid()) return true;

	const AActor* Owner  = GetOwner();
	const AActor* Target = Grant.Recipient.Get();
	// Targeted at my owner, or at an actor that owns my owner (e.g. the controller of my pawn).
	return Target == Owner || (Owner && Target == Owner->GetOwner());
}