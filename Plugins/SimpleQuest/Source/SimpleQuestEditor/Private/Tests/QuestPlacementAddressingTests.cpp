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

class FQuestResetDuringBlock : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestResetDuringBlock::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto* First = StartFirst(*Fixture.Graph);
	if (!First) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;
	const bool bUseGraph = Scenario == TEXT("GraphUtility");
	const FGameplayTag Work = StepTag(*Fixture.Graph, bUseGraph ? TEXT("Second") : TEXT("First"));
	if (bUseGraph)
	{
		auto& Root = *Fixture.Graph->QuestlineEdGraph;
		TArray<UQuestlineNode_Step*> Steps;
		Root.GetNodesOfClass(Steps);
		auto* Block = AddNode<UQuestlineNode_SetBlocked>(Root);
		Block->SetTargetQuestTags(FGameplayTagContainer(Work));
		Block->bAlsoDeactivateTargets = true;
		if (!Wire(EntryOf(Root), TEXT("Entered"), Steps[1], TEXT("Activate"))
			|| !Wire(First, TEXT("Any Outcome"), Block, TEXT("Enter")) || !Compiler.Compile(Fixture.Graph)) return false;
	}
	const FQuestWorld Game;
	if (!Game.World) return false;
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
	auto* Old = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Work);
	if (!Old) return false;
	UQuestObjective* Replacement = nullptr;
	TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	Observer->FirstStart = [&]
	{
		if (Scenario == TEXT("Ordinary")) return;
		USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		Replacement = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Work);
	};
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Work, Observer.Get(),
		&UQuestEditingStartObserver::ObserveBlocked, FSignalRoutingDefaults::ExactOnly);
	if (bUseGraph)
	{
		if (!Complete(Game, *Fixture.Graph, TEXT("First"), FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")))) return false;
	}
	else USimpleQuestBlueprintLibrary::SetQuestBlocked(Game.World, Work, {}, true);
	const auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	if (Scenario == TEXT("Ordinary")) return TestTrue(TEXT("Without Reset, both phases affect the original work"),
		USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Work) == nullptr
		&& Facts->HasFact(FQuestTagComposer::ResolveStateFactTag(Work, EQuestStateLeaf::Blocked))
		&& Facts->HasFact(FQuestTagComposer::ResolveStateFactTag(Work, EQuestStateLeaf::Deactivated)));
	return TestTrue(TEXT("The replacement objective survives the older block-and-deactivate request"),
		Replacement && Replacement != Old && USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Work) == Replacement
		&& Facts->GetFactValue(FQuestTagComposer::ResolveStateFactTag(Work, EQuestStateLeaf::Live)) == 1
		&& !Facts->HasFact(FQuestTagComposer::ResolveStateFactTag(Work, EQuestStateLeaf::Blocked))
		&& !Facts->HasFact(FQuestTagComposer::ResolveStateFactTag(Work, EQuestStateLeaf::Deactivated)));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResetDuringBlock_Blueprint, FQuestResetDuringBlock, "SimpleQuest.Runtime.ResetDuringBlock.Blueprint", QuestCompilePublicationTests::Flags)
