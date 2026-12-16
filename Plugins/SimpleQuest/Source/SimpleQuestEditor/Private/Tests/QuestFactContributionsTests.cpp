// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Resolver/Verification/QuestCompiledModelDump.h"
#include "Objectives/Examples/InteractAllTargetsObjective.h"
#include "Misc/EngineVersionComparison.h"
#include "UObject/UObjectHash.h"
#include "Debug/QuestPIEDebugChannel.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "BlueprintFunctionLibs/SimpleQuestBlueprintLibrary.h"
#include "Tests/QuestPlacementFixture.h"
#include "QuestRuntimeFixture.h"
#include "Components/QuestGiverComponent.h"
#include "Components/QuestObserverComponent.h"
#include "Components/QuestTriggerComponent.h"
#include "BlueprintAsync/QuestLifecycleObserver.h"
#include "Quests/QuestPrereqRuleNode.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Events/QuestClearBlockRequestEvent.h"
#include "Components/QuestRewardRecipientComponent.h"
#include "EdGraph/EdGraph.h"
#include "EdGraphNode_Comment.h"
#include "Events/QuestActivationGroupTriggeredEvent.h"
#include "Events/QuestGivenEvent.h"
#include "Events/QuestUnblockedEvent.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Framework/Commands/InputBindingManager.h"
#include "Framework/Commands/UICommandList.h"
#include "GameFramework/SaveGame.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "GameplayTagsSettings.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopedCVar.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupEntry.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupExit.h"
#include "Nodes/QuestlineNode_Entry.h"
#include "Nodes/QuestlineNode_Exit.h"
#include "Nodes/QuestlineNode_LinkedQuestline.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/Utility/QuestlineNode_AddFact.h"
#include "Nodes/Utility/QuestlineNode_PrereqGate.h"
#include "Nodes/Utility/QuestlineNode_Reward.h"
#include "Nodes/Utility/QuestlineNode_SetBlocked.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteFactTag.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteNot.h"
#include "PackageTools.h"
#include "Quests/QuestNodeBase.h"
#include "Quests/QuestStep.h"
#include "Quests/Quest.h"
#include "Quests/QuestRewardNode.h"
#include "Quests/Types/QuestAdvancementHold.h"
#include "Quests/Types/QuestResolutionRecord.h"
#include "Rewards/XPReward.h"
#include "Rewards/Modifiers/ClampAmountModifier.h"
#include "Rewards/Modifiers/RequireFactModifier.h"
#include "Rewards/Modifiers/ScaleAmountModifier.h"
#include "Rewards/RewardSetDataAsset.h"
#include "Resolver/JsonQuestDataFormat.h"
#include "Resolver/QuestDataBundle.h"
#include "Resolver/QuestInPlacePlan.h"
#include "Resolver/TsvQuestDataFormat.h"
#include "ScopedTransaction.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "SimpleQuestEditor.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "Events/QuestTriggerDeactivatedEvent.h"
#include "Components/SimpleCoreObserverComponent.h"
#include "Resolver/QuestImportOperations.h"
#include "Events/QuestTriggerFiredEvent.h"
#include "Events/QuestTriggerResponseEvent.h"
#include "Events/QuestProgressRefusedEvent.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Tests/QuestCompileRewardObserver.h"
#include "Tests/QuestEditingTestNode.h"
#include "Tests/QuestGraphFixture.h"
#include "TimerManager.h"
#include "Toolkit/QuestlineGraphEditor.h"
#include "UObject/Linker.h"
#include "UObject/LinkerInstancingContext.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"
#include "Utilities/QuestlineGraphCompiler.h"
#include "Utilities/QuestTagComposer.h"
#include "Utilities/ScopedFixtureGameplayTags.h"
#include "Utilities/SimpleQuestEditorUtils.h"

#include "Tests/QuestPublicationTestSupport.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestHeldFacts, "SimpleQuest.Hold.FactsForPlacedAndAliasTags",
	QuestCompilePublicationTests::Flags)
