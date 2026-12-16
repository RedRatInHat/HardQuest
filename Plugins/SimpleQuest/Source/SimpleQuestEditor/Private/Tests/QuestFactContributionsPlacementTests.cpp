// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/QuestPlacementFixture.h"
#include "Tests/QuestManagerExtensionProbe.h"
#include "Quests/QuestStep.h"
#include "GameFramework/SaveGame.h"
#include "Kismet/GameplayStatics.h"
#include "Settings/SimpleQuestSettings.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Misc/ScopeExit.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupEntry.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupExit.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Utilities/ScopedFixtureGameplayTags.h"
#include "Utilities/QuestTagComposer.h"
#include "BlueprintFunctionLibs/SimpleCoreBlueprintLibrary.h"
#include "Events/QuestBlockRequestEvent.h"
#include "Events/QuestUnblockedEvent.h"
#include "Events/QuestClearBlockRequestEvent.h"
#include "Events/QuestDeactivateRequestEvent.h"
#include "Nodes/Groups/QuestlineNode_PrerequisiteRuleEntry.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteFactTag.h"

// A1/F2/R2/R6/C02: cross the registration, admission and checkpoint boundaries using compiled assets.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSharedRuleRegistration, "SimpleQuest.Ownership.CrossBoundary.SharedRule",
	QuestCompilePublicationTests::Flags)
bool FSharedRuleRegistration::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	const FString Prefix = FQuestTagComposer::PrereqRuleNamespace + UniqueName();
	FGameplayTag Output, Input, Other;
	const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"),
		{{Output, *Prefix}, {Input, *(Prefix + TEXT("_Input"))}, {Other, *(Prefix + TEXT("_Other"))}});
	FPlacementGraphs Layout;
	FCountingGraph Conflict;
	auto AddRule = [&](UQuestlineGraph& Graph, FGameplayTag Source)
	{
		auto* Rule = AddNode<UQuestlineNode_PrerequisiteRuleEntry>(*Graph.QuestlineEdGraph);
		Rule->SetGroupTag(Output);
		auto* Leaf = AddNode<UQuestlineNode_PrerequisiteFactTag>(*Graph.QuestlineEdGraph);
		Leaf->SetGroupTag(Source);
		return Wire(Leaf, TEXT("Exit"), Rule, TEXT("Enter"));
	};
	if (!AddRule(*Layout.Child.Graph, Input) || !Layout.Build(false)
		|| !AddRule(*Conflict.Source.Graph, Other) || !Conflict.Build()) return false;
	const auto Child = Layout.Child.Graph;
	const auto Parent = Layout.Left.Graph;
	const auto Nested = StepTag(*Parent, TEXT("Placement.First"));
	const auto Standalone = StepTag(*Child, TEXT("First"));
	for (bool ParentFirst : {false, true})
	{
		const FQuestWorld Game;
		API::StartQuestline(Game.World, ParentFirst ? Parent : Child);
		API::StartQuestline(Game.World, ParentFirst ? Child : Parent);
		auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		TestTrue(ParentFirst ? TEXT("Child can reuse the parent's rule") : TEXT("Parent can reuse the child's rule"),
			State->GetActiveObjectivePlacements(Standalone).Contains(Standalone) &&
			State->GetActiveObjectivePlacements(Standalone).Contains(Nested));
		TestNull(TEXT("A different definition cannot steal the same rule key"), Conflict.Start(Game));
		auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		Facts->AddFact(Other);
		TestFalse(TEXT("Rejected rule is never installed"), Facts->HasFact(Output));
		Facts->AddFact(Input);
		TestEqual(TEXT("The original source publishes exactly once"), Facts->GetFactValue(Output), 1);
		Facts->RemoveFact(Input);
		TestFalse(TEXT("The single original rule retracts its result"), Facts->HasFact(Output));
	}
	return !HasAnyErrors();
}

#endif
