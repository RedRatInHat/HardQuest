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
#include "Tests/QuestObserverTestSupport.h"
namespace QuestBoundaryProbes
{
	template<typename T> constexpr bool CanActivate = requires(T& Value) { Value.Activate(FGameplayTag{}); };
	template<typename T> constexpr bool CanInjectOutcome = requires(T& Value) { Value.OnQuestObjectiveComplete.Broadcast(FGameplayTag{}, NAME_None); };
	template<typename T> constexpr bool CanInterrupt = requires(T& Value) { Value.MarkReleased(); };
	template<typename T> constexpr bool CanRewriteActivation = requires(T& Value) { Value.ReceivedRuntimeContext = FQuestObjectiveRuntimeContext{}; };
	template<typename T> constexpr bool CanReplace = requires(T& Value) { Value.ReplaceRegistry(FSimpleQuestSaveSnapshot{}); };
	template<typename T> constexpr bool CanReplaceHolds = requires(T& Value) { Value.ActiveHolds.Reset(); };
}


class FQuestCompileCompletionHold : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestCompileCompletionHold::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto* Root = Fixture.Graph->QuestlineEdGraph.Get();
	auto* First = StartFirst(*Fixture.Graph);
	TArray<UQuestlineNode_Step*> Steps;
	Root->GetNodesOfClass(Steps);
	if (!First || Steps.Num() != 2) return false;
	auto* Second = Steps[0] == First ? Steps[1] : Steps[0];
	Second->PrerequisiteGateMode = EPrerequisiteGateMode::GatesCompletion;
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	First->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	Second->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	First->RefreshOutcomePins();
	Second->RefreshOutcomePins();
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Root);
	Exit->OutcomeTag = Solved;
	if (!TestTrue(TEXT("Both Steps start, and the Second waits for the First's outcome when completing"),
		Wire(EntryOf(*Root), TEXT("Entered"), Second, TEXT("Activate")) &&
		Wire(First, Solved.GetTagName(), Second, TEXT("Prerequisites")) &&
		Wire(Second, Solved.GetTagName(), Exit, TEXT("Outcome")))) return false;
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile the completion gate"), Compiler.Compile(Fixture.Graph))) return false;
	const FQuestWorld Game;
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	const FGameplayTag RootTag = Fixture.Graph->GetIdentityTag();
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
	const auto Hold = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(Game.World, StepTag(*Fixture.Graph, TEXT("First")), TEXT("Cutscene"), true);
	if (!Hold.IsValid() || !State) return false;
	const bool bFirst = Scenario == TEXT("PrerequisiteFirst");
	if (!TestTrue(TEXT("Both objectives complete successfully under the hold"),
		Complete(Game, *Fixture.Graph, bFirst ? TEXT("First") : TEXT("Second"), Solved)
		&& Complete(Game, *Fixture.Graph, bFirst ? TEXT("Second") : TEXT("First"), Solved))) return false;
	const bool bWaited = TestEqual(TEXT("The questline is unresolved while the source's advancement is held"),
		State->GetResolutionCount(RootTag), 0);
	USimpleQuestBlueprintLibrary::ReleaseQuestAdvancement(Game.World, Hold);
	return TestEqual(TEXT("Release finishes the questline without another fact event"), State->GetResolutionCount(RootTag), 1) && bWaited;
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCompileCompletionHold_CompletionFirst, FQuestCompileCompletionHold, "SimpleQuest.Compile.ReplaysHeldCompletion.CompletionFirst", QuestCompilePublicationTests::Flags)
bool FQuestCompileCompletionHold_CompletionFirst::RunTest(const FString&)
{
	return RunVariant(TEXT("CompletionFirst"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCompileCompletionHold_PrerequisiteFirst, FQuestCompileCompletionHold, "SimpleQuest.Compile.ReplaysHeldCompletion.PrerequisiteFirst", QuestCompilePublicationTests::Flags)
bool FQuestCompileCompletionHold_PrerequisiteFirst::RunTest(const FString&)
{
	return RunVariant(TEXT("PrerequisiteFirst"));
}

class FQuestDelayedCompletionIdentity : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestDelayedCompletionIdentity::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	const bool bWrapper = Scenario.StartsWith(TEXT("Wrapper"));
	const bool bRestore = Scenario.EndsWith(TEXT("AfterRestore"));
	const bool bCaptureDuringGrant = Scenario == TEXT("CaptureInFirstGateReward");
	const bool bEndDuringGrant = Scenario == TEXT("EndInFirstGateReward");
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto& Root = *Fixture.Graph->QuestlineEdGraph;
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const TCHAR* StepPath = bWrapper ? TEXT("Wrapper.First") : TEXT("First");
	UQuestlineNode_Quest* Wrapper = nullptr;
	UEdGraph* Level = &Root;
	UQuestlineNode_Step* Step = nullptr;
	if (bWrapper)
	{
		Wrapper = AddNode<UQuestlineNode_Quest>(Root);
		Wrapper->NodeLabel = FText::FromString(TEXT("Wrapper"));
		Level = Wrapper->GetInnerGraph();
		Step = AddNode<UQuestlineNode_Step>(*Level);
		Step->NodeLabel = FText::FromString(TEXT("First"));
		if (!Wire(EntryOf(Root), TEXT("Entered"), Wrapper, TEXT("Activate"))
			|| !Wire(EntryOf(*Level), TEXT("Entered"), Step, TEXT("Activate"))) return false;
	}
	else Step = StartFirst(*Fixture.Graph);
	if (!Step) return false;
	Step->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	Step->RefreshOutcomePins();
	const auto AddExit = [&]()
	{
		auto* Exit = AddNode<UQuestlineNode_Exit>(*Level);
		Exit->OutcomeTag = Solved;
		return Exit;
	};
	auto* Fact = AddNode<UQuestlineNode_PrerequisiteFactTag>(*Level);
	Fact->FactTag = Solved;
	auto* Gate = AddNode<UQuestlineNode_PrereqGate>(*Level);
	if (!TestTrue(TEXT("Each completion reaches the gate while the shared fact is absent"),
		Wire(Step, Solved.GetTagName(), Gate, TEXT("Enter")) && Wire(Fact, TEXT("Exit"), Gate, TEXT("Prerequisites"))
		&& Wire(Gate, TEXT("Forward"), AddExit(), TEXT("Outcome")))) return false;

	FGuid Reward;
	if (Wrapper)
	{
		if (!Wire(Step, TEXT("Any Outcome"), AddExit(), TEXT("Outcome"))) return false;
		Wrapper->RebuildOutcomePinsFromInnerGraph();
		auto* Grant = AddNode<UQuestlineNode_Reward>(Root);
		auto* XP = NewObject<UXPReward>(Grant);
		Reward = XP->RewardGuid = FGuid::NewGuid();
		FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(XP, 5);
		Grant->Rewards.Add(XP);
		if (!Wire(Wrapper, Solved.GetTagName(), Grant, TEXT("Enter"))) return false;
	}
	else Reward = AddXP(*Fixture.Graph, Solved, 5);
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile the conditional route"), Compiler.Compile(Fixture.Graph))) return false;

	FSimpleQuestSaveSnapshot Snapshot;
	const FGameplayTag Completion = bWrapper ? StepTag(*Fixture.Graph, TEXT("Wrapper")) : Fixture.Graph->GetIdentityTag();
	const auto CheckAfterFact = [&](const FQuestWorld& Game, const UQuestCompileRewardObserver& Observer, int32 ExpectedGrants)
	{
		Game.Instance->GetSubsystem<UWorldStateSubsystem>()->AddFact(Solved);
		return TestEqual(TEXT("The fact grants once per still-unpublished completion"), Observer.Grants, ExpectedGrants)
			&& TestEqual(TEXT("Two originating events produce two resolution records"),
				Game.Instance->GetSubsystem<UQuestStateSubsystem>()->GetResolutionCount(Completion), 2);
	};
	{
		const FQuestWorld Game;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *Observer, Reward);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		if (!Complete(Game, *Fixture.Graph, StepPath, Solved)) return false;
		USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, StepTag(*Fixture.Graph, StepPath));
		if (!Complete(Game, *Fixture.Graph, StepPath, Solved)) return false;
		if (!TestEqual(TEXT("Only the direct wrapper route grants before the fact"), Observer->Grants, bWrapper ? 2 : 0)) return false;
		if (bEndDuringGrant)
		{
			Observer->FirstGrant = [&] { USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Fixture.Graph); };
			Game.Instance->GetSubsystem<UWorldStateSubsystem>()->AddFact(Solved);
			return TestEqual(TEXT("Stopping in the first reward cancels the remaining Gate arrival"), Observer->Grants, 1)
				&& TestEqual(TEXT("The first completed resolution stays in history"),
					Game.Instance->GetSubsystem<UQuestStateSubsystem>()->GetResolutionCount(Completion), 1);
		}
		if (bCaptureDuringGrant)
		{
			Observer->FirstGrant = [&]
			{
				FSimpleQuestSaveSnapshot Partial;
				TestEqual(TEXT("Capture cannot take a partial Gate dispatch"),
					USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Busy);
				Game.Instance->GetTimerManager().SetTimerForNextTick([&]
				{
					TestEqual(TEXT("Capture after dispatch succeeds"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World,
						Snapshot), EQuestSnapshotCaptureResult::Captured);
				});
			};
			if (!CheckAfterFact(Game, *Observer, 2)) return false;
			Game.Instance->GetTimerManager().Tick(0.016f);
		}
		else
		{
			if (!bRestore) return CheckAfterFact(Game, *Observer, 2);
			Snapshot = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
			if (!TestTrue(TEXT("The save captures both waiting events"), Snapshot.DeferredEntryQueues.Num() == 1
				&& Snapshot.DeferredEntryQueues.CreateConstIterator().Value().Activations.Num() == 2)) return false;
		}
	}
	const FQuestWorld Restored;
	TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
	ObserveXP(Restored, *Observer, Reward);
	USimpleQuestBlueprintLibrary::RestoreQuestState(Restored.World, Snapshot);
	return CheckAfterFact(Restored, *Observer, bWrapper || bCaptureDuringGrant ? 0 : 2);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDelayedCompletionIdentity_CaptureInFirstGateReward, FQuestDelayedCompletionIdentity, "SimpleQuest.Compile.DelayedCompletionIdentity.CaptureInFirstGateReward", QuestCompilePublicationTests::Flags)
