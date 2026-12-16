// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Resolver/Verification/QuestCompiledModelDump.h"
#include "Resolver/QuestGraphStaging.h"
#include "Objectives/Examples/InteractAllTargetsObjective.h"
#include "Misc/EngineVersionComparison.h"
#include "UObject/UObjectHash.h"
#include "Debug/QuestPIEDebugChannel.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Utilities/QuestPublicationFiles.h"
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestLinkedEntryDeactivation, "SimpleQuest.Compile.LinkedEntryDeactivation",
	QuestCompilePublicationTests::Flags)
bool FQuestLinkedEntryDeactivation::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Child(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Parent(*(TEXT("/Temp/") + UniqueName()));
	Child.Graph->SetQuestlineID(UniqueName());
	Parent.Graph->SetQuestlineID(UniqueName());
	UEdGraph& ChildRoot = *Child.Graph->QuestlineEdGraph;
	auto* ChildEntry = CastChecked<UQuestlineNode_Entry>(EntryOf(ChildRoot));
	ChildEntry->bShowDeactivationPins = true;
	FPropertyChangedEvent Changed(FindFProperty<FBoolProperty>(UQuestlineNode_Entry::StaticClass(),
		GET_MEMBER_NAME_CHECKED(UQuestlineNode_Entry, bShowDeactivationPins)));
	ChildEntry->PostEditChangeProperty(Changed);
	auto* Forward = AddNode<UQuestlineNode_AddFact>(ChildRoot);
	TArray<UQuestlineNode_Step*> Steps;
	ChildRoot.GetNodesOfClass(Steps);
	if (!TestNotNull(TEXT("Entry exposes its Deactivated output"), ChildEntry->FindPin(TEXT("Deactivated"), EGPD_Output))
		|| !TestTrue(TEXT("The child runs one objective on entry and another on deactivation through a utility node"),
		Steps.Num() == 2 && Wire(ChildEntry, TEXT("Entered"), Steps[0], TEXT("Activate"))
		&& Wire(ChildEntry, TEXT("Deactivated"), Forward, TEXT("Enter"))
		&& Wire(Forward, TEXT("Forward"), Steps[1], TEXT("Activate")))) return false;

	UEdGraph& ParentRoot = *Parent.Graph->QuestlineEdGraph;
	for (const TCHAR* Label : {TEXT("Left"), TEXT("Right")})
	{
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(ParentRoot);
		Placement->NodeLabel = FText::FromString(Label);
		Placement->LinkedGraph = Child.Graph;
		Placement->RebuildOutcomePinsFromLinkedGraph();
		if (!TestTrue(TEXT("Both copies are reachable"), Wire(EntryOf(ParentRoot), TEXT("Entered"), Placement, TEXT("Activate"))))
			return false;
	}

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile the parent with both placements"), Compiler.Compile(Parent.Graph))) return false;
	for (const bool bLeft : {true, false})
	{
		const TCHAR* Placement = bLeft ? TEXT("Left") : TEXT("Right");
		const TCHAR* Second = bLeft ? TEXT("Left.Second") : TEXT("Right.Second");
		const TCHAR* OtherSecond = bLeft ? TEXT("Right.Second") : TEXT("Left.Second");
		const FQuestWorld Game;
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Parent.Graph);
		if (!TestTrue(TEXT("Both placements start before deactivation"),
			Game.IsActive(*Parent.Graph, TEXT("Left.First")) && Game.IsActive(*Parent.Graph, TEXT("Right.First")))) return false;
		USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, StepTag(*Parent.Graph, Placement));
		// The public lookup also returns aliases. Verify the contextual tag of the objective that actually started.
		const FGameplayTag OwnTag = StepTag(*Parent.Graph, Second);
		const FGameplayTag OtherTag = StepTag(*Parent.Graph, OtherSecond);
		const auto* Own = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, OwnTag);
		const auto* Other = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, OtherTag);
		TestTrue(FString::Printf(TEXT("%s starts its own deactivation objective"), Placement), Own && Own->GetOwningStepTag() == OwnTag);
		TestFalse(FString::Printf(TEXT("%s cannot start the other placement's objective"), Placement),
			Other && Other->GetOwningStepTag() == OtherTag);
	}
	return true;
}