bool FQuestHeldFacts::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Child(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Parent(*(TEXT("/Temp/") + UniqueName()));
	Child.Graph->SetQuestlineID(UniqueName());
	Parent.Graph->SetQuestlineID(UniqueName());
	if (!StartFirst(*Child.Graph)) return false;
	auto& Root = *Parent.Graph->QuestlineEdGraph;
	auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(Root);
	Placement->NodeLabel = FText::FromString(TEXT("Placement"));
	Placement->LinkedGraph = Child.Graph;
	FQuestlineGraphCompiler Compiler;
	if (!Wire(EntryOf(Root), TEXT("Entered"), Placement, TEXT("Activate")) || !Compiler.Compile(Parent.Graph)) return false;
	const FGameplayTag Step = StepTag(*Parent.Graph, TEXT("Placement.First"));
	const FGameplayTag Alias = FGameplayTag::RequestGameplayTag(FName(FString::Printf(TEXT("SimpleQuest.Questline.%s.First"),
		*Child.Graph->GetEffectiveID())), false);
	const auto Held = FQuestTagComposer::ResolveStateFactTag(Step, EQuestStateLeaf::Held);
	const auto HeldAlias = FQuestTagComposer::ResolveStateFactTag(Alias, EQuestStateLeaf::Held);
	if (!TestTrue(TEXT("Compile registers the Held facts for a fresh placement and alias"),
		Held.IsValid() && HeldAlias.IsValid() && Held != HeldAlias)) return false;
	const FQuestWorld Game;
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Parent.Graph);
	const auto A = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(Game.World, Step, TEXT("A"));
	const auto B = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(Game.World, Step, TEXT("B"));
	TestTrue(TEXT("An active hold publishes both facts"), Facts->HasFact(Held) && Facts->HasFact(HeldAlias));
	USimpleQuestBlueprintLibrary::ReleaseQuestAdvancement(Game.World, A);
	TestTrue(TEXT("The second hold retains both facts"), Facts->HasFact(Held) && Facts->HasFact(HeldAlias));
	USimpleQuestBlueprintLibrary::ReleaseQuestAdvancement(Game.World, B);
	return TestFalse(TEXT("Releasing the last hold clears both facts"), Facts->HasFact(Held) || Facts->HasFact(HeldAlias));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestEndDuringLiveFact, "SimpleQuest.Runtime.EndDuringLiveFact",
	QuestCompilePublicationTests::Flags)
