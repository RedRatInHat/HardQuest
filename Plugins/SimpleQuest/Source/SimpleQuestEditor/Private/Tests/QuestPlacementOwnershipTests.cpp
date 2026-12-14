// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/QuestPlacementFixture.h"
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
#include "Events/QuestClearBlockRequestEvent.h"
#include "Events/QuestDeactivateRequestEvent.h"
#include "Nodes/Groups/QuestlineNode_PrerequisiteRuleEntry.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteFactTag.h"

// A1/F2/R2/R6/C02: cross the registration, admission and checkpoint boundaries using compiled assets.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPlacementBlockIsolation, "SimpleQuest.Ownership.CrossBoundary.BlockIsolation",
	QuestCompilePublicationTests::Flags)
bool FQuestPlacementBlockIsolation::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FPlacementGraphs Layout;
	if (!Layout.Build(false)) return false;
	auto& [Child, Left, Right] = Layout;
	const auto Standalone = StepTag(*Child.Graph, TEXT("First"));
	const auto Nested = StepTag(*Left.Graph, TEXT("Placement.First"));
	for (const bool BeforeStart : {false, true})
	{
		const FQuestWorld Game;
		API::StartQuestline(Game.World, Left.Graph);
		if (!BeforeStart) API::StartQuestline(Game.World, Child.Graph);
		auto* Linked = Cast<UQuestEditingObjectiveProbe>(API::GetActiveObjectiveForTag(Game.World, Nested));
		if (!TestNotNull(TEXT("The linked objective is active"), Linked)) return false;
		API::SetQuestBlocked(Game.World, Nested);
		if (BeforeStart) API::StartQuestline(Game.World, Child.Graph);
		auto* Single = Cast<UQuestEditingObjectiveProbe>(API::GetActiveObjectiveForTag(Game.World, Standalone));
		if (!TestTrue(TEXT("A blocked linked instance cannot prevent standalone start"), Single && Single != Linked)) continue;
		auto* Trigger = SpawnTrigger(*Game.World, FGameplayTagContainer(Standalone));
		Trigger->SendTriggerEvent();
		TestEqual(TEXT("The standalone instance progresses despite a blocked neighbour"), Single->Triggers, 1);
		TestEqual(TEXT("The blocked instance ignores the same trigger"), Linked->Triggers, 0);
		API::ClearQuestBlocked(Game.World, Nested);
		Trigger->SendTriggerEvent();
		TestTrue(TEXT("Both accept the next event after clearing the exact block"), Single->Triggers == 2 && Linked->Triggers == 1);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRegisteredCheckpoint, "SimpleQuest.Ownership.CrossBoundary.RegisteredCheckpoint",
	QuestCompilePublicationTests::Flags)
bool FQuestRegisteredCheckpoint::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A, B;
	FGameplayTag Group;
	const FString Name = FQuestTagComposer::ActivationGroupNamespace + UniqueName();
	const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"), {{Group, *Name}});
	auto* Sender = AddNode<UQuestlineNode_ActivationGroupEntry>(*A.Source.Graph->QuestlineEdGraph);
	Sender->SetGroupTag(Group);
	auto* Listener = AddNode<UQuestlineNode_ActivationGroupExit>(*B.Source.Graph->QuestlineEdGraph);
	Listener->SetGroupTag(Group);
	TArray<UQuestlineNode_Step*> Steps;
	B.Source.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	if (Steps.Num() != 2 || !Wire(Listener, TEXT("Exit"), Steps[1], TEXT("Activate")) || !A.Build() || !B.Build()) return false;
	// A's setter warms B through the asset registry in both worlds. No signal starts B.
	FAssetRegistryModule::AssetCreated(B.Source.Graph);
	ON_SCOPE_EXIT { FAssetRegistryModule::AssetDeleted(B.Source.Graph); };
	const FQuestWorld Game;
	if (!A.Start(Game) || !TestNull(TEXT("The listener has no live step"), B.Get(Game))) return false;
	API::SetQuestBlocked(Game.World, B.Tag);
	const auto Block = FQuestTagComposer::ResolveStateFactTag(B.Tag, EQuestStateLeaf::Blocked);
	if (!TestTrue(TEXT("The registered listener was blocked"), Game.Instance->GetSubsystem<UWorldStateSubsystem>()->HasFact(Block))) return false;
	FSimpleQuestSaveSnapshot Saved;
	if (!TestEqual(TEXT("Capture dormant owner"), API::TryCaptureWithoutAdvancing(Game.World, Saved),
		EQuestSnapshotCaptureResult::Captured) || !TestTrue(TEXT("Snapshot includes a local block"), Saved.BlockedPlacements.Num() == 1)) return false;
	const FQuestWorld Reader;
	if (!RestoreChecked(*this, Reader.World, Saved)) return false;
	auto* Facts = Reader.Instance->GetSubsystem<UWorldStateSubsystem>();
	TestTrue(TEXT("Restore preserves the block without running the listener"), Facts->HasFact(Block) && !B.Get(Reader));
	API::ClearQuestBlocked(Reader.World, B.Tag);
	TestFalse(TEXT("A dormant owner can withdraw its restored block"), Facts->HasFact(Block));
	TestNull(TEXT("Unblocking never runs the listener"), B.Get(Reader));
	TestNotNull(TEXT("First explicit start still works"), B.Start(Reader));

	const FQuestWorld Current;
	auto* Live = A.Start(Current);
	if (!Live) return false;
	Live->SetCurrentElements(2);
	const FGuid BlockedKey = *Saved.BlockedPlacements.CreateConstIterator();
	Saved.RequiredPlacements.Remove(BlockedKey);
	TestFalse(TEXT("No replacement on a block without an owner"), API::TryApplyQuestSnapshot(Current.World, Saved, false));
	TestTrue(TEXT("Rejected load leaves the current attempt at 2/3"), A.Get(Current) == Live && Live->GetCurrentElements() == 2);
	return !HasAnyErrors();
}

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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestSignalRequestLifetime, "SimpleQuest.Ownership.CrossBoundary.SignalRequest",
	QuestCompilePublicationTests::Flags)