class FQuestGroupFirstSignalReachesColdListener : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestGroupFirstSignalReachesColdListener::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	const FString Root = TEXT("/Game/SimpleQuestAutomation/") + UniqueName();
	QuestTestFixtures::FCompileFixture Source(*(Root / TEXT("QL_Sender")));
	QuestTestFixtures::FCompileFixture Receiver(*(Root / TEXT("QL_Listener")));
	Source.Graph->SetQuestlineID(UniqueName());
	Receiver.Graph->SetQuestlineID(UniqueName());
	const FSoftObjectPath ReceiverPath(Receiver.Graph);
	const FString ReceiverPackage = Receiver.Package->GetName();
	const FString Filename = FPackageName::LongPackageNameToFilename(ReceiverPackage, FPackageName::GetAssetPackageExtension());
	const FString GroupName = FQuestTagComposer::ActivationGroupNamespace + UniqueName();
	const FString SenderGroupName = GroupName + TEXT(".Child");
	const FString IndependentGroupName = FQuestTagComposer::ActivationGroupNamespace + UniqueName();
	FGameplayTag Group, SenderGroup, IndependentGroup;
	const FScopedFixtureGameplayTags GroupTags(TEXT("SimpleQuest"), TEXT("SimpleQuest"),
		{{Group, *GroupName}, {SenderGroup, *SenderGroupName}, {IndependentGroup, *IndependentGroupName}});
	const bool bReset = Scenario != TEXT("Delivery");
	const bool bPublishAgain = Scenario == TEXT("IndependentPublicationAfterReset");
	auto* Work = StartFirst(*Source.Graph);
	if (!Work) return false;
	Work->EnsureDeactivationPinsForAutowire();
	auto* Sender = AddNode<UQuestlineNode_ActivationGroupEntry>(*Source.Graph->QuestlineEdGraph);
	Sender->SetGroupTag(SenderGroup);
	const auto ConnectListener = [&](UQuestlineGraph& Graph, int32 Index, FGameplayTag ListenOn)
	{
		TArray<UQuestlineNode_Step*> Steps;
		Graph.QuestlineEdGraph->GetNodesOfClass(Steps);
		auto* Listener = AddNode<UQuestlineNode_ActivationGroupExit>(*Graph.QuestlineEdGraph);
		Listener->SetGroupTag(ListenOn);
		return Steps.IsValidIndex(Index) && Wire(Listener, TEXT("Exit"), Steps[Index], TEXT("Activate"));
	};
	if (!Wire(Work, TEXT("Deactivated"), Sender, TEXT("Enter")) || !ConnectListener(*Source.Graph, 1, Group)
		|| !ConnectListener(*Receiver.Graph, 0, SenderGroup) || !ConnectListener(*Receiver.Graph, 1, IndependentGroup)) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Source.Graph) || !Compiler.Compile(Receiver.Graph)) return false;
	const FGameplayTag ReceiverTag = StepTag(*Receiver.Graph, TEXT("First"));
	const FGameplayTag IndependentTag = StepTag(*Receiver.Graph, TEXT("Second"));
	ON_SCOPE_EXIT
	{
		if (UPackage* Loaded = FindPackage(nullptr, *ReceiverPackage))
		{
			ResetLoaders(Loaded);
			FAssetRegistryModule::PackageDeleted(Loaded);
		}
		ISimpleQuestEditorModule::Get().RegisterCompiledTags(ReceiverPackage, {});
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	FAssetRegistryModule::AssetCreated(Receiver.Graph);
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	if (!UPackage::SavePackage(Receiver.Package, Receiver.Graph, *Filename, Args)) return false;
	FAssetRegistryModule::GetRegistry().ScanFilesSynchronous({FPaths::ConvertRelativePathToFull(Filename)}, true);
	{
		Receiver.Package->SetDirtyFlag(false);
		const TStrongObjectPtr<UQuestlineGraph> KeepSource(Source.Graph);
		const TArray<UPackage*> Packages{Receiver.Package};
		UPackageTools::FUnloadPackageParams Unload(Packages);
		Unload.bResetTransBuffer = false;
		Receiver.Graph = nullptr;
		Receiver.Package = nullptr;
		if (!TestTrue(TEXT("The matching listener begins unloaded in the first game session"),
			UPackageTools::UnloadPackages(Unload) && ReceiverPath.ResolveObject() == nullptr)) return false;
	}
	// Keep the manager UObject reachable after shutdown, as it can be until the next GC.
	const auto Retired = MakeShared<TArray<TStrongObjectPtr<UQuestManagerSubsystem>>>();
	const auto CheckDelivery = [&]
	{
		const FQuestWorld Game;
		if (!Game.World) return false;
		Retired->Emplace(Game.Instance->GetSubsystem<UQuestManagerSubsystem>());
		TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
		if (bReset)
		{
			auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
			Observer->FirstStart = [&Game, Signals, IndependentGroup, bPublishAgain]
			{
				USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
				if (bPublishAgain) Signals->PublishMessage(IndependentGroup,
					FQuestActivationGroupTriggeredEvent(IndependentGroup, FQuestObjectiveRuntimeContext{}, NAME_None));
			};
			Signals->SubscribeMessage(ReceiverTag, Observer.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
		}
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
		USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, StepTag(*Source.Graph, TEXT("First")));
		const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		if (bReset)
		{
			const bool ResetIsolated = Observer->Starts == 1 && !Game.IsActive(*Source.Graph, TEXT("Second"))
				&& !USimpleQuestBlueprintLibrary::IsQuestLive(Game.World, ReceiverTag)
				&& State->GetEntryCount(ReceiverTag) == 0 && State->GetEntryCount(StepTag(*Source.Graph, TEXT("Second"))) == 0
				&& USimpleQuestBlueprintLibrary::IsQuestLive(Game.World, IndependentTag) == bPublishAgain
				&& State->GetEntryCount(IndependentTag) == (bPublishAgain ? 1 : 0);
			if (!ResetIsolated || !bPublishAgain) return ResetIsolated;

			USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
			Game.Instance->GetSubsystem<USignalSubsystem>()->PublishMessage(IndependentGroup,
				FQuestActivationGroupTriggeredEvent(IndependentGroup, FQuestObjectiveRuntimeContext{}, TEXT("ExternalSource")));
			TestEqual(TEXT("The legacy source label is diagnostic, not a lifetime"), State->GetEntryCount(IndependentTag), 1);

			// An explicit new game keeps the warm listener. Loading another slot must
			// agree with a fresh instance loading that same slot, with no source roots.
			const auto LoadEmptySlot = [&](const FQuestWorld& Target)
			{
				USimpleQuestBlueprintLibrary::RestoreQuestState(Target.World, FSimpleQuestSaveSnapshot{});
				Target.Instance->GetSubsystem<USignalSubsystem>()->PublishMessage(IndependentGroup,
					FQuestActivationGroupTriggeredEvent(IndependentGroup, FQuestObjectiveRuntimeContext{}, NAME_None));
				return Target.Instance->GetSubsystem<UQuestStateSubsystem>()->GetEntryCount(IndependentTag);
			};
			const FQuestWorld Fresh;
			const auto ColdCount = LoadEmptySlot(Fresh);
			return TestEqual(TEXT("Another slot has the same passive subscribers after prior play as on a cold load"),
				LoadEmptySlot(Game), ColdCount);
		}
		return Game.IsActive(*Source.Graph, TEXT("Second"))
			&& USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, ReceiverTag) != nullptr
			&& State->GetEntryCount(ReceiverTag) == 1 && State->GetEntryCount(StepTag(*Source.Graph, TEXT("Second"))) == 1;
	};
	const bool bCold = TestTrue(TEXT("First delivery honors the source session with a cold listener"), CheckDelivery());
	const bool bResident = TestTrue(TEXT("Delivery honors the same session boundaries with a resident listener"), CheckDelivery());
	// The listener is now resident, but the streamable manager still owes the warm-up its callback.
	const auto Instances = [Retired]
	{
		TSet<TWeakObjectPtr<UQuestNodeBase>> Nodes;
		for (const auto& Manager : *Retired)
			ForEachObjectWithOuter(Manager.Get(), [&Nodes](UObject* Object)
			{
				if (auto* Node = Cast<UQuestNodeBase>(Object)) Nodes.Add(Node);
#if UE_VERSION_OLDER_THAN(5, 8, 0)
			}, false);
#else
			}, EGetObjectsFlags::None);