bool FQuestEndDuringLiveFact::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Child(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Parent(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Other(*(TEXT("/Temp/") + UniqueName()));
	Child.Graph->SetQuestlineID(UniqueName());
	Parent.Graph->SetQuestlineID(UniqueName());
	Other.Graph->SetQuestlineID(UniqueName());
	if (!StartFirst(*Child.Graph)) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Child.Graph)) return false;
	for (UQuestlineGraph* Graph : {Parent.Graph, Other.Graph})
	{
		auto& Root = *Graph->QuestlineEdGraph;
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(Root);
		Placement->NodeLabel = INVTEXT("Placement");
		Placement->LinkedGraph = Child.Graph;
		if (!Wire(EntryOf(Root), TEXT("Entered"), Placement, TEXT("Activate")) || !Compiler.Compile(Graph)) return false;
	}
	const auto Node = StepTag(*Parent.Graph, TEXT("Placement.First"));
	const auto Alias = StepTag(*Child.Graph, TEXT("First"));
	const auto Live = FQuestTagComposer::ResolveStateFactTag(Node, EQuestStateLeaf::Live);
	const auto AliasLive = FQuestTagComposer::ResolveStateFactTag(Alias, EQuestStateLeaf::Live);
	if (!TestTrue(TEXT("The placement and its source have distinct registered fact channels"), Live.IsValid() && AliasLive.IsValid() && Live != AliasLive)) return false;
	for (int32 Scenario = 0; Scenario != 5; ++Scenario)
	{
		const FQuestWorld Game;
		if (!Game.World) return false;
		const auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		const bool bStopOnFact = Scenario >= 1 && Scenario <= 3;
		const bool bOtherLive = Scenario >= 3;
		if (bOtherLive)
		{
			USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Other.Graph);
			if (!TestTrue(TEXT("The other parent contributes once before the new launch"), Game.IsActive(*Other.Graph, TEXT("Placement.First"))
				&& Facts->GetFactValue(AliasLive) == 1)) return false;
		}
		bool bSawFact = false;
		TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
		TStrongObjectPtr<UQuestEditingStartObserver> SharedRemoval(NewObject<UQuestEditingStartObserver>());
		bool bRemovedSharedFact = false;
		SharedRemoval->FirstStart = [&] { bRemovedSharedFact = true; };
		Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(AliasLive, SharedRemoval.Get(),
			&UQuestEditingStartObserver::ObserveFactRemoved, FSignalRoutingDefaults::ExactOnly);
		Observer->FirstStart = [&]
		{
			bSawFact = true;
			if (Scenario == 2) USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Node);
			else if (bStopOnFact) USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Parent.Graph);
		};
		Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Live, Observer.Get(),
			&UQuestEditingStartObserver::ObserveFact, FSignalRoutingDefaults::ExactOnly);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Parent.Graph);
		TestTrue(TEXT("The canonical Live transition really reaches the external listener"), bSawFact);
		const int32 Expected = bStopOnFact ? 0 : 1;
		const int32 Shared = Expected + (bOtherLive ? 1 : 0);
		TestEqual(TEXT("The canonical perspective reflects the fate of the run"), Facts->GetFactValue(Live), Expected);
		TestEqual(TEXT("The shared perspective retains exactly the live placements"), Facts->GetFactValue(AliasLive), Shared);
		const UQuestObjective* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Node);
		TestEqual(TEXT("The objective of this exact placement agrees with its Live fact"), Objective && Objective->GetOwningStepTag() == Node, !bStopOnFact);
		FSimpleQuestSaveSnapshot Snapshot;
		TestTrue(TEXT("The snapshot contains the same shared count after reentrant delivery"),
			USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Snapshot) == EQuestSnapshotCaptureResult::Captured
			&& Snapshot.WorldFacts.FindRef(AliasLive) == Shared);
		if (bOtherLive)
		{
			TestTrue(TEXT("The other placement remains live and nobody observed a false removal"),
				Game.IsActive(*Other.Graph, TEXT("Placement.First")) && !bRemovedSharedFact);
			if (bStopOnFact)
			{
				USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Other.Graph);
				TestTrue(TEXT("Only ending the last placement removes the shared fact"), bRemovedSharedFact && Facts->GetFactValue(AliasLive) == 0);
			}
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNegatedWaitTest, "SimpleQuest.Runtime.Wait.NegatedCompletion", QuestCompilePublicationTests::Flags)
bool FQuestNegatedWaitTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	auto& Root = *Source.Graph->QuestlineEdGraph;
	auto* First = StartFirst(*Source.Graph);
	if (!First) return false;
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	First->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	First->RefreshOutcomePins();
	First->PrerequisiteGateMode = EPrerequisiteGateMode::GatesCompletion;
	auto* Fact = AddNode<UQuestlineNode_PrerequisiteFactTag>(Root);
	Fact->FactTag = Solved;
	auto* Not = AddNode<UQuestlineNode_PrerequisiteNot>(Root);
	auto* Exit = AddNode<UQuestlineNode_Exit>(Root);
	Exit->OutcomeTag = Solved;
	if (!Wire(Fact, TEXT("Exit"), Not, TEXT("Condition_0")) || !Wire(Not, TEXT("PrereqOut"), First, TEXT("Prerequisites"))
		|| !Wire(First, Solved.GetTagName(), Exit, TEXT("Outcome"))) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Source.Graph)) return false;
	const FQuestWorld Game;
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	const auto Identity = Source.Graph->GetIdentityTag();
	Facts->AddFact(Solved);
	Facts->AddFact(Solved);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
	if (!TestTrue(TEXT("Step can be played before the condition becomes true"), Complete(Game,*Source.Graph,TEXT("First"),Solved))) return false;
	Facts->RemoveFact(Solved);
	TestEqual(TEXT("One reference remains"), State->GetResolutionCount(Identity), 0);
	Facts->RemoveFact(Solved);
	TestEqual(TEXT("Final removal resumes immediately"), State->GetResolutionCount(Identity), 1);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestContributionOwnership, "SimpleQuest.Ownership.Contributions", QuestCompilePublicationTests::Flags)