bool FQuestDelayedCompletionIdentity_CaptureInFirstGateReward::RunTest(const FString&)
{
	return RunVariant(TEXT("CaptureInFirstGateReward"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDelayedCompletionIdentity_EndInFirstGateReward, FQuestDelayedCompletionIdentity, "SimpleQuest.Compile.DelayedCompletionIdentity.EndInFirstGateReward", QuestCompilePublicationTests::Flags)
bool FQuestDelayedCompletionIdentity_EndInFirstGateReward::RunTest(const FString&)
{
	return RunVariant(TEXT("EndInFirstGateReward"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDelayedCompletionIdentity_Gate, FQuestDelayedCompletionIdentity, "SimpleQuest.Compile.DelayedCompletionIdentity.Gate", QuestCompilePublicationTests::Flags)
bool FQuestDelayedCompletionIdentity_Gate::RunTest(const FString&)
{
	return RunVariant(TEXT("Gate"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDelayedCompletionIdentity_GateAfterRestore, FQuestDelayedCompletionIdentity, "SimpleQuest.Compile.DelayedCompletionIdentity.GateAfterRestore", QuestCompilePublicationTests::Flags)
bool FQuestDelayedCompletionIdentity_GateAfterRestore::RunTest(const FString&)
{
	return RunVariant(TEXT("GateAfterRestore"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDelayedCompletionIdentity_Wrapper, FQuestDelayedCompletionIdentity, "SimpleQuest.Compile.DelayedCompletionIdentity.Wrapper", QuestCompilePublicationTests::Flags)
bool FQuestDelayedCompletionIdentity_Wrapper::RunTest(const FString&)
{
	return RunVariant(TEXT("Wrapper"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDelayedCompletionIdentity_WrapperAfterRestore, FQuestDelayedCompletionIdentity, "SimpleQuest.Compile.DelayedCompletionIdentity.WrapperAfterRestore", QuestCompilePublicationTests::Flags)
bool FQuestDelayedCompletionIdentity_WrapperAfterRestore::RunTest(const FString&)
{
	return RunVariant(TEXT("WrapperAfterRestore"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestEndAfterRecompile, "SimpleQuest.Compile.EndRunAfterRecompile",
	QuestCompilePublicationTests::Flags)
bool FQuestEndAfterRecompile::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture A(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture B(*(TEXT("/Temp/") + UniqueName()));
	A.Graph->SetQuestlineID(UniqueName());
	B.Graph->SetQuestlineID(UniqueName());
	SetReplay(*A.Graph, true);
	AssignMissingPlacementIds(*A.Graph);
	AssignMissingPlacementIds(*B.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Two independent quests have playable entries"), StartFirst(*A.Graph) && StartFirst(*B.Graph)
		&& Compiler.Compile(A.Graph) && Compiler.Compile(B.Graph))) return false;
	const FQuestWorld Game;
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, A.Graph);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, B.Graph);
	if (!TestTrue(TEXT("Both objectives are active"), Game.IsActive(*A.Graph, TEXT("First")) && Game.IsActive(*B.Graph, TEXT("First")))) return false;
	FSimpleQuestSaveSnapshot Snapshot;
	if (!TestEqual(TEXT("Both active placements can be saved"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Snapshot),
		EQuestSnapshotCaptureResult::Captured)) return false;
	TArray<UQuestlineNode_Step*> Steps;
	A.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	EntryOf(*A.Graph->QuestlineEdGraph)->FindPinChecked(TEXT("Entered"))->BreakAllPinLinks();
	if (!TestTrue(TEXT("Recompile the asset with a different entry"),
		Steps.Num() == 2 && Wire(EntryOf(*A.Graph->QuestlineEdGraph), TEXT("Entered"), Steps[1], TEXT("Activate"))
		&& Compiler.Compile(A.Graph))) return false;
	USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, A.Graph);
	TestFalse(TEXT("End releases the objective held by the current game instance"), Game.IsActive(*A.Graph, TEXT("First")));
	TestTrue(TEXT("The other quest is still playing"), Game.IsActive(*B.Graph, TEXT("First")));
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, A.Graph);
	TestTrue(TEXT("Replay in the same game instance uses its published entry"), Game.IsActive(*A.Graph, TEXT("First")));
	TestFalse(TEXT("Replay does not start the entry of the recompiled asset"), Game.IsActive(*A.Graph, TEXT("Second")));
	USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, A.Graph);
	if (!TestFalse(TEXT("Restore must reactivate the original objective"), Game.IsActive(*A.Graph, TEXT("First")))) return false;
	if (!RestoreChecked(*this, Game.World, Snapshot)) return false;
	return TestTrue(TEXT("Restore uses the registered instance after recompile"), Game.IsActive(*A.Graph, TEXT("First")));
}

class FQuestTriggerSessionTest : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestTriggerSessionTest::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Setup;
	if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
	auto& Source = Setup.Source;
	const FQuestWorld Game;
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
	const auto Tag = StepTag(*Source.Graph, TEXT("First"));
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	const TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	// Signal dispatch deduplicates by listener and handler. Observe each message independently.
	const TStrongObjectPtr<UQuestEditingStartObserver> Deactivations(NewObject<UQuestEditingStartObserver>());
	const auto Count = &UQuestEditingStartObserver::CountFeedback;
	bool bReset = false;
	const auto Reset = [&] { bReset = true; USimpleQuestBlueprintLibrary::ResetQuestState(Game.World); };
	if (Scenario == TEXT("ResetOnProgress"))
	{
		const TStrongObjectPtr<UQuestEditingProgressObserver> Progress(NewObject<UQuestEditingProgressObserver>());
		Signals->SubscribeRawMessage<FQuestTriggerResponseEvent>(Tag, Observer.Get(), Count);
		Signals->SubscribeMessage(Tag, Progress.Get(), &UQuestEditingProgressObserver::Observe, FSignalRoutingDefaults::ExactOnly);
		auto* Probe = Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag));
		if (!Probe) return false;
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Previous(Probe);
		Progress->Watch(*Probe);
		// An observer of the old activation cannot resolve a new one under the same tag.
		const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
		int32 DirectWrites = 0;
		Progress->OnDirect = [&]
		{
			USimpleQuestBlueprintLibrary::ResolveQuest(Game.World, Tag, Solved);
			if (auto* Replacement = Setup.Get(Game); Replacement && Replacement != Probe)
			{
				Replacement->SetCurrentElements(++DirectWrites);
			}
		};
		Progress->OnProgress = [&] { Reset(); USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph); };
		Probe->SetCurrentElements(1);
		Progress->OnProgress = nullptr;
		TestEqual(TEXT("The original progress reaches its direct observer across Reset"), Progress->DirectProgress, 1);
		auto* Current = Setup.Get(Game);
		if (!TestTrue(TEXT("New activation owns a distinct objective"), Previous->IsReleased() && Current && Current != Probe)) return false;
		TStrongObjectPtr<UQuestEditingProgressObserver> Next(NewObject<UQuestEditingProgressObserver>());
		Next->Watch(*Current);
		Signals->SubscribeRawMessage<FQuestTriggerDeactivatedEvent>(Tag, Deactivations.Get(), Count);
		Previous->PublishObservations(Solved);
		Progress->OnDirect = nullptr;
		TestEqual(TEXT("Both old progress callbacks attempted a direct write to the replacement"), DirectWrites, 2);
		TestEqual(TEXT("Direct progress delivered once per report"), Progress->DirectProgress, 2);
		TestEqual(TEXT("Direct refusal"), Progress->Refusals, 1);
		TestEqual(TEXT("Direct deactivation"), Progress->Deactivations, 1);
		TestEqual(TEXT("Direct satisfaction"), Progress->Satisfied, 1);
		TestEqual(TEXT("No message on the replacement"), Next->DirectProgress + Next->Refusals + Next->Deactivations + Next->Satisfied, 0);
		TestEqual(TEXT("Only live progress reaches the manager"), Progress->Reports, 1);
		TestTrue(TEXT("The replacement stays at its starting count"), Setup.Get(Game) == Current && Current->GetCurrentElements() == 0);
		TestEqual(TEXT("No new outcome"), Game.Instance->GetSubsystem<UQuestStateSubsystem>()->GetResolutionCount(Tag), 0);
	}
	else if (Scenario == TEXT("ResetOnTrigger"))
	{
		const auto Second = StepTag(*Source.Graph, TEXT("Second"));
		USimpleQuestBlueprintLibrary::SetQuestBlocked(Game.World, Second, FQuestEventPayload{}, true);
		Signals->SubscribeRawMessage<FQuestProgressRefusedEvent>(Second, Observer.Get(), Count);
		auto* Probe = Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag));
		if (!Probe) return false;
		FGameplayTagContainer Both(Tag);
		Both.AddTag(Second);
		auto* Trigger = SpawnTrigger(*Game.World, Both);
		Trigger->SendTriggerEvent();
		if (!TestEqual(TEXT("A control fire reports the second step's blocker"), Observer->TriggerFeedback, 1)) return false;
		Observer->TriggerFeedback = 0;
		Probe->OnTriggered = Reset;
		Trigger->SendTriggerEvent();
	}
	else
	{
		Signals->SubscribeRawMessage<FQuestTriggerResponseEvent>(Tag, Observer.Get(), Count);
		Signals->SubscribeRawMessage<FQuestTriggerDeactivatedEvent>(Tag, Deactivations.Get(), Count);
		Signals->SubscribeMessage(Tag, Observer.Get(), &UQuestEditingStartObserver::ObserveEnded, FSignalRoutingDefaults::ExactOnly);
		if (Scenario == TEXT("ResetOnEnd")) Observer->FirstStart = Reset;
		if (!Complete(Game, *Source.Graph, TEXT("First"), FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")))) return false;
	}
	const bool bControl = Scenario == TEXT("Complete");
	return TestEqual(TEXT("The callback actually replaced the session"), bReset, !bControl)
		&& TestEqual(TEXT("Only the original session may receive follow-up feedback"), Observer->TriggerFeedback, bControl ? 1 : 0)
		&& TestEqual(TEXT("Only the original session may receive deactivation"), Deactivations->TriggerFeedback, bControl ? 1 : 0);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestTriggerSessionTest_Complete, FQuestTriggerSessionTest, "SimpleQuest.Runtime.Trigger.SessionBoundary.Complete", QuestCompilePublicationTests::Flags)
bool FQuestTriggerSessionTest_Complete::RunTest(const FString&)
{
	return RunVariant(TEXT("Complete"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestTriggerSessionTest_ResetOnEnd, FQuestTriggerSessionTest, "SimpleQuest.Runtime.Trigger.SessionBoundary.ResetOnEnd", QuestCompilePublicationTests::Flags)
bool FQuestTriggerSessionTest_ResetOnEnd::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetOnEnd"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestTriggerSessionTest_ResetOnProgress, FQuestTriggerSessionTest, "SimpleQuest.Runtime.Trigger.SessionBoundary.ResetOnProgress", QuestCompilePublicationTests::Flags)
bool FQuestTriggerSessionTest_ResetOnProgress::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetOnProgress"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestTriggerSessionTest_ResetOnTrigger, FQuestTriggerSessionTest, "SimpleQuest.Runtime.Trigger.SessionBoundary.ResetOnTrigger", QuestCompilePublicationTests::Flags)
bool FQuestTriggerSessionTest_ResetOnTrigger::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetOnTrigger"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestTriggerPlacementTest, "SimpleQuest.Runtime.Trigger.PlacementIdentity",
	QuestCompilePublicationTests::Flags)
bool FQuestTriggerPlacementTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FPlacementGraphs Layout;
	if (!Layout.Build(false)) return false;
	auto& [Child,Left,Right] = Layout;
	const FQuestWorld Game;
	const auto Alias = StepTag(*Child.Graph, TEXT("First"));
	const auto Local = StepTag(*Left.Graph, TEXT("Placement.First"));
	auto Probe = [&](UQuestlineGraph* Graph)
	{
		return Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(
			Game.World, StepTag(*Graph, TEXT("Placement.First"))));
	};
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Left.Graph);
	if (!TestNotNull(TEXT("The first placement is live"), Probe(Left.Graph))) return false;
	FGameplayTagContainer Watched;
	Watched.AddTag(Alias);
	Watched.AddTag(Local);
	auto* Trigger = SpawnTrigger(*Game.World, Watched);
	Trigger->SendTriggerEvent();
	TestEqual(TEXT("Two names of one step count once"), Probe(Left.Graph)->Triggers, 1);
	Trigger->RemoveTagsFromTrigger(FGameplayTagContainer(Local));
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Right.Graph);
	if (!TestNotNull(TEXT("The second placement is live"), Probe(Right.Graph))) return false;
	// A watched tag and the global class route must agree on the same two live placements.
	const auto CheckBoth = [&](const TCHAR* Route, auto&& Fire)
	{
		Probe(Left.Graph)->Triggers = Probe(Right.Graph)->Triggers = 0;
		Fire();
		for (auto* Graph : {Left.Graph, Right.Graph})
		{
			const auto* Recipient = Probe(Graph);
			TestEqual(FString::Printf(TEXT("%s reaches %s once"), Route, *Graph->GetPathName()),
				Recipient ? Recipient->Triggers : -1, 1);
		}
	};
	CheckBoth(TEXT("Shared name"), [&] { Trigger->SendTriggerEvent(); });
	CheckBoth(TEXT("Class filter"), [&]
	{
		Game.Instance->GetSubsystem<USignalSubsystem>()->PublishMessage(
			FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.QuestTrigger")), FQuestTriggerFiredEvent(Trigger->GetOwner()));
	});
	// Start the standalone child before its name is also registered as an alias of both placements.
	// HQ-IDENTITY. Reset one contributor while its sibling still owns the same outcome.
	const auto Outcome = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const auto Sibling = StepTag(*Right.Graph, TEXT("Placement.First"));
	auto HasPath = [&](FGameplayTag Tag) { return Game.Instance->GetSubsystem<UWorldStateSubsystem>()->HasFact(
		FQuestTagComposer::ResolvePathFactTag(Tag, Outcome.GetTagName())); };
	if (!CompleteInstance(Probe(Left.Graph), Outcome) || !CompleteInstance(Probe(Right.Graph), Outcome)) return false;
	if (!TestTrue(TEXT("Both placements contributed"), HasPath(Local) && HasPath(Sibling) && HasPath(Alias))) return false;
	USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, Local);
	TestTrue(TEXT("Only the restarted placement drops its path"), !HasPath(Local) && HasPath(Sibling) && HasPath(Alias));

	USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Child.Graph);
	auto* Standalone = Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Alias));
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Left.Graph);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Right.Graph);
	if (!TestTrue(TEXT("The child is also running independently"), Standalone && Probe(Left.Graph) && Probe(Right.Graph)
		&& Standalone != Probe(Left.Graph)
		&& Standalone != Probe(Right.Graph))) return false;
	auto* LocalOnly = SpawnTrigger(*Game.World, FGameplayTagContainer(Local));
	Probe(Left.Graph)->Triggers = Probe(Right.Graph)->Triggers = Standalone->Triggers = 0;
	LocalOnly->SendTriggerEvent();
	TestEqual(TEXT("The requested placement alone is selected"), Probe(Left.Graph)->Triggers, 1);
	TestEqual(TEXT("A sibling is not selected by an alias used for notification"), Probe(Right.Graph)->Triggers, 0);
	TestEqual(TEXT("A notification alias cannot target a standalone graph"), Standalone->Triggers, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompletionOwner, "SimpleQuest.Runtime.Trigger.RestartOnResolution", QuestCompilePublicationTests::Flags)