#endif
		return Nodes;
	};
	const auto Previous = Instances();
	const uint64 Dispatched = GFrameCounter;
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, Instances, Previous, Dispatched]
	{
		if (GFrameCounter < Dispatched + 2) return false;
		TestTrue(TEXT("A delayed warm-up cannot repopulate a retired manager"), Instances().Difference(Previous).IsEmpty());
		return true;
	}));
	return bCold && bResident;
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGroupFirstSignalReachesColdListener_Delivery, FQuestGroupFirstSignalReachesColdListener, "SimpleQuest.Runtime.ActivationGroup.FirstSignalReachesColdListener.Delivery", QuestCompilePublicationTests::Flags)
bool FQuestGroupFirstSignalReachesColdListener_Delivery::RunTest(const FString&)
{
	return RunVariant(TEXT("Delivery"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGroupFirstSignalReachesColdListener_IndependentPublicationAfterReset, FQuestGroupFirstSignalReachesColdListener, "SimpleQuest.Runtime.ActivationGroup.FirstSignalReachesColdListener.IndependentPublicationAfterReset", QuestCompilePublicationTests::Flags)
bool FQuestGroupFirstSignalReachesColdListener_IndependentPublicationAfterReset::RunTest(const FString&)
{
	return RunVariant(TEXT("IndependentPublicationAfterReset"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGroupFirstSignalReachesColdListener_ResetFromExactListener, FQuestGroupFirstSignalReachesColdListener, "SimpleQuest.Runtime.ActivationGroup.FirstSignalReachesColdListener.ResetFromExactListener", QuestCompilePublicationTests::Flags)
bool FQuestGroupFirstSignalReachesColdListener_ResetFromExactListener::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetFromExactListener"));
}

class FQuestGateForwardMultiplicity : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestGateForwardMultiplicity::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto& Root = *Fixture.Graph->QuestlineEdGraph;
	auto* First = StartFirst(*Fixture.Graph);
	if (!First) return false;
	TArray<UQuestlineNode_Step*> Steps;
	Root.GetNodesOfClass(Steps);
	auto* Second = Steps[1];
	if (First == Second || !Wire(EntryOf(Root), TEXT("Entered"), Second, TEXT("Activate"))) return false;
	const bool bDistinctDeactivations = Scenario == TEXT("SeparateDeactivations");
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Fact = AddNode<UQuestlineNode_PrerequisiteFactTag>(Root);
	Fact->FactTag = Solved;
	auto* Gate = AddNode<UQuestlineNode_PrereqGate>(Root);
	auto* PrereqGate = bDistinctDeactivations ? Gate : AddNode<UQuestlineNode_PrereqGate>(Root);
	if (bDistinctDeactivations)
	{
		auto* Prerequisite = AddNode<UQuestlineNode_Step>(Root);
		Prerequisite->NodeLabel = FText::FromString(TEXT("Prerequisite"));
		Prerequisite->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
		Prerequisite->RefreshOutcomePins();
		if (!Wire(EntryOf(Root), TEXT("Entered"), Prerequisite, TEXT("Activate"))
			|| !Wire(Prerequisite, Solved.GetTagName(), Gate, TEXT("Prerequisites"))) return false;
		for (auto* Source : Steps)
		{
			Source->EnsureDeactivationPinsForAutowire();
			if (!Wire(Source, TEXT("Deactivated"), Gate, TEXT("Enter"))) return false;
		}
	}
	else
	{
		// Each completion visits the open Gate first. The second path is queued until a distinct condition changes.
		First->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
		First->RefreshOutcomePins();
		if (!TestTrue(TEXT("An unresolved relay can be connected before its source is known"),
			Wire(Fact, TEXT("Exit"), PrereqGate, TEXT("Prerequisites"))
			&& Wire(First, Solved.GetTagName(), Gate, TEXT("Enter"))
			&& Wire(PrereqGate, TEXT("Forward"), Gate, TEXT("Enter"))
			&& Wire(First, TEXT("Any Outcome"), PrereqGate, TEXT("Enter")))) return false;
	}
	auto* Grant = AddNode<UQuestlineNode_Reward>(Root);
	auto* XP = NewObject<UXPReward>(Grant);
	const FGuid Reward = XP->RewardGuid = FGuid::NewGuid();
	FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(XP, 5);
	Grant->Rewards.Add(XP);
	if (!Wire(Gate, TEXT("Forward"), Grant, TEXT("Enter"))) return false;
	AssignMissingPlacementIds(*Fixture.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;

	TArray<uint8> SaveBytes;
	{
		const FQuestWorld Game;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *Observer, Reward);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		if (bDistinctDeactivations)
		{
			TestTrue(TEXT("Both sources begin live"), Game.IsActive(*Fixture.Graph, TEXT("First")) && Game.IsActive(*Fixture.Graph, TEXT("Second")));
			USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, StepTag(*Fixture.Graph, TEXT("First")));
			USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, StepTag(*Fixture.Graph, TEXT("Second")));
		}
		else
		{
			if (!Complete(Game, *Fixture.Graph, TEXT("First"), Solved)) return false;
			USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, StepTag(*Fixture.Graph, TEXT("First")));
			if (!Complete(Game, *Fixture.Graph, TEXT("First"), Solved)) return false;
		}
		if (!TestEqual(TEXT("Only the open path has awarded XP so far"), Observer->Grants, bDistinctDeactivations ? 0 : 2)) return false;
		if (!Scenario.EndsWith(TEXT("AfterRestore")))
		{
			if (bDistinctDeactivations)
			{
				if (!Complete(Game, *Fixture.Graph, TEXT("Prerequisite"), Solved)) return false;
			}
			else Game.Instance->GetSubsystem<UWorldStateSubsystem>()->AddFact(Solved);
			return TestEqual(TEXT("Gate directly awards XP once per distinct arrival"), Observer->Grants, 2);
		}
		FSimpleQuestSaveSnapshot Snapshot;
		if (!TestEqual(TEXT("The pending gate can be saved"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Snapshot),
			EQuestSnapshotCaptureResult::Captured)) return false;
		FMemoryWriter Writer(SaveBytes);
		FObjectAndNameAsStringProxyArchive Archive(Writer, false);
		Archive.ArIsSaveGame = true;
		FSimpleQuestSaveSnapshot::StaticStruct()->SerializeTaggedProperties(Archive, reinterpret_cast<uint8*>(&Snapshot), nullptr, nullptr);
		if (Archive.IsError()) return false;
	}
	FSimpleQuestSaveSnapshot Snapshot;
	FMemoryReader Reader(SaveBytes);
	FObjectAndNameAsStringProxyArchive Archive(Reader, false);
	Archive.ArIsSaveGame = true;
	FSimpleQuestSaveSnapshot::StaticStruct()->SerializeTaggedProperties(Archive, reinterpret_cast<uint8*>(&Snapshot), nullptr, nullptr);
	if (!TestTrue(TEXT("The save restores Gate history and the deferred path's queue"), !Archive.IsError()
		&& !Snapshot.GateForwardHistory.IsEmpty() && !Snapshot.DeferredEntryQueues.IsEmpty())) return false;
	const FQuestWorld Restored;
	TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
	ObserveXP(Restored, *Observer, Reward);
	if (!RestoreChecked(*this, Restored.World, Snapshot)) return false;
	Restored.Instance->GetSubsystem<UWorldStateSubsystem>()->AddFact(Solved);
	return TestEqual(TEXT("A restored delayed copy cannot repeat a Gate side effect"), Observer->Grants, 0);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGateForwardMultiplicity_LateCopies, FQuestGateForwardMultiplicity, "SimpleQuest.Compile.GateForwardMultiplicity.LateCopies", QuestCompilePublicationTests::Flags)