bool FQuestContributionOwnership::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const FQuestWorld Game;
	if (!Graph.Start(Game)) return false;
	const auto Live = FQuestTagComposer::ResolveStateFactTag(Graph.Tag, EQuestStateLeaf::Live);
	const auto Plain = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	auto Snapshot = API::CaptureQuestState(Game.World);
	if (!TestEqual(TEXT("Single writer"), Snapshot.WorldFacts.FindRef(Live), 1)) return false;
	Facts->AddFact(Live);
	TestEqual(TEXT("No public write of a derived fact"), Facts->GetFactValue(Live), 1);
	Facts->ClearFact(Live);
	TestTrue(TEXT("The owner alone can revoke it"), Facts->HasFact(Live));
	Facts->RestoreFacts({{Plain, 2}});
	TestTrue(TEXT("Bulk update preserves the derived state"), Facts->HasFact(Live));
	TestEqual(TEXT("Ordinary data is writable"), Facts->GetFactValue(Plain), 2);
	for (int32 Count : {0, 2})
	{
		const FQuestWorld Fresh;
		Snapshot.WorldFacts.Add(Live, Count);
		API::RestoreQuestState(Fresh.World, Snapshot);
		FString Reason;
		TestFalse(TEXT("Missing and extra contributions both prevent readiness"), API::IsQuestRestoreComplete(Fresh.World, Reason));
		TestFalse(TEXT("Readiness failure explains the mismatch"), Reason.IsEmpty());
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRuleCycleTest, "SimpleQuest.Ownership.RuleCycle", QuestCompilePublicationTests::Flags)
bool FQuestRuleCycleTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph A, B;
	if (!A.Build() || !B.Build()) return false;
	FGameplayTag Left, Right, External;
	const FString Prefix = TEXT("SimpleQuest.Automation.") + UniqueName();
	const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"),
		{{Left, *(Prefix + TEXT(".Left"))}, {Right, *(Prefix + TEXT(".Right"))}, {External, *(Prefix + TEXT(".Input"))}});
	// Simulate independently cooked definitions. Neither asset alone contains a cycle.
	auto Install = [](UQuestlineGraph& Definition, FGameplayTag Output, FGameplayTag Input)
	{
		auto* Rule = NewObject<UQuestPrereqRuleNode>(&Definition);
		*FindFProperty<FStructProperty>(Rule->GetClass(), TEXT("GroupTag"))->ContainerPtrToValuePtr<FGameplayTag>(Rule) = Output;
		auto& Expression = *FindFProperty<FStructProperty>(Rule->GetClass(), TEXT("Expression"))->ContainerPtrToValuePtr<FPrerequisiteExpression>(Rule);
		Expression.RootIndex = Expression.AddFactLeaf(Input);
		using FNodes = TMap<FName, TObjectPtr<UQuestNodeBase>>;
		auto* Nodes = FindFProperty<FMapProperty>(Definition.GetClass(), TEXT("CompiledNodes"))->ContainerPtrToValuePtr<FNodes>(&Definition);
		Nodes->Add(Output.GetTagName(), Rule);
	};
	Install(*A.Source.Graph, Left, Right);
	Install(*B.Source.Graph, Right, Left);
	const FQuestWorld Game;
	if (!TestNotNull(TEXT("First dependency is acyclic"), A.Start(Game))) return false;
	TestNull(TEXT("A cross-root cycle is rejected before its first live step"), B.Start(Game));
	TestNotNull(TEXT("A rejected graph leaves the first root live"), A.Get(Game));
	Install(*B.Source.Graph, Right, External);
	const FQuestWorld Fresh;
	if (!A.Start(Fresh) || !B.Start(Fresh)) return false;
	auto* Facts = Fresh.Instance->GetSubsystem<UWorldStateSubsystem>();
	Facts->AddFact(External);
	TestTrue(TEXT("Acyclic rules still propagate"), Facts->HasFact(Left));
	Facts->RemoveFact(External);
	TestFalse(TEXT("Removing an input withdraws the derived fact"), Facts->HasFact(Left));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPendingFactTest, "SimpleQuest.Ownership.IndependentProjection", QuestCompilePublicationTests::Flags)