bool FQuestCompletionOwner::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Setup;
	if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
	auto& Graph = *Setup.Source.Graph;
	TArray<UQuestlineNode_Step*> Steps;
	Graph.QuestlineEdGraph->GetNodesOfClass(Steps);
	Steps[0]->TargetClasses.Add(TSoftClassPtr<AActor>(AActor::StaticClass()));
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(&Graph)) return false;
	const FQuestWorld Game;
	auto* Old = Setup.Start(Game);
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	Observer->FirstStart = [&] { USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, Setup.Tag); };
	Signals->SubscribeMessage(Setup.Tag, Observer.Get(), &UQuestEditingStartObserver::ObserveResolution, FSignalRoutingDefaults::ExactOnly);
	if (!CompleteInstance(Old, FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")))) return false;
	auto* Next = Cast<UQuestEditingObjectiveProbe>(Setup.Get(Game));
	if (!TestTrue(TEXT("Callback restarted the same placement"), Next && Next != Old)) return false;
	Signals->PublishMessage(FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.QuestTrigger")),
		FQuestTriggerFiredEvent(Game.World->SpawnActor<AActor>()));
	return TestEqual(TEXT("The replacement still receives the class event once"), Next->Triggers, 1);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCleanupOwnership, "SimpleQuest.Runtime.Trigger.CleanupOwnership", QuestCompilePublicationTests::Flags)
bool FQuestCleanupOwnership::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Setup;
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto& Graph = *Setup.Source.Graph;
	SetReplay(Graph,true);
	auto* First = StartFirst(Graph);
	if (!First) return false;
	First->ObjectiveClass = UQuestEditingObjectiveProbe::StaticClass();
	AssignMissingPlacementIds(Graph);
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Graph.QuestlineEdGraph);
	Exit->OutcomeTag = Solved;
	const FGuid Reward = AddXP(Graph,Solved,5);
	Graph.SetQuestlineID(UniqueName());
	FQuestlineGraphCompiler Compiler;
	if (!Wire(First,TEXT("Any Outcome"),Exit,TEXT("Outcome")) || !Compiler.Compile(&Graph)) return false;
	Setup.Tag = StepTag(Graph,TEXT("First"));
	enum class EChange { None, Reset, Load, Restart };
	for (const bool External : {false, true})
	for (const auto Change : {EChange::None, EChange::Reset, EChange::Load, EChange::Restart})
	{
		const FQuestWorld Game;
		auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		const auto Empty = API::CaptureQuestState(Game.World);
		TStrongObjectPtr<UQuestCompileRewardObserver> XP(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game,*XP,Reward);
		auto* Old = Setup.Start(Game);
		if (!Old) return false;
		bool Entered = false;
		auto Handle = State->OnAnyRegistryChanged.AddLambda([&]
		{
			if (Entered) return;
			Entered = true;
			TestEqual(TEXT("Cleanup runs before publication"), State->GetResolutionCount(Setup.Tag), 0);
			if (Change == EChange::Reset) API::ResetQuestState(Game.World);
			if (Change == EChange::Load) API::RestoreQuestState(Game.World, Empty);
			if (Change == EChange::Restart)
			{
				API::EndQuestlineRun(Game.World, Setup.Source.Graph);
				Setup.Start(Game);
			}
		});
		if (External) API::ResolveQuest(Game.World, Setup.Tag, Solved);
		else CompleteInstance(Old, Solved);
		State->OnAnyRegistryChanged.Remove(Handle);
		TestTrue(TEXT("Intercepted cleanup"), Entered);
		const auto Done = FQuestTagComposer::ResolveStateFactTag(Setup.Tag,EQuestStateLeaf::Completed);
		TestEqual(TEXT("Only the uninterrupted step writes Completed"),Game.Instance->GetSubsystem<UWorldStateSubsystem>()->HasFact(Done), Change == EChange::None);
		TestEqual(TEXT("One graph exit reward, none on external resolution or interruption"), XP->Grants, Change == EChange::None && !External ? 1 : 0);
		TestEqual(TEXT("Only the uninterrupted operation may resolve"), State->GetResolutionCount(Setup.Tag), Change == EChange::None ? 1 : 0);
		if (Change == EChange::Restart)
		{
			auto* Replacement = Cast<UQuestEditingObjectiveProbe>(Setup.Get(Game));
			if (!TestTrue(TEXT("A new activation survives"), Replacement && Replacement != Old)) continue;
			SpawnTrigger(*Game.World, FGameplayTagContainer(Setup.Tag))->SendTriggerEvent();
			TestEqual(TEXT("New activation receives one event"), Replacement->Triggers, 1);
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepReactivationTest, "SimpleQuest.Runtime.Trigger.ReactivateOnFactRemoval",
	QuestCompilePublicationTests::Flags)
bool FQuestStepReactivationTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Setup;
	if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass(), false)) return false;
	auto& Source = Setup.Source;
	const FQuestWorld Game;
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
	const auto Tag = StepTag(*Source.Graph, TEXT("First"));
	const auto Live = FQuestTagComposer::ResolveStateFactTag(Tag, EQuestStateLeaf::Live);
	auto* Before = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag);
	TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	Observer->FirstStart = [&] { USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, Tag); };
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Live, Observer.Get(),
		&UQuestEditingStartObserver::ObserveFactRemoved, FSignalRoutingDefaults::ExactOnly);
	USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Tag);
	auto* After = Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag));
	if (!TestTrue(TEXT("The same step has a new activation"), Before && After && Before != After)) return false;
	const auto* State = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	TestTrue(TEXT("The replacement stays live"), State->HasFact(Live));
	TestFalse(TEXT("The old activation cannot deactivate its replacement"),
		State->HasFact(FQuestTagComposer::ResolveStateFactTag(Tag, EQuestStateLeaf::Deactivated)));
	auto* Trigger = SpawnTrigger(*Game.World, FGameplayTagContainer(Tag));
	Trigger->SendTriggerEvent();
	TestEqual(TEXT("The replacement kept its trigger subscription"), After->Triggers, 1);
	Game.Instance->GetSubsystem<USignalSubsystem>()->PublishMessage(Tag, FQuestTriggerFiredEvent(Trigger->GetOwner()));
	TestEqual(TEXT("A single-channel fire reaches exactly one subscription"), After->Triggers, 2);
	const TStrongObjectPtr<UQuestEditingStartObserver> Watch(NewObject<UQuestEditingStartObserver>());
	Watch->FirstStart = [&] { Trigger->AddTagsToTrigger(FGameplayTagContainer(Tag)); };
	Trigger->OnQuestTriggerDeactivated.AddDynamic(Watch.Get(), &UQuestEditingStartObserver::OnTriggerRemoved);
	Trigger->RemoveTagsFromTrigger(FGameplayTagContainer(Tag));
	return TestTrue(TEXT("Re-watching in a callback keeps both the tag and its registration"),
		Trigger->GetRegisteredStepTagsToTrigger().HasTagExact(Tag)
		&& Game.Instance->GetSubsystem<UQuestStateSubsystem>()->GetActiveTriggersForTag(Tag).Num() == 1);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestTriggerOwnsTargets, "SimpleQuest.Runtime.Trigger.OriginalRecipients",
	QuestCompilePublicationTests::Flags)