bool FQuestGateForwardMultiplicity_LateCopies::RunTest(const FString&)
{
	return RunVariant(TEXT("LateCopies"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGateForwardMultiplicity_LateCopiesAfterRestore, FQuestGateForwardMultiplicity, "SimpleQuest.Compile.GateForwardMultiplicity.LateCopiesAfterRestore", QuestCompilePublicationTests::Flags)
bool FQuestGateForwardMultiplicity_LateCopiesAfterRestore::RunTest(const FString&)
{
	return RunVariant(TEXT("LateCopiesAfterRestore"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGateForwardMultiplicity_SeparateDeactivations, FQuestGateForwardMultiplicity, "SimpleQuest.Compile.GateForwardMultiplicity.SeparateDeactivations", QuestCompilePublicationTests::Flags)
bool FQuestGateForwardMultiplicity_SeparateDeactivations::RunTest(const FString&)
{
	return RunVariant(TEXT("SeparateDeactivations"));
}

class FQuestCrossAssetFactFollowsRename : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestCrossAssetFactFollowsRename::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/QL_Publisher")));
	QuestTestFixtures::FCompileFixture Receiver(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	Receiver.Graph->SetQuestlineID(UniqueName());
	auto* Work = StartFirst(*Source.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Work) return false;
	Work->QuestGuid = FGuid::NewGuid();
	Work->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	Work->RefreshOutcomePins();
	if (!Compiler.Compile(Source.Graph)) return false;
	const FGameplayTag Original = StepTag(*Source.Graph, TEXT("First"));
	ON_SCOPE_EXIT { FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects({Original.GetTagName()}); };
	TArray<UQuestlineNode_Step*> Steps;
	UEdGraph& Level = *Receiver.Graph->QuestlineEdGraph;
	Level.GetNodesOfClass(Steps);
	auto* Condition = AddNode<UQuestlineNode_PrerequisiteFactTag>(Level);
	Condition->FactTag = FQuestTagComposer::ResolveStateFactTag(Original, EQuestStateLeaf::Completed);
	if (!TestTrue(TEXT("The consumer references the original fact before the publisher is renamed"), Condition->FactTag.IsValid())) return false;
	auto* Gate = AddNode<UQuestlineNode_PrereqGate>(Level);
	if (!Wire(EntryOf(Level), TEXT("Entered"), Gate, TEXT("Enter")) || !Wire(Condition, TEXT("Exit"), Gate, TEXT("Prerequisites"))
		|| !Wire(Gate, TEXT("Forward"), Steps[0], TEXT("Activate")) || !Compiler.Compile(Receiver.Graph)) return false;
	const uint32 ConsumerHash = Receiver.Graph->GetCompiledSourceHash();
	Work->NodeLabel = INVTEXT("RenamedWork");
	if (!Compiler.Compile(Source.Graph)) return false;
	if (!TestTrue(TEXT("The rename publishes a redirect for the original owner"), Compiler.GetDetectedRenames().Contains(Original.GetTagName()))) return false;
	const FGameplayTag Current = StepTag(*Source.Graph, TEXT("RenamedWork"));
	const FGameplayTag CurrentFact = FQuestTagComposer::ResolveStateFactTag(Current, EQuestStateLeaf::Completed);
	TestTrue(TEXT("The current owner's completed state fact exists"), CurrentFact.IsValid());
	TestEqual(TEXT("The old fact is projected to the current owner"), FQuestTagComposer::ResolveStateFactRedirect(Condition->FactTag), CurrentFact);
	const FQuestWorld Game;
	if (!Game.World) return false;
	const FGameplayTag ReceiverTag = StepTag(*Receiver.Graph, TEXT("First"));
	TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	if (Scenario == TEXT("ResetFromPublisherFact"))
	{
		Observer->FirstStart = [&Game] { USimpleQuestBlueprintLibrary::ResetQuestState(Game.World); };
		Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(ReceiverTag, Observer.Get(),
			&UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	}
	const bool bReward = Scenario == TEXT("RequireFactReward");
	TStrongObjectPtr<UXPReward> Reward(NewObject<UXPReward>());
	TStrongObjectPtr<UQuestCompileRewardObserver> XP(NewObject<UQuestCompileRewardObserver>());
	AActor* Viewer = nullptr;
	FQuestRewardActivationContext GrantContext;
	if (bReward)
	{
		Viewer = Game.World->SpawnActor<AActor>();
		if (!Viewer) return false;
		GrantContext.Instigator = Viewer;
		Reward->RewardGuid = FGuid::NewGuid();
		FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(Reward.Get(), 25);
		auto* RequireFact = NewObject<URequireFactModifier>(Reward.Get());
		*FindFProperty<FStructProperty>(URequireFactModifier::StaticClass(), TEXT("RequiredFact"))
			->ContainerPtrToValuePtr<FGameplayTag>(RequireFact) = Condition->FactTag;
		AppendModifier(*Reward, *RequireFact);
		ObserveXP(Game, *XP, Reward->RewardGuid);
	}
	const auto IsRewardBlocked = [&]
	{
		const auto Preview = Reward->DispatchDescribeReward(Viewer, ReceiverTag);
		return Preview.Num() == 1 && !Preview[0].Blockers.IsEmpty();
	};
	const auto GrantReward = [&]
	{
		UQuestRewardNode::GrantRewardSet({Reward.Get()}, GrantContext, Game.Instance->GetSubsystem<USignalSubsystem>());
	};
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Receiver.Graph);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
	TestFalse(TEXT("An already compiled consumer waits before the renamed step completes"), Game.IsActive(*Receiver.Graph, TEXT("First")));
	if (bReward)
	{
		TestTrue(TEXT("The reward preview requires an unset fact"), IsRewardBlocked());
		GrantReward();
		TestEqual(TEXT("The unset fact blocks the actual grant"), XP->Grants, 0);
	}
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	if (!Complete(Game, *Source.Graph, TEXT("RenamedWork"), Solved)) return false;
	if (Scenario == TEXT("ResetFromPublisherFact"))
	{
		const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		const auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		FSimpleQuestSaveSnapshot Snapshot;
		return TestTrue(TEXT("The fact woke the other graph once and Reset cleared both the fact and its history"),
			Observer->Starts == 1 && Facts->GetFactValue(CurrentFact) == 0 && State->GetResolutionCount(Current) == 0
			&& State->GetEntryCount(ReceiverTag) == 0 && !USimpleQuestBlueprintLibrary::IsQuestLive(Game.World, ReceiverTag))
			&& TestEqual(TEXT("The new session can be captured"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Snapshot),
				EQuestSnapshotCaptureResult::Captured);
	}
	if (bReward)
	{
		TestFalse(TEXT("The same reward preview follows the renamed owner's fact"), IsRewardBlocked());
		GrantReward();
		TestTrue(TEXT("The granted amount matches the unblocked preview"), XP->Amounts == TArray<int32>{25});
	}
	TestTrue(TEXT("The renamed step publishes its completed fact"), Game.Instance->GetSubsystem<UWorldStateSubsystem>()->HasFact(CurrentFact));
	return TestTrue(TEXT("The direct fact wakes the already compiled consumer under the renamed owner"),
		Receiver.Graph->GetCompiledSourceHash() == ConsumerHash && Game.IsActive(*Receiver.Graph, TEXT("First")));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCrossAssetFactFollowsRename_Gate, FQuestCrossAssetFactFollowsRename, "SimpleQuest.Runtime.CrossAssetFactFollowsRename.Gate", QuestCompilePublicationTests::Flags)
bool FQuestCrossAssetFactFollowsRename_Gate::RunTest(const FString&)
{
	return RunVariant(TEXT("Gate"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCrossAssetFactFollowsRename_RequireFactReward, FQuestCrossAssetFactFollowsRename, "SimpleQuest.Runtime.CrossAssetFactFollowsRename.RequireFactReward", QuestCompilePublicationTests::Flags)
bool FQuestCrossAssetFactFollowsRename_RequireFactReward::RunTest(const FString&)
{
	return RunVariant(TEXT("RequireFactReward"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCrossAssetFactFollowsRename_ResetFromPublisherFact, FQuestCrossAssetFactFollowsRename, "SimpleQuest.Runtime.CrossAssetFactFollowsRename.ResetFromPublisherFact", QuestCompilePublicationTests::Flags)
bool FQuestCrossAssetFactFollowsRename_ResetFromPublisherFact::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetFromPublisherFact"));
}

#endif