bool FQuestPendingFactTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	// Simulate a separate module reserving the namespace before quests initialize.
	// Filter by this game's outer so another PIE instance is never a participant.
	using API = USimpleQuestBlueprintLibrary;
	const auto Shared = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	{
		TStrongObjectPtr<UGameInstance> Contender(NewObject<UGameInstance>(GEngine));
		FGuid Other;
		const auto Reservation = FCoreUObjectDelegates::OnObjectConstructed.AddLambda(
			[Outer = Contender.Get(), &Other](UObject* Object)
			{
				if (!IsInGameThread() || !Object || Object->GetOuter() != Outer) return;
				if (auto* Facts = Cast<UWorldStateSubsystem>(Object))
					Other = Facts->ReserveProjection(FQuestTagComposer::StateNamespace);
			});
		AddExpectedError(TEXT("for quests. A world writer already owns an overlapping namespace."), EAutomationExpectedErrorFlags::Contains, 1);
		Contender->InitializeStandalone();
		FCoreUObjectDelegates::OnObjectConstructed.Remove(Reservation);
		auto* Context = Contender->GetWorld();
		ON_SCOPE_EXIT
		{
			Contender->Shutdown();
			GEngine->DestroyWorldContext(Context);
			Context->DestroyWorld(false);
		};
		auto* Registry = Contender->GetSubsystem<UQuestStateSubsystem>();
		auto* Facts = Contender->GetSubsystem<UWorldStateSubsystem>();
		if (!TestTrue(TEXT("The other module registered first"), Other.IsValid() && Registry && Facts)) return false;
		Facts->AddFact(Shared);
		const auto Session = Registry->GetSessionGeneration();
		int32 Changes = 0;
		const auto Watch = Facts->OnAnyFactChanged.AddLambda([&Changes] { ++Changes; });
		API::ResetQuestState(Context);
		TestFalse(TEXT("A failed reservation refuses Apply"), API::TryApplyQuestSnapshot(Context, FSimpleQuestSaveSnapshot{}));
		Facts->OnAnyFactChanged.Remove(Watch);
		TestEqual(TEXT("No session replacement"), Registry->GetSessionGeneration(), Session);
		TestEqual(TEXT("No changes were published"), Changes, 0);
		TestEqual(TEXT("Shared progress survives both requests"), Facts->GetFactValue(Shared), 1);
	}

	const FQuestWorld Game;
	auto* World = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	const FString Prefix = TEXT("SimpleQuest.Automation.") + UniqueName() + TEXT(".");
	FGameplayTag Tag;
	const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"), {{Tag, *(Prefix + TEXT("Live"))}});
	const auto Writer = World->ReserveProjection(Prefix);
	if (!Writer.IsValid()) return false;
	TStrongObjectPtr<UQuestEditingStartObserver> Listener(NewObject<UQuestEditingStartObserver>());
	bool Observed = false;
	Listener->FirstStart = [&] { Observed = true; };
	Signals->SubscribeMessage(Tag, Listener.Get(), &UQuestEditingStartObserver::ObserveFact, FSignalRoutingDefaults::ExactOnly);
	{
		UWorldStateSubsystem::FProjectionBatch Commit(World, Writer);
		World->CommitProjection(Writer, {Tag}, 1);
		World->RestoreFacts({});
		TestFalse(TEXT("No early publication"), Observed);
	}
	TestTrue(TEXT("Unrelated restore preserves the value"), World->HasFact(Tag));
	TestTrue(TEXT("Unrelated restore also preserves its delivery"), Observed);
	for (const auto& Conflict : {Prefix, Prefix + TEXT("Child."), FString(TEXT("SimpleQuest.Automation."))})
	{
		World->RestoreFacts({{Shared, 2}});
		const auto FailedWriter = World->ReserveProjection(Conflict);
		TestFalse(TEXT("Conflicting registration is rejected"), FailedWriter.IsValid());
		for (const auto Rejected : {FailedWriter, FGuid::NewGuid()})
		{
			World->RestoreProjection(Rejected, {});
			TestEqual(TEXT("A rejected writer cannot clear shared progress"), World->GetFactValue(Shared), 2);
			World->RestoreSnapshot(Rejected, {{Shared, 5}});
			TestEqual(TEXT("A rejected writer cannot replace the shared snapshot"), World->GetFactValue(Shared), 2);
			TestEqual(TEXT("The registered owner's contribution survives"), World->GetFactValue(Tag), 1);
		}
	}
	World->RestoreFacts({});
	TestFalse(TEXT("The shared restore API still owns shared facts"), World->HasFact(Shared));
	World->AddFact(Shared);
	FSimpleQuestSaveSnapshot Checkpoint;
	if (!TestEqual(TEXT("Capture with independent writers"), USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Checkpoint),
		EQuestSnapshotCaptureResult::Captured)) return false;
	USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
	TestTrue(TEXT("Quest reset preserves both neighbours"), World->HasFact(Shared) && World->HasFact(Tag));
	World->ClearFact(Shared);
	World->CommitProjection(Writer, {Tag}, 1);
	if (!RestoreChecked(*this, Game.World, Checkpoint)) return false;
	TestTrue(TEXT("Load replaces shared facts but preserves the other writer's current contribution"),
		World->GetFactValue(Shared) == 1 && World->GetFactValue(Tag) == 2);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestFactOwnershipTest, "SimpleQuest.Ownership.FactDelivery", QuestCompilePublicationTests::Flags)