bool FQuestTriggerOwnsTargets::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture First(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Replaced(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Last(*(TEXT("/Temp/") + UniqueName()));
	const FQuestWorld Game;
	FGameplayTagContainer Targets;
	for (auto* Fixture : {&First, &Replaced, &Last})
	{
		auto& Graph = *Fixture->Graph;
		Graph.SetQuestlineID(UniqueName());
		SetReplay(Graph, true);
		auto* Step = StartFirst(Graph);
		if (!Step) return false;
		Step->ObjectiveClass = UQuestEditingObjectiveProbe::StaticClass();
		FQuestlineGraphCompiler Compiler;
		if (!Compiler.Compile(&Graph)) return false;
		Targets.AddTag(StepTag(Graph, TEXT("First")));
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, &Graph);
	}
	auto Probe = [&](UQuestlineGraph* Graph)
	{
		return Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(
			Game.World, StepTag(*Graph, TEXT("First"))));
	};
	auto* Trigger = SpawnTrigger(*Game.World, Targets);
	auto* Before = Probe(Replaced.Graph);
	if (!TestTrue(TEXT("All three recipients are live"), Probe(First.Graph) && Before && Probe(Last.Graph))) return false;
	Probe(First.Graph)->OnTriggered = [&]
	{
		USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Replaced.Graph);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Replaced.Graph);
	};
	Trigger->SendTriggerEvent();
	auto* After = Probe(Replaced.Graph);
	if (!TestTrue(TEXT("The middle objective was replaced inside the first callback"), After && After != Before)) return false;
	TestEqual(TEXT("An independent listener still receives the action"), Probe(Last.Graph)->Triggers, 1);
	TestEqual(TEXT("A replacement waits for a fresh trigger"), After->Triggers, 0);
	Probe(First.Graph)->OnTriggered = nullptr;
	Trigger->SendTriggerEvent();
	return TestEqual(TEXT("The replacement receives the next action once"), After->Triggers, 1);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolutionOwnerTest, "SimpleQuest.Runtime.Terminal.ExternalResolution", QuestCompilePublicationTests::Flags)
bool FQuestResolutionOwnerTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const FQuestWorld Game;
	TStrongObjectPtr<UCountingQuestObjective> Old(Graph.Start(Game));
	if (!Old) return false;
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	const auto Completed = FQuestTagComposer::ResolveStateFactTag(Graph.Tag, EQuestStateLeaf::Completed);
	if (!Completed.IsValid()) return false;
	TStrongObjectPtr<UQuestEditingStartObserver> Added(NewObject<UQuestEditingStartObserver>());
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeRawMessage<FWorldStateFactAddedEvent>(
		Completed, Added.Get(), &UQuestEditingStartObserver::CountFeedback);
	TArray<int32> Counts;
	const auto Watch = Facts->OnAnyFactChanged.AddLambda([&] { Counts.Add(Facts->GetFactValue(Completed)); });
	ON_SCOPE_EXIT { Facts->OnAnyFactChanged.Remove(Watch); };
	USimpleQuestBlueprintLibrary::ResolveQuest(Game.World, Graph.Tag, Solved);
	TestTrue(TEXT("Subscriber sees the first completion"), Counts == TArray<int32>{1});
	TestEqual(TEXT("Completion became present"), Added->TriggerFeedback, 1);
	TestNull(TEXT("External outcome retires the objective"), Graph.Get(Game));
	// Simulate an old async response on the actual retired object.
	if (!CompleteInstance(Old.Get(), Solved)) return false;
	TestEqual(TEXT("Only external resolution recorded"), State->GetResolutionCount(Graph.Tag), 1);
	USimpleQuestBlueprintLibrary::ResolveQuest(Game.World, Graph.Tag, Solved, true);
	TestEqual(TEXT("Explicit override adds one record"), State->GetResolutionCount(Graph.Tag), 2);
	TestEqual(TEXT("Completion projection counts both records"), Facts->GetFactValue(Completed), 2);
	TestTrue(TEXT("Subscriber observes both committed counts once"), Counts == TArray<int32>({1, 2}));
	TestEqual(TEXT("No second presence event"), Added->TriggerFeedback, 1);
	TestNull(TEXT("Override does not restart the objective"), Graph.Get(Game));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestImmediateCycleTest, "SimpleQuest.Runtime.Terminal.ImmediateCycle", QuestCompilePublicationTests::Flags)
bool FQuestImmediateCycleTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	auto& Root = *Source.Graph->QuestlineEdGraph;
	auto* A = AddNode<UQuestlineNode_AddFact>(Root);
	auto* B = AddNode<UQuestlineNode_AddFact>(Root);
	if (!Wire(EntryOf(Root), TEXT("Entered"), A, TEXT("Enter")) || !Wire(A, TEXT("Forward"), B, TEXT("Enter"))) return false;
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Finite path compiles"), Compiler.Compile(Source.Graph))) return false;
	const auto Before = Source.Graph->GetCompiledNodes();
	// Loaded or imported assets can bypass the interactive schema.
	B->FindPinChecked(TEXT("Forward"))->MakeLinkTo(A->FindPinChecked(TEXT("Enter")));
	AddExpectedMessagePlain(TEXT("Unconditional forward cycle"), EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("Unconditional cycle breaks compilation"), Compiler.Compile(Source.Graph));
	TestTrue(TEXT("Previous definition is intact"), Before.OrderIndependentCompareEqual(Source.Graph->GetCompiledNodes()));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStartOwnershipTest, "SimpleQuest.Ownership.StartReservation", QuestCompilePublicationTests::Flags)
bool FQuestStartOwnershipTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Setup;
	if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass(), false)) return false;
	const FQuestWorld Game;
	API::StartQuestline(Game.World, Setup.Source.Graph);
	const auto Tag = StepTag(*Setup.Source.Graph, TEXT("First"));
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	API::DeactivateQuest(Game.World, Tag);
	const int32 Entries = State->GetEntryCount(Tag);
	const int32 Starts = UQuestEditingObjectiveProbe::Activations;
	const auto Removed = FQuestTagComposer::ResolveStateFactTag(Tag, EQuestStateLeaf::Deactivated);
	TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	bool bReentered = false;
	Observer->FirstStart = [&] { bReentered = true; API::ActivateQuest(Game.World, Tag); };
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Removed, Observer.Get(),
		&UQuestEditingStartObserver::ObserveFactRemoved, FSignalRoutingDefaults::ExactOnly);
	API::ActivateQuest(Game.World, Tag);
	TestTrue(TEXT("The observer really tried the same start"), bReentered);
	TestEqual(TEXT("One arrival"), State->GetEntryCount(Tag) - Entries, 1);
	TestEqual(TEXT("One objective"), UQuestEditingObjectiveProbe::Activations - Starts, 1);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRevokedAuthorityTest, "SimpleQuest.Ownership.Revocation", QuestCompilePublicationTests::Flags)
bool FQuestRevokedAuthorityTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A, B;
	if (!A.Build(UQuestEditingObjectiveProbe::StaticClass()) || !B.Build()) return false;
	const FQuestWorld Game;
	auto* Step = Cast<UQuestEditingObjectiveProbe>(A.Start(Game));
	if (!Step) return false;
	TStrongObjectPtr<UQuestEditingObjectiveProbe> Retained(Step);
	bool Cleanup = false;
	Step->OnInterruptedDeactivation = [&] { Cleanup = true; B.Start(Game); };
	Step->SetCurrentElements(1);
	if (!TestEqual(TEXT("Control sets live progress before interruption"), Step->GetCurrentElements(), 1)) return false;
	FSimpleQuestObjectiveSaveState Forged = Step->CaptureObjectiveState();
	Forged.CurrentElements = 2;
	Step->RestoreObjectiveState(Forged);
	TestEqual(TEXT("A foreign restore cannot edit the running objective"), Step->GetCurrentElements(), 1);
	Step->DispatchTryCompleteObjective({});
	TestEqual(TEXT("A direct trigger reaches the live objective"), Step->Triggers, 1);
	Step->SetCurrentElements(1);
	API::DeactivateQuest(Game.World, A.Tag);
	TestTrue(TEXT("Author cleanup was called"), Cleanup);
	TestNull(TEXT("Cleanup cannot issue gameplay commands"), B.Get(Game));
	Step->DispatchTryCompleteObjective({});
	TestEqual(TEXT("Keeping a UObject alive does not keep its authority"), Step->Triggers, 1);
	Step->SetCurrentElements(0);
	TestEqual(TEXT("An old progress callback cannot edit retired state"), Step->GetCurrentElements(), 1);
	Step->RestoreObjectiveState(Forged);
	TestEqual(TEXT("Retired state cannot be rewritten by a load callback"), Step->GetCurrentElements(), 1);
	for (FName Field : {FName(TEXT("CurrentElements")), FName(TEXT("MaxElements"))})
	{
		const auto* Property = FindFProperty<FIntProperty>(UCountingQuestObjective::StaticClass(), Field);
		TestTrue(TEXT("Legacy Blueprint progress setters remain usable"),
			Property && Property->HasAllPropertyFlags(CPF_BlueprintVisible) && !Property->HasAnyPropertyFlags(CPF_BlueprintReadOnly));
	}
	TestNotNull(TEXT("A fresh gameplay command works"), B.Start(Game));
	// The old public game-adapter path remains valid outside the revoked callback.
	API::ResetQuestState(Game.World);
	TestNull(TEXT("Public reset releases the original run"), B.Get(Game));
	TestNotNull(TEXT("Public Reset + Start reaches a replacement"), A.Start(Game));
	TestNull(TEXT("The previous activation did not resume"), B.Get(Game));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestReplyLifetimeTest, "SimpleQuest.Ownership.ReplyLifetime", QuestCompilePublicationTests::Flags)
bool FQuestReplyLifetimeTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	SetReplay(*Graph.Source.Graph, true);
	if (!Graph.Build()) return false;
	const FQuestWorld Game, Other;
	auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
	auto* Foreign = Other.Instance->GetSubsystem<UQuestManagerSubsystem>();
	for (const bool bReset : {false, true})
	{
		if (!TestNotNull(TEXT("First activation"), Graph.Start(Game))) return false;
		const auto Old = Manager->PrepareCancellation(Graph.Tag);
		if (!TestTrue(TEXT("An activation owns a cancellation"), Old.IsValid())) return false;
		if (bReset) API::ResetQuestState(Game.World);
		else API::EndQuestlineRun(Game.World, Graph.Source.Graph);
		auto* Replacement = Graph.Start(Game);
		if (!TestNotNull(TEXT("Replacement activation"), Replacement)) return false;
		TestFalse(TEXT("Stale reply"), Manager->SubmitReply(Old));
		auto Fresh = Manager->PrepareCancellation(Graph.Tag);
		TestFalse(TEXT("Other game instance"), Foreign->SubmitReply(Fresh));
		TestTrue(TEXT("The current activation survives"), Graph.Get(Game) == Replacement);
		TestTrue(TEXT("Fresh reply accepted"), Manager->SubmitReply(Fresh));
		TestFalse(TEXT("Duplicate reply refused"), Manager->SubmitReply(Fresh));
		TestNull(TEXT("Only fresh reply cancelled the target"), Graph.Get(Game));
		API::ResetQuestState(Game.World);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestTriggerRebuildTest, "SimpleQuest.Ownership.TriggerProjection", QuestCompilePublicationTests::Flags)
bool FQuestTriggerRebuildTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	const FQuestWorld Game;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	auto* Trigger = SpawnTrigger(*Game.World, FGameplayTagContainer(Graph.Tag));
	FSimpleQuestSaveSnapshot Empty, Live;
	if (API::TryCaptureWithoutAdvancing(Game.World, Empty) != EQuestSnapshotCaptureResult::Captured || !Graph.Start(Game)) return false;
	TestTrue(TEXT("A normal start installs the handles"), Trigger->IsWatchingActivePlacement(Graph.Tag));
	if (API::TryCaptureWithoutAdvancing(Game.World, Live) != EQuestSnapshotCaptureResult::Captured) return false;
	for (int32 Index = 0; Index < 2; ++Index)
	{
		API::RestoreQuestState(Game.World, Empty);
		TestFalse(TEXT("An old subscription cannot survive replacement"), Trigger->IsWatchingActivePlacement(Graph.Tag));
		API::RestoreQuestState(Game.World, Live);
		TestTrue(TEXT("The trigger tracks the restored placement"), Trigger->IsWatchingActivePlacement(Graph.Tag));
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestForeignHoldTest, "SimpleQuest.Ownership.HoldAuthority", QuestCompilePublicationTests::Flags)
bool FQuestForeignHoldTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const FQuestWorld First, Second;
	const auto Mine = API::HoldQuestAdvancement(First.World, Graph.Tag, TEXT("First"), true);
	const auto Theirs = API::HoldQuestAdvancement(Second.World, Graph.Tag, TEXT("Second"), true);
	if (!Mine.IsValid() || !Theirs.IsValid()) return false;
	auto* Other = Second.Instance->GetSubsystem<UQuestManagerSubsystem>();
	API::ReleaseQuestAdvancement(Second.World, Mine);
	TestTrue(TEXT("A hold belongs to the issuing game"), Other->HasOutstandingAdvancement());
	API::ReleaseQuestAdvancement(First.World, Mine);
	API::ReleaseQuestAdvancement(Second.World, Theirs);
	TestFalse(TEXT("Each owner can release its own hold"), Other->HasOutstandingAdvancement());
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRevocationDirectTest, "SimpleQuest.Ownership.DirectCommandsInCleanup", QuestCompilePublicationTests::Flags)
bool FQuestRevocationDirectTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A, B;
	if (!A.Build(UQuestEditingObjectiveProbe::StaticClass()) || !B.Build()) return false;
	const FQuestWorld Game;
	auto* Objective = Cast<UQuestEditingObjectiveProbe>(A.Start(Game));
	auto* Other = B.Start(Game);
	if (!Objective || !Other) return false;
	bool Cleanup = false;
	Objective->OnInterruptedDeactivation = [&]
	{
		Cleanup = true;
		API::EndQuestlineRun(Game.World, B.Source.Graph);
		const auto Hold = API::HoldQuestAdvancement(Game.World, B.Tag, TEXT("Retired"), true);
		TestFalse(TEXT("Retired objective cannot allocate new work"), Hold.IsValid());
	};
	API::DeactivateQuest(Game.World, A.Tag);
	TestTrue(TEXT("Ran cleanup"), Cleanup);
	TestTrue(TEXT("Retirement cannot terminate another run"), B.Get(Game) == Other);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompositeExtension, "SimpleQuest.Ownership.CompositeObjective", QuestCompilePublicationTests::Flags)
bool FQuestCompositeExtension::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using FProbe = UQuestEditingObjectiveProbe;
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	for (bool All : {true,false})
	for (bool Reverse : {true,false})
	{
		FCountingGraph Graph;
		const FQuestWorld Game;
		if (!Graph.Build(FProbe::StaticClass())) return false;
		auto* Root = Cast<FProbe>(Graph.Start(Game));
		if (!Root) return false;
		int32 Parts = 0, Finishes = 0;
		Root->OnPart = [&]
		{
			if (++Parts == (All ? 2 : 1))
			{
				++Finishes;
				Root->SetCurrentElements(2);
				Root->CompleteByAddingProgress(Solved);
			}
		};
		const auto CreatePart = [&]()
		{
			auto* Part = NewObject<FProbe>(Root);
			FQuestObjectiveAuthoredConfig Config;
			Config.NumElementsRequired = 3;
			Part->DispatchOnObjectiveActivated(Config, {}, Graph.Tag);
			Part->OnQuestObjectiveComplete.AddDynamic(Root, &FProbe::PartFinished);
			Part->SetCurrentElements(2);
			Part->OnTriggered = [=] { Part->CompleteByAddingProgress(Solved); };
			TestEqual(TEXT("Live child owns its progress"), Part->GetCurrentElements(), 2);
			return Part;
		};
		auto* A = CreatePart();
		auto* B = CreatePart();
		if (Reverse) Swap(A,B);
		A->DispatchTryCompleteObjective({});
		TestEqual(TEXT("Child receives its own trigger"), A->Triggers, 1);
		TestEqual(TEXT("Parent decides when it is done"), Finishes, All ? 0 : 1);
		B->DispatchTryCompleteObjective({});
		TestEqual(TEXT("Only live children finish"), Parts, All ? 2 : 1);
		TestEqual(TEXT("Parent resolves exactly once"), Finishes, 1);
	}
	// A composite can forward interruption itself or leave it to the framework.
	for (bool Forward : {true, false})
	{
		FCountingGraph Graph;
		const FQuestWorld Game;
		if (!Graph.Build(FProbe::StaticClass())) return false;
		auto* Root = Cast<FProbe>(Graph.Start(Game));
		if (!Root) return false;
		TStrongObjectPtr<FProbe> Child(NewObject<FProbe>(Root));
		Child->DispatchOnObjectiveActivated({}, {}, Graph.Tag);
		TStrongObjectPtr<FProbe> Leaf(NewObject<FProbe>(Child.Get()));
		Leaf->DispatchOnObjectiveActivated({}, {}, Graph.Tag);
		const TWeakObjectPtr<FProbe> WeakLeaf(Leaf.Get());
		auto* Target = Game.World->SpawnActor<AActor>();
		if (!Target) return false;
		Target->SetActorHiddenInGame(true);
		TStrongObjectPtr<FProbe> Effect(NewObject<FProbe>());
		Effect->ApplyTarget = [](UObject* Object, bool Enabled) { CastChecked<AActor>(Object)->SetActorHiddenInGame(!Enabled); };
		Game.Instance->GetSubsystem<UQuestStateSubsystem>()->OnQuestTargetVisibility.AddDynamic(Effect.Get(), &FProbe::RecordTarget);
		Leaf->SetTarget(Target, true);
		TestFalse(TEXT("Grandchild acquired the visible target"), Target->IsHidden());
		int32 LeafStops = 0;
		Leaf->OnInterruptedDeactivation = [&] { ++LeafStops; };
		TStrongObjectPtr<FProbe> Publisher(NewObject<FProbe>());
		Publisher->OnEnableTarget.AddDynamic(Child.Get(), &FProbe::RecordTarget);
		Publisher->SetTarget(Game.World, true);
		Child->OnInterruptedDeactivation = [&]
		{
			Publisher->OnEnableTarget.RemoveDynamic(Child.Get(), &FProbe::RecordTarget);
			Child->DispatchOnObjectiveDeactivated(EQuestObjectiveDeactivationReason::Interrupted);
			TestTrue(TEXT("Re-entry preserves the cleanup context"), Child->GetOwningStepTag() == Graph.Tag &&
				Child->GetDeactivationReason() == EQuestObjectiveDeactivationReason::Interrupted);
		};
		Root->OnEnableTarget.AddDynamic(Root, &FProbe::RecordTarget);
		Root->OnInterruptedDeactivation = [&]
		{
			Child->DispatchTryCompleteObjective({});
			// The extension owns the only reference to a grandchild. It can drop it during cleanup.
			Leaf.Reset();
			CollectGarbage(RF_NoFlags);
			if (Forward) Child->DispatchOnObjectiveDeactivated(Root->GetDeactivationReason());
			Root->SetTarget(Game.World, false);
		};
		USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Graph.Tag);
		Publisher->SetTarget(Game.World, true);
		Root->SetTarget(Game.World, false);
		TestEqual(TEXT("Grandchild survives until its own cleanup"), LeafStops, 1);
		TestTrue(TEXT("Grandchild interrupted exactly once"), WeakLeaf.IsValid() &&
			WeakLeaf->Interruptions == 1 && WeakLeaf->CompletionHooks == 0);
		TestTrue(TEXT("Grandchild released the actor"), Target->IsHidden());
		TestEqual(TEXT("One actual visibility pair"), Effect->TargetTransitions, TArray<bool>{true, false});
		TestEqual(TEXT("Child stops once"), Child->Interruptions, 1);
		TestEqual(TEXT("Child unsubscribed from the publisher"), Child->TargetTransitions, TArray<bool>{true});
		TestEqual(TEXT("Gameplay already revoked during parent cleanup"), Child->Triggers, 0);
		TestEqual(TEXT("Explicit local disable only during cleanup"), Root->TargetTransitions, TArray<bool>{false});
		CollectGarbage(RF_NoFlags);
		TestFalse(TEXT("The cleanup does not retain parts"), WeakLeaf.IsValid());
	}
	// The child completes first. Its cleanup may overlap its parent's or be forwarded later.
	using EReason = EQuestObjectiveDeactivationReason;
	enum class EOrder { InsideChild, Forwarded, Automatic };
	for (const EOrder Order : {EOrder::InsideChild, EOrder::Forwarded, EOrder::Automatic})
	{
		FCountingGraph Graph;
		const FQuestWorld Game;
		if (!Graph.Build(FProbe::StaticClass())) return false;
		auto* Root = Cast<FProbe>(Graph.Start(Game));
		if (!Root) return false;
		TStrongObjectPtr<FProbe> Child(NewObject<FProbe>(Root));
		FQuestObjectiveAuthoredConfig One;
		One.NumElementsRequired = 1;
		Child->DispatchOnObjectiveActivated(One, {}, Graph.Tag);
		TStrongObjectPtr<FProbe> Leaf(NewObject<FProbe>(Child.Get()));
		Leaf->DispatchOnObjectiveActivated({}, {}, Graph.Tag);
		TStrongObjectPtr<FProbe> Sibling(NewObject<FProbe>(Root));
		Sibling->DispatchOnObjectiveActivated(One, {}, Graph.Tag);
		Child->OnCompletedDeactivation = [&]
		{
			if (Order == EOrder::InsideChild)
			{
				Root->SetCurrentElements(2);
				Root->CompleteByAddingProgress(Solved);
				TestTrue(TEXT("Nested completion retired the tree before forwarding"),
					Root->CompletionHooks == 1 && Root->IsReleased() && Child->IsReleased() && Leaf->IsReleased());
			}
			Leaf->DispatchOnObjectiveDeactivated(Child->GetDeactivationReason());
		};
		Root->OnCompletedDeactivation = [&] { USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Graph.Source.Graph); };
		if (Order == EOrder::Forwarded)
			Root->OnInterruptedDeactivation = [&] { Child->DispatchOnObjectiveDeactivated(EReason::Completed); };
		Child->CompleteByAddingProgress(Solved);
		if (!TestTrue(TEXT("The part committed its result first"), Child->HasCompleted())) return false;
		if (Order == EOrder::InsideChild) Child->DispatchOnObjectiveDeactivated(EReason::Completed);
		else USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Graph.Tag);
		TestEqual(TEXT("Parent cleanup preserves a completed part's reason"), Child->CompletionHooks, 1);
		TestEqual(TEXT("A nested stop preserves the pending handoff to the leaf"), Leaf->CompletionHooks, 1);
		TestEqual(TEXT("Only parent interruption stops the unfinished sibling"), Sibling->Interruptions, Order == EOrder::InsideChild ? 0 : 1);
		TestEqual(TEXT("No fabricated sibling completion"), Sibling->CompletionHooks, 0);
		TestEqual(TEXT("No spurious interruption"), Child->Interruptions + Leaf->Interruptions, 0);
	}
	// A delayed reply may keep a child alive across a replacement and GC.
	for (bool Restore : {false, true})
	{
		FCountingGraph Graph;
		const FQuestWorld Game;
		if (!Graph.Build(FProbe::StaticClass())) return false;
		auto* Root = Graph.Start(Game);
		if (!Root) return false;
		const auto Snapshot = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
		TStrongObjectPtr<FProbe> Child(NewObject<FProbe>(Root));
		FQuestObjectiveAuthoredConfig Config;
		Config.NumElementsRequired = 3;
		Child->DispatchOnObjectiveActivated(Config, {}, Graph.Tag);
		Child->SetCurrentElements(2);
		Child->OnEnableTarget.AddDynamic(Child.Get(), &FProbe::RecordTarget);
		Child->SetTarget(Game.World, true);
		Child->OnTriggered = [&]
		{
			if (Restore)
			{
				TestTrue(TEXT("Nested restore accepted"), USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Game.World, Snapshot));
				USimpleQuestBlueprintLibrary::RestoreQuestGraphs(Game.World);
				FString Failure;
				TestFalse(TEXT("Replacement waits for the old callback to unwind"),
					USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(Game.World, Failure));
			}
			else
			{
				USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
				Graph.Start(Game);
			}
			Child->CompleteByAddingProgress(Solved);
		};
		Child->DispatchTryCompleteObjective({});
		FString Failure;
		if (Restore) TestTrue(TEXT("Ready after unwind"), USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(Game.World, Failure));
		CollectGarbage(RF_NoFlags);
		Child->DispatchTryCompleteObjective({});
		Child->SetTarget(Game.World, true);
		TestEqual(TEXT("Cancelled child only releases its target"), Child->TargetTransitions, TArray<bool>{true, false});
		TestTrue(TEXT("Late child cannot progress"), Child->Triggers == 1 && Child->GetCurrentElements() == 2);
		auto* NewRoot = Cast<FProbe>(Graph.Get(Game));
		if (!TestTrue(TEXT("Replacement retained"), NewRoot && NewRoot != Root && !NewRoot->HasCompleted())) return false;
		NewRoot->DispatchTryCompleteObjective({});
		TestEqual(TEXT("Replacement still receives input"), NewRoot->Triggers, 1);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestTargetLeaseTest, "SimpleQuest.Ownership.TargetLifetime", QuestCompilePublicationTests::Flags)