bool FQuestResetDuringBlock_Blueprint::RunTest(const FString&)
{
	return RunVariant(TEXT("Blueprint"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResetDuringBlock_GraphUtility, FQuestResetDuringBlock, "SimpleQuest.Runtime.ResetDuringBlock.GraphUtility", QuestCompilePublicationTests::Flags)
bool FQuestResetDuringBlock_GraphUtility::RunTest(const FString&)
{
	return RunVariant(TEXT("GraphUtility"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResetDuringBlock_Ordinary, FQuestResetDuringBlock, "SimpleQuest.Runtime.ResetDuringBlock.Ordinary", QuestCompilePublicationTests::Flags)
bool FQuestResetDuringBlock_Ordinary::RunTest(const FString&)
{
	return RunVariant(TEXT("Ordinary"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestUnblockKeepsItsSession, "SimpleQuest.Runtime.UnblockKeepsItsSession",
	QuestCompilePublicationTests::Flags)
bool FQuestUnblockKeepsItsSession::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	for (const bool bReset : {false, true})
	{
		QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
		Fixture.Graph->SetQuestlineID(UniqueName());
		FQuestlineGraphCompiler Compiler;
		if (!StartFirst(*Fixture.Graph) || !Compiler.Compile(Fixture.Graph)) return false;
		const FQuestWorld Game;
		if (!Game.World) return false;
		const FGameplayTag Work = StepTag(*Fixture.Graph, TEXT("First"));
		const FGameplayTag Blocked = FQuestTagComposer::ResolveStateFactTag(Work, EQuestStateLeaf::Blocked);
		const auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		USimpleQuestBlueprintLibrary::SetQuestBlocked(Game.World, Work);
		if (!TestTrue(TEXT("The original step is blocked"), Facts->HasFact(Blocked))) return false;

		bool bRemoved = false;
		bool bUnblocked = false;
		TStrongObjectPtr<UQuestEditingStartObserver> Removal(NewObject<UQuestEditingStartObserver>());
		TStrongObjectPtr<UQuestEditingStartObserver> Notice(NewObject<UQuestEditingStartObserver>());
		Removal->FirstStart = [&]
		{
			bRemoved = true;
			if (!bReset) return;
			USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
			USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
			USimpleQuestBlueprintLibrary::SetQuestBlocked(Game.World, Work);
		};
		Notice->FirstStart = [&] { bUnblocked = true; };
		Signals->SubscribeMessage(Blocked, Removal.Get(), &UQuestEditingStartObserver::ObserveFactRemoved,
			FSignalRoutingDefaults::ExactOnly);
		Signals->SubscribeMessage(Work, Notice.Get(), &UQuestEditingStartObserver::ObserveUnblocked,
			FSignalRoutingDefaults::ExactOnly);
		USimpleQuestBlueprintLibrary::ClearQuestBlocked(Game.World, Work);
		TestTrue(TEXT("The canonical Blocked removal ran the synchronous listener"), bRemoved);
		TestEqual(TEXT("The current fact represents the current run"), Facts->HasFact(Blocked), bReset);
		TestEqual(TEXT("Unblocked is emitted only for the run that owns the request"), bUnblocked, !bReset);
	}
	return !HasAnyErrors();
}

class FQuestAliasedActivationsKeepTheirSession : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestAliasedActivationsKeepTheirSession::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Child(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture A(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture B(*(TEXT("/Temp/") + UniqueName()));
	Child.Graph->SetQuestlineID(UniqueName());
	if (!StartFirst(*Child.Graph)) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Child.Graph)) return false;
	for (UQuestlineGraph* Parent : {A.Graph, B.Graph})
	{
		Parent->SetQuestlineID(UniqueName());
		auto& Root = *Parent->QuestlineEdGraph;
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(Root);
		Placement->NodeLabel = INVTEXT("Placement");
		Placement->LinkedGraph = Child.Graph;
		if (!Wire(EntryOf(Root), TEXT("Entered"), Placement, TEXT("Activate")) || !Compiler.Compile(Parent)) return false;
	}
	const FQuestWorld Game;
	if (!Game.World) return false;
	TStrongObjectPtr<UQuestEditingStartObserver> ListenerA(NewObject<UQuestEditingStartObserver>());
	TStrongObjectPtr<UQuestEditingStartObserver> ListenerB(NewObject<UQuestEditingStartObserver>());
	UQuestlineGraph* First = nullptr;
	const auto OnFirstDelivery = [&](UQuestlineGraph* Parent)
	{
		if (First) return;
		First = Parent;
		if (Scenario == TEXT("ResetFirstDelivery")) USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		if (Scenario == TEXT("EndFirstPlacement")) USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Parent);
	};
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	const auto TagA = StepTag(*A.Graph, TEXT("Placement.Second"));
	const auto TagB = StepTag(*B.Graph, TEXT("Placement.Second"));
	ListenerA->FirstStart = [&] { OnFirstDelivery(A.Graph); };
	ListenerB->FirstStart = [&] { OnFirstDelivery(B.Graph); };
	Signals->SubscribeMessage(TagA, ListenerA.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	Signals->SubscribeMessage(TagB, ListenerB.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, A.Graph);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, B.Graph);
	USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, StepTag(*Child.Graph, TEXT("Second")));
	const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	const auto IsExactObjectiveActive = [&](FGameplayTag Tag)
	{
		const UQuestObjective* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag);
		return Objective && Objective->GetOwningStepTag() == Tag;
	};
	if (Scenario == TEXT("ResetFirstDelivery"))
	{
		return TestTrue(TEXT("No old destination remains live or recorded after Reset"),
			First && ListenerA->Starts + ListenerB->Starts == 1 && State->GetEntryCount(TagA) == 0 && State->GetEntryCount(TagB) == 0
			&& !IsExactObjectiveActive(TagA) && !IsExactObjectiveActive(TagB));
	}
	const int32 ExpectedLive = Scenario == TEXT("Ordinary") ? 2 : 1;
	return TestTrue(TEXT("End of one root leaves delivery to the other accepted placement intact"),
		ListenerA->Starts == 1 && ListenerB->Starts == 1 && State->GetEntryCount(TagA) + State->GetEntryCount(TagB) >= ExpectedLive
		&& int32(IsExactObjectiveActive(TagA)) + int32(IsExactObjectiveActive(TagB)) == ExpectedLive);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestAliasedActivationsKeepTheirSession_EndFirstPlacement, FQuestAliasedActivationsKeepTheirSession, "SimpleQuest.Runtime.AliasedActivationsKeepTheirSession.EndFirstPlacement", QuestCompilePublicationTests::Flags)
bool FQuestAliasedActivationsKeepTheirSession_EndFirstPlacement::RunTest(const FString&)
{
	return RunVariant(TEXT("EndFirstPlacement"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestAliasedActivationsKeepTheirSession_Ordinary, FQuestAliasedActivationsKeepTheirSession, "SimpleQuest.Runtime.AliasedActivationsKeepTheirSession.Ordinary", QuestCompilePublicationTests::Flags)
bool FQuestAliasedActivationsKeepTheirSession_Ordinary::RunTest(const FString&)
{
	return RunVariant(TEXT("Ordinary"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestAliasedActivationsKeepTheirSession_ResetFirstDelivery, FQuestAliasedActivationsKeepTheirSession, "SimpleQuest.Runtime.AliasedActivationsKeepTheirSession.ResetFirstDelivery", QuestCompilePublicationTests::Flags)
bool FQuestAliasedActivationsKeepTheirSession_ResetFirstDelivery::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetFirstDelivery"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestIndependentWorldsTest, "SimpleQuest.Runtime.Instances.SharedDefinition",
	QuestCompilePublicationTests::Flags)
bool FQuestIndependentWorldsTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	TArray<UQuestlineNode_Step*> Steps;
	Graph.Source.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	auto* Selected = Steps.FindByPredicate([&](const auto* Step){ return Step->QuestGuid == Graph.Identity; });
	if (!Selected) return false;
	const FQuestWorld A;
	FQuestPIEDebugChannel Debug;
	ON_SCOPE_EXIT { Debug.Shutdown(); };
	UCountingQuestObjective* First = Graph.Start(A);
	if (!First) return false;
	First->SetCurrentElements(2);
	const auto* Definition = Graph.Source.Graph->GetCompiledNodes().FindRef(Graph.Tag.GetTagName()).Get();
	TestTrue(TEXT("Authoring definition never owns a world"), Definition && !Definition->GetWorld());
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	{
		const FQuestWorld B;
		const double StartTime = FPlatformTime::Seconds();
		auto* Other = Graph.Start(B);
		const double Elapsed = FPlatformTime::Seconds() - StartTime;
		if (!TestNotNull(TEXT("Second game has its own objective"), Other)) return false;
		AddInfo(FString::Printf(TEXT("Two game instances: graph=%p A=%p B=%p. Second start %.3f ms, live objective class size %d bytes"),
			Graph.Source.Graph, First, Other, Elapsed * 1000., Other->GetClass()->GetStructureSize()));
		TestTrue(TEXT("Same definition, independent activations"), First != Other && Graph.Get(A) == First && Other->GetCurrentElements() == 0);
		TestTrue(TEXT("Second game completes its own step"), Complete(B, *Graph.Source.Graph, TEXT("First"), Solved));
		TestTrue(TEXT("Select first debug world"), Debug.SelectWorld(A.World));
		TestTrue(TEXT("Overlay shows live work in the first world"), Debug.QueryNodeState(*Selected) == EQuestNodeDebugState::Live);
		TestTrue(TEXT("Select second debug world"), Debug.SelectWorld(B.World));
		TestTrue(TEXT("Same editor node shows completion in the second world"), Debug.QueryNodeState(*Selected) == EQuestNodeDebugState::Completed);
		TestTrue(TEXT("Select second debug world"), Debug.SelectWorld(B.World));
		TestEqual(TEXT("Reselecting one world is idempotent"), Debug.GetSessionHistory().Num(), 2);
		TestTrue(TEXT("Select first debug world"), Debug.SelectWorld(A.World));
		USimpleQuestBlueprintLibrary::ResetQuestState(B.World);
		TestNotNull(TEXT("Second game restarts"), Graph.Start(B));
	}

	TestTrue(TEXT("The overlay remains on the surviving world"), Debug.QueryNodeState(*Selected) == EQuestNodeDebugState::Live);
	if (!TestTrue(TEXT("First activation survives second world's shutdown"), Graph.Get(A) == First && First->GetCurrentElements() == 2)) return false;
	TestTrue(TEXT("Third action completes original placement"), Complete(A, *Graph.Source.Graph, TEXT("First"), Solved));
	TestNull(TEXT("No additional activation"), Graph.Get(A));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestExtensionRegistration, "SimpleQuest.Ownership.MixedRegistration", QuestCompilePublicationTests::Flags)
bool FQuestExtensionRegistration::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	for (bool ExternalFirst : {true, false})
	{
		const FQuestWorld Game;
		FCountingGraph Graph;
		if (!Graph.Build()) return false;
		auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		auto* External = NewObject<UCountingQuestObjective>(Game.World->SpawnActor<AActor>());
		if (ExternalFirst) State->RegisterActiveObjective(External,{Graph.Tag});
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Graph.Source.Graph);
		auto* Live = State->GetObjectiveAtPlacement(Graph.Tag);
		if (!Live) return false;
		if (!ExternalFirst) State->RegisterActiveObjective(External,{Graph.Tag});
		TestTrue(TEXT("Public lookup follows registration order"), Graph.Get(Game) == (ExternalFirst ? Live : External));
		State->UnregisterActiveObjective(External);
		TestTrue(TEXT("Removal never revives displaced registrations"), Graph.Get(Game) == (ExternalFirst ? Live : nullptr));
		TestTrue(TEXT("Step retains its exact activation"), State->GetObjectiveAtPlacement(Graph.Tag) == Live);
	}
	return !HasAnyErrors();
}

#endif