bool FQuestFactOwnershipTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	const auto Shared = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const auto Owned = FQuestTagComposer::ResolveStateFactTag(Graph.Tag, EQuestStateLeaf::Blocked);
	if (!Owned.IsValid()) return false;
	for (bool External : {false,true})
	for (bool Remove : {false,true})
	for (bool Reverse : {false,true})
	{
		const FQuestWorld Game;
		auto* World = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
		const auto Tag = External ? Shared : Owned;
		const auto Add = [&] { if (External) World->AddFact(Tag); else API::SetQuestBlocked(Game.World, Graph.Tag, {}, false); };
		if (Remove) Add();
		TStrongObjectPtr<UQuestEditingStartObserver> A(NewObject<UQuestEditingStartObserver>()), B(NewObject<UQuestEditingStartObserver>());
		int32 Delivered[2] = {};
		for (int32 Index : {0,1})
		{
			auto* Sink = (Index == int32(Reverse)) ? A.Get() : B.Get();
			Sink->FirstStart = [&,Index]
			{
				++Delivered[Index];
				if (Index == 0) API::ResetQuestState(Game.World);
			};
			if (Remove) Signals->SubscribeMessage(Tag, Sink, &UQuestEditingStartObserver::ObserveFactRemoved, FSignalRoutingDefaults::ExactOnly);
			else Signals->SubscribeMessage(Tag, Sink, &UQuestEditingStartObserver::ObserveFact, FSignalRoutingDefaults::ExactOnly);
		}
		if (!Remove) Add();
		else if (External) World->RemoveFact(Tag);
		else API::ClearQuestBlocked(Game.World, Graph.Tag);
		TestEqual(TEXT("First listener resets the session"), Delivered[0], 1);
		TestEqual(TEXT("Only delivery for the replaced owner stops"), Delivered[1], External ? 1 : 0);
		TestEqual(TEXT("Reset keeps unrelated data"), World->HasFact(Shared), External && !Remove);
	}
	const FQuestWorld Game;
	auto* World = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	const auto Base = TEXT("SimpleQuest.Automation.") + UniqueName();
	FGameplayTag A, A2, B, Common;
	const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"), {
		{A, *(Base+TEXT(".First.One"))},{A2, *(Base+TEXT(".First.Two"))},
		{B, *(Base+TEXT(".Second.One"))},{Common, *(Base+TEXT(".Common"))}});
	const auto Owner = World->ReserveProjection(Base + TEXT(".First."));
	const auto Other = World->ReserveProjection(Base + TEXT(".Second."));
	World->CommitProjection(Owner, {A,A2}, 1);
	World->CommitProjection(Other, {B}, 1);
	World->AddFact(Common);
	TStrongObjectPtr<UQuestEditingStartObserver> Sink(NewObject<UQuestEditingStartObserver>());
	const auto RootTag = A.RequestDirectParent().RequestDirectParent();
	auto Handle = Signals->SubscribeMessage(RootTag, Sink.Get(), &UQuestEditingStartObserver::ObserveFact);
	TArray<FGameplayTag> Seen;
	World->ReplayFacts(RootTag, FSignalRoutingDefaults::HierarchicalSubscribe, Handle, [&](FGameplayTag Key)
	{
		Seen.Add(Key);
		if (Seen.Num() == 1) World->RestoreProjection(Owner, {{A,2},{A2,2}});
	});
	TestTrue(TEXT("Replay skips replaced keys but keeps all independent keys"),
		Seen.Num() && Seen.Contains(B) && Seen.Contains(Common) && Seen.Num() == ((Seen[0] == A || Seen[0] == A2) ? 3 : 2));
	TestEqual(TEXT("Other writer preserved"), World->GetFactValue(B), 1);
	TestEqual(TEXT("Unreserved fact preserved"), World->GetFactValue(Common), 1);
	Seen.Reset();
	World->ReplayFacts(RootTag, FSignalRoutingDefaults::HierarchicalSubscribe, Handle, [&](FGameplayTag Key)
	{
		Seen.Add(Key);
		Signals->UnsubscribeFromChannel(RootTag, Sink.Get());
	});
	TestEqual(TEXT("Unsubscribed replay stops"), Seen.Num(), 1);
	World->RestoreFacts({});
	TestTrue(TEXT("Full shared load respects projections"), !World->HasFact(Common) && World->HasFact(B) && World->HasFact(A));
	return !HasAnyErrors();
}

#endif