bool FQuestTargetLeaseTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	{
		const FQuestWorld Game;
		auto* Target = Game.World->SpawnActor<AActor>();
		auto* Owner = NewObject<UQuestEditingObjectiveProbe>(Target);
		auto* Early = NewObject<UQuestEditingObjectiveProbe>(Target);
		auto* Late = NewObject<UQuestEditingObjectiveProbe>(Target);
		Owner->OnEnableTarget.AddDynamic(Early, &UQuestEditingObjectiveProbe::RecordTarget);
		Owner->SetTarget(Target, true);
		Owner->OnEnableTarget.RemoveDynamic(Early, &UQuestEditingObjectiveProbe::RecordTarget);
		Owner->OnEnableTarget.AddDynamic(Late, &UQuestEditingObjectiveProbe::RecordTarget);
		Owner->SetTarget(Target, false);
		TestEqual(TEXT("Removed handler stays removed"), Early->TargetTransitions, TArray<bool>{true});
		TestEqual(TEXT("Replacement receives release"), Late->TargetTransitions, TArray<bool>{false});
	}
	// T05. The original self-bound observer can expire before the last owner releases.
	for (bool WithHUD : {false, true})
	{
		const FQuestWorld Game;
		auto* Target = Game.World->SpawnActor<AActor>();
		TStrongObjectPtr<UQuestEditingObjectiveProbe> First(NewObject<UQuestEditingObjectiveProbe>(Target));
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Last(NewObject<UQuestEditingObjectiveProbe>(Target));
		TStrongObjectPtr<UQuestEditingObjectiveProbe> HUD(NewObject<UQuestEditingObjectiveProbe>());
		auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		Target->SetActorHiddenInGame(true);
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Effect(NewObject<UQuestEditingObjectiveProbe>());
		Effect->ApplyTarget = [](UObject* Object, bool Enabled) { CastChecked<AActor>(Object)->SetActorHiddenInGame(!Enabled); };
		State->OnQuestTargetVisibility.AddDynamic(Effect.Get(), &UQuestEditingObjectiveProbe::RecordTarget);
		if (WithHUD) State->OnQuestTargetVisibility.AddDynamic(HUD.Get(), &UQuestEditingObjectiveProbe::RecordTarget);
		for (auto* Owner : {First.Get(), Last.Get()})
		{
			Owner->OnEnableTarget.AddDynamic(Owner, &UQuestEditingObjectiveProbe::RecordTarget);
			Owner->SetTarget(Target, true);
		}
		First->SetTarget(Target, false);
		TestEqual(TEXT("One initial enable"), Effect->TargetTransitions, TArray<bool>{true});
		TestEqual(TEXT("First receives local pair"), First->TargetTransitions, TArray<bool>{true, false});
		TestEqual(TEXT("Second receives its own enable"), Last->TargetTransitions, TArray<bool>{true});
		TWeakObjectPtr<UQuestEditingObjectiveProbe> Released(First.Get());
		First.Reset();
		CollectGarbage(RF_NoFlags);
		TestFalse(TEXT("A lease cannot retain a retired owner"), Released.IsValid());
		TestFalse(TEXT("The shared actor remains visible across GC"), Target->IsHidden());
		Last->SetTarget(Target, false);
		TestTrue(TEXT("The last release hides the actor even with an independent observer"), Target->IsHidden());
		if (WithHUD) TestEqual(TEXT("Observer receives exactly one pair"), HUD->TargetTransitions, TArray<bool>{true, false});
		TestEqual(TEXT("Live owner disables after original observer expires"), Last->TargetTransitions, TArray<bool>{true,false});
		TestEqual(TEXT("One physical pair across GC"), Effect->TargetTransitions, TArray<bool>{true,false});
		Effect->OnTargetReleased = [&] { Last->SetTarget(Target,true); };
		Last->SetTarget(Target,true);
		Last->SetTarget(Target,false);
		TestFalse(TEXT("Reacquisition in release wins"), Target->IsHidden());
		Last->SetTarget(Target,false);
		TestTrue(TEXT("Reacquired owner releases"), Target->IsHidden());
	}
	enum class EClaims { Single, SharedObserver, DistinctObservers, SilentFirst, SilentLast };
	for (const auto Claims : {EClaims::Single, EClaims::SharedObserver, EClaims::DistinctObservers, EClaims::SilentFirst, EClaims::SilentLast})
	for (bool ByClass : {false, true})
	for (bool Reverse : {false, true})
	{
		FCountingGraph A, B;
		if (!A.Build(UQuestEditingObjectiveProbe::StaticClass()) || !B.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
		const FQuestWorld Game;
		UObject* Target = ByClass ? static_cast<UObject*>(AActor::StaticClass()) : Game.World->SpawnActor<AActor>();
		const bool Shared = Claims != EClaims::Single;
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Sink(NewObject<UQuestEditingObjectiveProbe>());
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Peer(NewObject<UQuestEditingObjectiveProbe>());
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Effect(NewObject<UQuestEditingObjectiveProbe>());
		Game.Instance->GetSubsystem<UQuestStateSubsystem>()->OnQuestTargetVisibility.AddDynamic(
			Effect.Get(), &UQuestEditingObjectiveProbe::RecordTarget);
		const auto Begin = [&](FCountingGraph& Graph)
		{
			auto* Owner = Cast<UQuestEditingObjectiveProbe>(Graph.Start(Game));
			if (Owner)
			{
				auto* Observer = Claims == EClaims::DistinctObservers && &Graph == &B ? Peer.Get() : Sink.Get();
				const bool Silent = (Claims == EClaims::SilentFirst && &Graph == &A) || (Claims == EClaims::SilentLast && &Graph == &B);
				if (!Silent) Owner->OnEnableTarget.AddDynamic(Observer, &UQuestEditingObjectiveProbe::RecordTarget);
				if (!Silent) Owner->OnInterruptedDeactivation = [=] { Owner->SetTarget(Target, false); };
				Owner->SetTarget(Target, true);
			}
			return Owner;
		};
		auto* First = Begin(A);
		auto* Other = Shared ? Begin(B) : nullptr;
		if (!First || !Target || (Shared && !Other)) return false;
		TestEqual(TEXT("One physical enable"), Effect->TargetTransitions, TArray<bool>{true});
		const bool OtherFirst = Shared && Reverse;
		API::DeactivateQuest(Game.World, OtherFirst ? B.Tag : A.Tag);
		auto* Retired = OtherFirst ? Other : First;
		TestEqual(TEXT("One interrupt"), Retired->Interruptions, 1);
		Retired->SetTarget(Target, false);
		Retired->SetTarget(Target, true);
		if (Shared)
		{
			TestEqual(TEXT("A surviving owner keeps its highlight"), Effect->TargetTransitions, TArray<bool>{true});
			API::DeactivateQuest(Game.World, OtherFirst ? A.Tag : B.Tag);
		}
		TestTrue(TEXT("Actual target, including classes"), Sink->LastTarget == Target);
		TestEqual(TEXT("Exactly one disable on final teardown"), Effect->TargetTransitions, TArray<bool>{true, false});
		TestEqual(TEXT("Every local registration receives its pair"), Sink->TargetTransitions,
			Claims == EClaims::SharedObserver ? TArray<bool>{true,true,false,false} : TArray<bool>{true,false});
		TestEqual(TEXT("Distinct listeners receive independent pairs"), Peer->TargetTransitions,
			Claims == EClaims::DistinctObservers ? TArray<bool>{true,false} : TArray<bool>{});
	}
	// An author can replace the run from a completion hook. Both runs drive the same HUD.
	for (bool InterruptPart : {false, true})
	{
		FCountingGraph Graph;
		const FQuestWorld Game;
		using FProbe = UQuestEditingObjectiveProbe;
		if (!Graph.Build(FProbe::StaticClass())) return false;
		TStrongObjectPtr<FProbe> Old(Cast<FProbe>(Graph.Start(Game)));
		TStrongObjectPtr<FProbe> HUD(NewObject<FProbe>());
		if (!Old) return false;
		TStrongObjectPtr<FProbe> Child(NewObject<FProbe>(Old.Get()));
		Child->DispatchOnObjectiveActivated({}, {}, Graph.Tag);
		int32 ChildStops = 0;
		Child->OnEnableTarget.AddDynamic(HUD.Get(), &FProbe::RecordTarget);
		const auto StopPart = [&]
		{
			++ChildStops;
			Child->SetTarget(Game.World, false);
			Child->DispatchTryCompleteObjective({});
			API::DeactivateQuest(Game.World, Graph.Tag);
		};
		Child->OnCompletedDeactivation = StopPart;
		Child->OnInterruptedDeactivation = StopPart;
		Old->OnEnableTarget.AddDynamic(HUD.Get(), &FProbe::RecordTarget);
		Old->SetTarget(Game.World, true);
		Old->OnCompletedDeactivation = [&]
		{
			API::ResetQuestState(Game.World);
			auto* Current = Cast<FProbe>(Graph.Start(Game));
			if (!TestTrue(TEXT("Replaced during completion"), Current && Current != Old.Get() && Old->IsReleased())) return;
			Current->OnEnableTarget.AddDynamic(HUD.Get(), &FProbe::RecordTarget);
			Current->SetTarget(Game.World, true);
			Child->DispatchOnObjectiveDeactivated(InterruptPart ?
				EQuestObjectiveDeactivationReason::Interrupted : Old->GetDeactivationReason());
			TestTrue(TEXT("Retired child cannot end the replacement"), Graph.Get(Game) == Current);
			TestEqual(TEXT("Retired child cannot consume a trigger"), Child->Triggers, 0);
			Old->SetTarget(Game.World, false);
		};
		Old->SetCurrentElements(2);
		Old->CompleteByAddingProgress(FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")));
		TestEqual(TEXT("Forwarded reason is preserved exactly once"), Child->CompletionHooks, InterruptPart ? 0 : 1);
		TestEqual(TEXT("Only an explicit interruption cancels the part"), Child->Interruptions, InterruptPart ? 1 : 0);
		TestEqual(TEXT("Parent can finish forwarding cleanup after replacement"), ChildStops, 1);
		TestEqual(TEXT("Old callback cannot hide the replacement"), HUD->TargetTransitions, TArray<bool>{true, false, true});
	}
	// Completing a step keeps its objective alive until the end of the frame.
	FCountingGraph Replay;
	SetReplay(*Replay.Source.Graph, true);
	if (!Replay.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
	const FQuestWorld Game;
	auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
	TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Replay.Tag, Observer.Get(),
		&UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	auto* First = Cast<UQuestEditingObjectiveProbe>(Replay.Start(Game));
	if (!First) return false;
	TStrongObjectPtr<UQuestEditingObjectiveProbe> Listener(NewObject<UQuestEditingObjectiveProbe>());
	First->OnEnableTarget.AddDynamic(Listener.Get(), &UQuestEditingObjectiveProbe::RecordTarget);
	First->SetTarget(Game.World, true);
	bool Cancelled = false;
	Listener->OnTargetReleased = [&] { Cancelled = Manager->SubmitReply(Observer->LastStarted.Cancellation); };
	First->SetCurrentElements(2);
	if (!First->CompleteByAddingProgress(FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")))) return false;
	const auto Before = UQuestEditingObjectiveProbe::Activations;
	API::ActivateQuest(Game.World, Replay.Tag, {}, false);
	Listener->OnTargetReleased = nullptr;
	TestEqual(TEXT("A second start was issued in the same frame"), Observer->Starts, 2);
	TestTrue(TEXT("Accepted the new activation's own cancellation"), Cancelled);
	TestEqual(TEXT("Release callback ran for the actual target"), Listener->TargetTransitions, TArray<bool>{true, false});
	TestEqual(TEXT("Cancelled activation does not invoke author code"), UQuestEditingObjectiveProbe::Activations, Before);
	TestFalse(TEXT("No live fact after cancellation"), API::IsQuestLive(Game.World, Replay.Tag));
	TestNull(TEXT("No objective after accepted cancellation"), Replay.Get(Game));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestOwnerAccessTest, "SimpleQuest.Ownership.Access", QuestCompilePublicationTests::Flags)
bool FQuestOwnerAccessTest::RunTest(const FString&)
{
	using namespace QuestBoundaryProbes;
	// Original SimpleQuest permits these C++ expressions. Verify the actual ownership
	// boundary below instead of relying on the access specifier for enforcement.
	TestTrue(TEXT("The extension API supports activation"), CanActivate<UQuestNodeBase> && CanActivate<UQuestStep>);
	TestTrue(TEXT("Public completion notifications remain available"), CanInjectOutcome<UQuestObjective>);
	TestTrue(TEXT("A caller can release its objective"), CanInterrupt<UQuestObjective>);
	TestTrue(TEXT("Runtime input remains writable by trusted extensions"), CanRewriteActivation<UQuestStep>);
	TestFalse(TEXT("Registry writes are private"), CanReplace<UQuestStateSubsystem>);
	TestFalse(TEXT("Holds are private"), CanReplaceHolds<UQuestManagerSubsystem>);

	using namespace QuestCompilePublicationTests;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const FQuestWorld Game;
	auto* Objective = Graph.Start(Game);
	if (!TestNotNull(TEXT("Control objective"), Objective)) return false;
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	Objective->OnQuestObjectiveComplete.Broadcast(Solved, NAME_None);
	if (!TestTrue(TEXT("Public notification cannot forge the manager's outcome"),
		Graph.Get(Game) == Objective && State->GetResolutionCount(Graph.Tag) == 0)) return false;
	Objective->OnQuestObjectiveComplete.Clear();
	CastChecked<UQuestStep>(Objective->GetOuter())->OnNodeCompleted.Unbind();
	if (!CompleteInstance(Objective, Solved)) return false;
	TestEqual(TEXT("Extension bindings cannot displace the real completion"), State->GetResolutionCount(Graph.Tag), 1);

	FCountingGraph Legacy;
	if (!Legacy.Build()) return false;
	auto* Started = Legacy.Start(Game);
	if (!TestNotNull(TEXT("Second native step"), Started)) return false;
	auto* Emitter = CastChecked<UQuestStep>(Started->GetOuter());
	Emitter->OnNodeCompleted.ExecuteIfBound(Emitter, Solved, Solved.GetTagName());
	TestEqual(TEXT("The original native node output still reaches the manager"), State->GetResolutionCount(Legacy.Tag), 1);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestReplyModelTest, "SimpleQuest.Ownership.ReplyTrace", QuestCompilePublicationTests::Flags)
bool FQuestReplyModelTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A, B;
	SetReplay(*A.Source.Graph,true);
	SetReplay(*B.Source.Graph,true);
	if (!A.Build() || !B.Build()) return false;
	const FQuestWorld Game;
	const TStrongObjectPtr<UWorld> PinnedWorld(Game.World);
	const TStrongObjectPtr<UQuestlineGraph> RootA(A.Source.Graph), RootB(B.Source.Graph);
	auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
	auto* Function = Manager->FindFunction(TEXT("SubmitReply"));
	if (!Function || !Function->HasAnyFunctionFlags(FUNC_BlueprintCallable)) return false;
	const auto* Argument = FindFProperty<FStructProperty>(Function, TEXT("Ticket"));
	const auto* Result = CastField<FBoolProperty>(Function->GetReturnProperty());
	if (!Argument || !Result) return false;
	const auto ReturnBP = [&](const FQuestCommandTicket& Reply)
	{
		FStructOnScope Params(Function);
		*Argument->ContainerPtrToValuePtr<FQuestCommandTicket>(Params.GetStructMemory()) = Reply;
		Manager->ProcessEvent(Function, Params.GetStructMemory());
		return Result->GetPropertyValue_InContainer(Params.GetStructMemory());
	};

	// Tiny independent model. Each actor gets an outstanding answer. An end revokes one, a reset revokes both.
	for (int32 Mask = 0; Mask != 8; ++Mask)
	{
		API::ResetQuestState(Game.World);
		if (!A.Start(Game) || !B.Start(Game)) return false;
		const FQuestCommandTicket Replies[] = {Manager->PrepareCancellation(A.Tag), Manager->PrepareCancellation(B.Tag)};
		const bool Reset = (Mask & 4) != 0;
		if (Reset) API::ResetQuestState(Game.World);
		else
		{
			if (Mask & 1) API::EndQuestlineRun(Game.World, A.Source.Graph);
			if (Mask & 2) API::EndQuestlineRun(Game.World, B.Source.Graph);
		}
		const bool Replaced[] = {Reset || (Mask & 1), Reset || (Mask & 2)};
		if (Replaced[0] && !A.Start(Game)) return false;
		if (Replaced[1] && !B.Start(Game)) return false;
		if (Mask == 7) CollectGarbage(RF_NoFlags);
		const int32 First = Reset ? 1 : 0;
		for (const int32 Index : {First, 1-First})
		{
			TestEqual(TEXT("BP answer matches its original activation"), ReturnBP(Replies[Index]), !Replaced[Index]);
			TestFalse(TEXT("No replay through C++"), Manager->SubmitReply(Replies[Index]));
		}
		TestEqual(TEXT("A matches the reference model"), A.Get(Game) != nullptr, Replaced[0]);
		TestEqual(TEXT("B matches the reference model"), B.Get(Game) != nullptr, Replaced[1]);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCommandOriginTest, "SimpleQuest.Ownership.GameAdapter", QuestCompilePublicationTests::Flags)
bool FQuestCommandOriginTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A, B;
	if (!A.Build() || !B.Build()) return false;
	const FQuestWorld Game;
	auto* Caller = Game.World->SpawnActor<AActor>();
	const TStrongObjectPtr<UQuestEditingStartObserver> Listener(NewObject<UQuestEditingStartObserver>());
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(A.Tag, Listener.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	if (!A.Start(Game) || !Caller || !Listener->Starts) return false;
	const auto OldReply = Listener->LastStarted;
	auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
	const auto RetiredStart = Manager->PrepareRestart(B.Source.Graph);
	if (!TestTrue(TEXT("A restart was actually issued"), RetiredStart.IsValid())) return false;
	bool Replied = false;
	Game.World->GetTimerManager().SetTimerForNextTick([&]
	{
		API::DeactivateQuest(Game.World, A.Tag, OldReply);
		TestFalse(TEXT("Deferred start belongs to the previous session"), Manager->SubmitReply(RetiredStart));
		Replied = true;
	});
	API::ResetQuestState(Game.World);
	auto* NewObjective = A.Start(Game);
	if (!NewObjective) return false;
	NewObjective->SetCurrentElements(2);
	Game.World->GetTimerManager().Tick(0.01f);
	TestTrue(TEXT("The delayed callback ran"), Replied);
	TestTrue(TEXT("A delayed reply cannot cancel the replacement at 2/3"),
		A.Get(Game) == NewObjective && NewObjective->GetCurrentElements() == 2);
	TestNull(TEXT("Retired work cannot start the neighboring graph"), B.Get(Game));
	const auto Live = Listener->LastStarted;
	API::DeactivateQuest(Caller, B.Tag, Live);
	TestTrue(TEXT("Wrong addressee does not consume a reply"), A.Get(Game) == NewObjective);
	API::DeactivateQuest(Caller, A.Tag, Live);
	TestNull(TEXT("A listener can return the current request"), A.Get(Game));
	TestFalse(TEXT("The same reply is spent"), Game.Instance->GetSubsystem<UQuestManagerSubsystem>()->SubmitReply(Live.Cancellation));

	// T01. A new request has the same semantics from a game actor, a new BP or its child.
	API::StartQuestline(Caller, B.Source.Graph);
	TestNotNull(TEXT("An ordinary actor can start a new graph"), B.Get(Game));
	API::SetQuestBlocked(Game.World, B.Tag, {}, false);
	TestTrue(TEXT("Initially blocked for the public channel"), API::IsQuestBlocked(Game.World, B.Tag));
	Game.Instance->GetSubsystem<USignalSubsystem>()->PublishMessage(
		FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.ClearBlockRequest")), FQuestClearBlockRequestEvent(B.Tag));
	TestFalse(TEXT("A fresh SimpleCore request still works"), API::IsQuestBlocked(Game.World, B.Tag));
	UClass* Parent = AActor::StaticClass();
	for (int32 Index = 0; Index != 2; ++Index)
	{
		const auto Name = FName(*(TEXT("BP_Input_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
		auto* BP = FKismetEditorUtilities::CreateBlueprint(Parent, CreatePackage(*(TEXT("/Temp/") + Name.ToString())), Name, BPTYPE_Normal);
		if (!BP || !BP->GeneratedClass) return false;
		Parent = BP->GeneratedClass.Get();
		auto* Button = Game.World->SpawnActor<AActor>(Parent);
		if (!Button) return false;
		API::SetQuestBlocked(Game.World, B.Tag, {}, false);
		TestTrue(TEXT("World sets block"), API::IsQuestBlocked(Button, B.Tag));
		API::ClearQuestBlocked(Button, B.Tag);
		TestFalse(TEXT("New Blueprint clears the same block without configuration"), API::IsQuestBlocked(Game.World, B.Tag));
		API::ClearQuestBlocked(Game.World, B.Tag);
	}
	API::DeactivateQuest(Game.World, B.Tag);
	TestNull(TEXT("Fresh game input still works"), B.Get(Game));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestTargetPartitionTest, "SimpleQuest.Ownership.TargetPartition", QuestCompilePublicationTests::Flags)
bool FQuestTargetPartitionTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	auto* First = StartFirst(*Graph.Source.Graph);
	if (!First) return false;
	First->ObjectiveClass = UInteractAllTargetsObjective::StaticClass();
	AssignMissingPlacementIds(*Graph.Source.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Graph.Source.Graph)) return false;
	const auto Tag = StepTag(*Graph.Source.Graph, TEXT("First"));
	const FQuestWorld Game;
	// Both BeginPlay registrations need to run in the same timer pass.
	auto* A = SpawnTrigger(*Game.World, FGameplayTagContainer(Tag), false);
	auto* B = SpawnTrigger(*Game.World, FGameplayTagContainer(Tag));
	if (!TestEqual(TEXT("Both map actors registered"), API::GetActiveTriggersForTag(Game.World, Tag).Num(), 2)) return false;
	API::StartQuestline(Game.World, Graph.Source.Graph);
	auto* Objective = Cast<UInteractAllTargetsObjective>(API::GetActiveObjectiveForTag(Game.World, Tag));
	if (!TestNotNull(TEXT("Two participants installed"), Objective)) return false;
	FSimpleQuestObjectiveSaveState State;
	TestFalse(TEXT("A missing schema cannot prove progress"), Objective->AcceptsProgress(State));
	State.bHasState = true;
	State.TargetSchema = 1;
	State.PendingTargets.Add(FSoftObjectPath(A->GetOwner()));
	TestFalse(TEXT("A missing participant is a refusal"), Objective->AcceptsProgress(State));
	State.SatisfiedTargets.Add(FSoftObjectPath(B->GetOwner()));
	TestTrue(TEXT("Each actor in exactly one partition"), Objective->AcceptsProgress(State));
	State.SatisfiedTargets.Append(State.PendingTargets);
	TestFalse(TEXT("Conflicting partitions are refused"), Objective->AcceptsProgress(State));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObservationReplay, "SimpleQuest.Observer.RemoveDuringRegistration", QuestCompilePublicationTests::Flags)
bool FQuestObservationReplay::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph A, B;
	if (!A.Build() || !B.Build()) return false;
	FGameplayTagContainer Tags(A.Tag);
	Tags.AddTag(B.Tag);
	for (const bool Cancel : {false, true})
	{
		const FQuestWorld Game;
		if (!A.Start(Game) || !B.Start(Game)) return false;
		FQuestWatch Watch(Game, Tags, Cancel);
		TestEqual(TEXT("Initial subscriptions still requested"), Watch.Events->Starts, Cancel ? 1 : 2);
		USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		if (!A.Start(Game) || !B.Start(Game)) return false;
		TestEqual(TEXT("Removal survives registration"), Watch.Events->Starts, Cancel ? 1 : 4);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestSignalOwnership, "SimpleQuest.Ownership.SignalDelivery", QuestCompilePublicationTests::Flags)
bool FQuestSignalOwnership::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	for (bool Replace : {false,true})
	{
		const FQuestWorld Game;
		auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
		TStrongObjectPtr<UQuestEditingStartObserver> First(NewObject<UQuestEditingStartObserver>()), Second(NewObject<UQuestEditingStartObserver>());
		if (Replace) First->FirstStart = [&] { API::ResetQuestState(Game.World); };
		for (auto* Receiver : {First.Get(), Second.Get()})
			Signals->SubscribeMessage(Graph.Tag, Receiver, &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
		Graph.Start(Game);
		TestEqual(TEXT("First delivery"), First->Starts, 1);
		TestEqual(TEXT("The next recipient must still belong to this session"), Second->Starts, Replace ? 0 : 1);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestReplayOwnership, "SimpleQuest.Ownership.LateObserver", QuestCompilePublicationTests::Flags)
bool FQuestReplayOwnership::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	for (bool Async : {false, true})
	for (bool Cancel : {false,true})
	{
		const FQuestWorld Game;
		if (!Graph.Start(Game)) return false;
		AActor* Owner = Game.World->SpawnActor<AActor>();
		auto* Observer = NewObject<UQuestObserverComponent>(Owner);
		FObservedQuestEventSettings Settings;
		Settings.bObserveActivated = true;
		Observer->AddObservedTag(Graph.Tag, Settings);
		TStrongObjectPtr<UQuestEditingStartObserver> Events(NewObject<UQuestEditingStartObserver>());
		bool SawActivation = false;
		Events->FirstStart = [&]
		{
			SawActivation = true;
			if (Cancel) USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Graph.Tag);
		};
		if (Async)
		{
			TStrongObjectPtr<UQuestLifecycleObserver> Watch(NewObject<UQuestLifecycleObserver>());
			Watch->InitFromFactory(Game.World, Graph.Tag, static_cast<int32>(EQuestEventTypes::Activated)
				| static_cast<int32>(EQuestEventTypes::Started), FSignalRoutingDefaults::ExactOnly);
			Watch->OnActivated.AddDynamic(Events.Get(), &UQuestEditingStartObserver::OnObservedActivation);
			Watch->OnStarted.AddDynamic(Events.Get(), &UQuestEditingStartObserver::OnObservedStart);
			Watch->Activate();
			Game.World->GetTimerManager().Tick(0.01f);
			Watch->Cancel();
		}
		else
		{
			Observer->OnQuestActivated.AddDynamic(Events.Get(), &UQuestEditingStartObserver::OnObservedActivation);
			Observer->OnQuestStarted.AddDynamic(Events.Get(), &UQuestEditingStartObserver::OnObservedStart);
			Owner->AddInstanceComponent(Observer);
			Observer->RegisterComponent();
			if (!Observer->HasBeenInitialized()) static_cast<UActorComponent*>(Observer)->InitializeComponent();
			if (!Owner->HasActorBegunPlay()) Owner->DispatchBeginPlay();
			Game.World->GetTimerManager().Tick(0.01f);
		}
		TestTrue(TEXT("Catch-up ran"), SawActivation);
		TestEqual(TEXT("No stale Started after cancellation"), Events->Starts, Cancel ? 0 : 1);
		TestTrue(TEXT("Live state agrees"), (Graph.Get(Game) != nullptr) != Cancel);
	}
	return !HasAnyErrors();
}

#endif