bool FQuestSignalRequestLifetime::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A;
	if (!A.Build()) return false;
	const FQuestWorld Game;
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	const TStrongObjectPtr<UQuestEditingStartObserver> Listener(NewObject<UQuestEditingStartObserver>());
	Signals->SubscribeMessage(A.Tag, Listener.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	if (!A.Start(Game) || !TestTrue(TEXT("Original attempt issued a reply"), Listener->LastStarted.Cancellation.IsValid())) return false;
	const auto Retired = Listener->LastStarted;
	API::ResetQuestState(Game.World);
	auto* Current = A.Start(Game);
	if (!Current) return false;
	const auto Block = FQuestTagComposer::ResolveStateFactTag(A.Tag, EQuestStateLeaf::Blocked);
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	auto Post = [&](const TCHAR* Channel, const auto& Message)
	{
		USimpleCoreBlueprintLibrary::PublishMessage(Game.World, FGameplayTag::RequestGameplayTag(FName(Channel)), FInstancedStruct::Make<std::decay_t<decltype(Message)>>(Message));
	};
	Post(TEXT("SimpleQuest.Channel.BlockRequest"), FQuestBlockRequestEvent(A.Tag, EDeactivationSource::External, Retired));
	TestFalse(TEXT("A delayed request carrying a retired reply cannot block the replacement"), Facts->HasFact(Block));
	Post(TEXT("SimpleQuest.Channel.Deactivate"), FQuestDeactivateRequestEvent(A.Tag, EDeactivationSource::External, Retired));
	TestTrue(TEXT("An old cancel cannot retire the replacement"), A.Get(Game) == Current);
	API::ClearQuestBlocked(Game.World, A.Tag);
	// Upstream explicitly supports direct, unscoped commands through SimpleCore.
	Post(TEXT("SimpleQuest.Channel.BlockRequest"), FQuestBlockRequestEvent(A.Tag));
	TestTrue(TEXT("A fresh external block is still accepted"), Facts->HasFact(Block));
	Post(TEXT("SimpleQuest.Channel.ClearBlockRequest"), FQuestClearBlockRequestEvent(A.Tag));
	TestFalse(TEXT("A fresh external clear is still accepted"), Facts->HasFact(Block));
	Post(TEXT("SimpleQuest.Channel.Deactivate"), FQuestDeactivateRequestEvent(A.Tag, EDeactivationSource::External));
	TestNull(TEXT("A fresh external deactivation still works"), A.Get(Game));

	// A current reply must keep the request's attribution just like a fresh external command.
	API::ResetQuestState(Game.World);
	const TStrongObjectPtr<UQuestEditingStartObserver> Sender(NewObject<UQuestEditingStartObserver>());
	Signals->SubscribeMessage(A.Tag, Sender.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	Signals->SubscribeMessage(A.Tag, Sender.Get(), &UQuestEditingStartObserver::ObserveDeactivation, FSignalRoutingDefaults::ExactOnly);
	if (!A.Start(Game) || !TestTrue(TEXT("Current start issued a reply"), Sender->LastStarted.Cancellation.IsValid())) return false;
	auto Reply = Sender->LastStarted;
	Reply.OriginTag = Block;
	Post(TEXT("SimpleQuest.Channel.Deactivate"), FQuestDeactivateRequestEvent(A.Tag, EDeactivationSource::Internal, Reply));
	TestNull(TEXT("A current attributed cancellation still works"), A.Get(Game));
	TestTrue(TEXT("The subscriber sees the supplied source"), Sender->LastDeactivation.Source == EDeactivationSource::Internal);
	TestTrue(TEXT("The subscriber sees the supplied origin"), Sender->LastDeactivation.Payload.OriginTag == Reply.OriginTag);
	return !HasAnyErrors();
}

#endif
