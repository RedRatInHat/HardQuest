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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestSnapshotReplacementTest, "SimpleQuest.Save.Restore.ReplacedFromActivation",
	QuestCompilePublicationTests::Flags)
bool FQuestSnapshotReplacementTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Setup;
	if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
	auto& Source = Setup.Source;
	const FQuestWorld Game;
	const auto Live = [&] { return Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(
		Game.World, StepTag(*Source.Graph, TEXT("First")))); };
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
	if (!Live() || !TestEqual(TEXT("Three interactions are required"), Live()->GetMaxElements(), 3)) return false;
	Live()->SetCurrentElements(1);
	const auto One = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
	Live()->SetCurrentElements(2);
	const auto Two = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
	const auto HasProgress = [](const FSimpleQuestSaveSnapshot& Snapshot, int32 Value)
	{
		return Snapshot.ObjectiveStates.Num() == 1 && Snapshot.ObjectiveStates.CreateConstIterator().Value().CurrentElements == Value;
	};
	if (!TestTrue(TEXT("Both input snapshots have saved progress for the same placement"),
		HasProgress(One, 1) && HasProgress(Two, 2) && Two.ObjectiveStates.Contains(One.ObjectiveStates.CreateConstIterator().Key()))) return false;
	bool bReplaced = false;
	UQuestEditingObjectiveProbe::OnNextRestore = [&]
	{
		bReplaced = USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Game.World, Two);
	};
	ON_SCOPE_EXIT { UQuestEditingObjectiveProbe::OnNextRestore = nullptr; };
	USimpleQuestBlueprintLibrary::RestoreQuestState(Game.World, One);
	if (!TestTrue(TEXT("A second snapshot was accepted from the first restore"), bReplaced)) return false;
	USimpleQuestBlueprintLibrary::RestoreQuestGraphs(Game.World);
	if (!TestNotNull(TEXT("The second objective was rebuilt"), Live())) return false;
	TestEqual(TEXT("The second snapshot owns its progress"), Live()->GetCurrentElements(), 2);
	FSimpleQuestSaveSnapshot Out;
	TestEqual(TEXT("The complete replacement is writable"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Out),
		EQuestSnapshotCaptureResult::Captured);
	if (!TestTrue(TEXT("The next save still contains two interactions"), HasProgress(Out, 2))) return false;

	// Same session and graph, different activation. An old checkpoint cannot leak into a new objective.
	TWeakObjectPtr<UQuestObjective> Replaced;
	UQuestEditingObjectiveProbe::OnNextRestore = [&]
	{
		const auto Tag = StepTag(*Source.Graph, TEXT("First"));
		Replaced = Live();
		USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Tag);
		USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, Tag);
	};
	USimpleQuestBlueprintLibrary::RestoreQuestState(Game.World, Two);
	if (!TestTrue(TEXT("The callback restarted the same step"), Live() && Replaced.IsValid() && Live() != Replaced.Get())) return false;
	return TestEqual(TEXT("The new activation starts with its own count"), Live()->GetCurrentElements(), 0);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRestoreObligationsTest, "SimpleQuest.Save.Restore.RequiredData",
	QuestCompilePublicationTests::Flags)
bool FQuestRestoreObligationsTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Setup;
	if (!Setup.Build()) return false;
	auto& Source = Setup.Source;
	const FQuestWorld Game;
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
	const FGameplayTag Tag = StepTag(*Source.Graph, TEXT("First"));
	const auto Saved = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
	FSimpleQuestSaveSnapshot Partial;
	// A real, loadable package with the wrong class cannot supply a questline.
	const FSoftObjectPath Unavailable(UObject::StaticClass());
	const FScopedCVar<int32> ImmediateCompletion(TEXT("s.StreamableDelegateDelayFrames"), 0);
	auto Mixed = Saved;
	Mixed.ActiveGraphs.Add(Unavailable);
	AddExpectedMessagePlain(TEXT("could not load graph '/Script/CoreUObject.Object'"), EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("Could not restore questline '/Script/CoreUObject.Object'"), EAutomationExpectedMessageFlags::Contains, 1);
	USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(Game.World, Mixed);
	USimpleQuestBlueprintLibrary::RestoreQuestline(Game.World, TSoftObjectPtr<UQuestlineGraph>(Unavailable));
	FlushAsyncLoading();
	TestEqual(TEXT("The missing manual root blocks writes"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Unavailable);
	USimpleQuestBlueprintLibrary::RestoreQuestGraphs(Game.World);
	TestTrue(TEXT("The other root did load"), Game.IsActive(*Source.Graph, TEXT("First")));
	TestEqual(TEXT("A successful batch cannot forgive the failed root"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Unavailable);

	USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(Game.World, Mixed);
	TestEqual(TEXT("An outstanding batch is busy"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial),
		EQuestSnapshotCaptureResult::Busy);
	USimpleQuestBlueprintLibrary::RestoreQuestGraphs(Game.World);
	FlushAsyncLoading();
	USimpleQuestBlueprintLibrary::RestoreQuestline(Game.World, Source.Graph);
	TestEqual(TEXT("A successful manual retry cannot forgive another failed root"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Unavailable);

	// Remove the dependency after compilation, as on a machine without the objective's package.
	auto* Published = Source.Graph->GetCompiledNodes().FindRef(Tag.GetTagName()).Get();
	if (!TestNotNull(TEXT("The saved step is still in the graph"), Published)) return false;
	auto* Type = FindFProperty<FSoftClassProperty>(Published->GetClass(), TEXT("QuestObjective"));
	if (!Type) return false;
	auto& Objective = *Type->ContainerPtrToValuePtr<TSoftClassPtr<UQuestObjective>>(Published);
	const auto ValidClass = Objective;
	Objective.Reset();
	AddExpectedMessagePlain(FString::Printf(TEXT("Cannot restore live objective '%s'"), *Tag.ToString()), EAutomationExpectedMessageFlags::Contains, 1);
	USimpleQuestBlueprintLibrary::RestoreQuestState(Game.World, Saved);
	TestFalse(TEXT("The missing class left the objective unavailable"), Game.IsActive(*Source.Graph, TEXT("First")));
	FCountingGraph Unrelated;
	if (!Unrelated.Build()) return false;
	TestNull(TEXT("Failed restoration blocks gameplay from another graph"), Unrelated.Start(Game));
	TestEqual(TEXT("A missing live objective blocks capture"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Unavailable);
	Objective = ValidClass;
	USimpleQuestBlueprintLibrary::RestoreQuestState(Game.World, Saved);
	TestTrue(TEXT("A fresh restore recovers the objective"), Game.IsActive(*Source.Graph, TEXT("First")));
	return TestEqual(TEXT("A fresh successful restore permits saving"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Captured);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPlacementResume, "SimpleQuest.Save.Schema.PlacementResume", QuestCompilePublicationTests::Flags)
bool FQuestPlacementResume::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FPlacementGraphs Layout;
	if (!Layout.Build(true)) return false;
	auto& [Child,Left,Right] = Layout;
	const auto First = StepTag(*Child.Graph, TEXT("First"));
	const auto Second = StepTag(*Child.Graph, TEXT("Second"));
	const auto Outcome = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Type = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveGame"));
	const auto* Field = Type ? FindFProperty<FStructProperty>(Type, TEXT("Snapshot")) : nullptr;
	if (!Field || Field->Struct != FSimpleQuestSaveSnapshot::StaticStruct()) return false;
	for (int Mode : {0,1,2})
	{
		const FQuestWorld Game;
		const auto Parents = [&]
		{
			API::StartQuestline(Game.World, Left.Graph);
			API::StartQuestline(Game.World, Right.Graph);
		};
		if (Mode == 2) Parents();
		API::StartQuestline(Game.World, Child.Graph);
		auto* Original = API::GetActiveObjectiveForTag(Game.World, First);
		if (!TestTrue(TEXT("Completion targets the standalone step"), Original && Original->GetOwningStepTag() == First)) continue;
		if (Mode == 1) Parents();
		const auto Before = API::CaptureQuestState(Game.World);
		if (!TestTrue(TEXT("Standalone starts"), CompleteInstance(Original, Outcome))) continue;
		const auto Check = [&](const FQuestWorld& Session, FSimpleQuestSaveSnapshot& Data)
		{
			if (!TestEqual(TEXT("Strict placement snapshot"), API::TryCaptureWithoutAdvancing(Session.World, Data), EQuestSnapshotCaptureResult::Captured)) return false;
			TestEqual(TEXT("No phantom step"), Data.RequiredPlacements.Num(), Mode ? 3 : 1);
			for (UQuestlineGraph* Graph : {Child.Graph,Left.Graph,Right.Graph})
			{
				if (!Mode && Graph != Child.Graph) continue;
				const auto Route = Graph == Child.Graph ? Second : StepTag(*Graph, TEXT("Placement.First"));
				auto* Node = Graph->GetCompiledNodes().FindRef(Route.GetTagName()).Get();
				bool Found = false;
				for (const auto& Pair : Data.RequiredPlacements)
				{
					const auto& Work = Pair.Value;
					Found |= Node && Work.bLive && Work.Root == FSoftObjectPath(Graph) && Work.Route == Route.GetTagName() && Work.Placement == Node->GetQuestGuid();
				}
				TestTrue(FString(TEXT("Correct owner of ")) + Route.ToString(), Found);
				auto* Objective = API::GetActiveObjectiveForTag(Session.World, Route);
				TestTrue(TEXT("The expected objective has that contextual tag"), Objective && Objective->GetOwningStepTag() == Route);
			}
			return true;
		};
		auto* Save = UGameplayStatics::CreateSaveGameObject(Type);
		auto& Data = *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Save);
		TArray<uint8> Bytes;
		if (!Check(Game, Data) || !UGameplayStatics::SaveGameToMemory(Save, Bytes)) return false;
		auto* Loaded = UGameplayStatics::LoadGameFromMemory(Bytes);
		if (!Loaded || !Loaded->IsA(Type)) return false;
		const FQuestWorld Next;
		if (!RestoreChecked(*this, Next.World, *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Loaded))) continue;
		FSimpleQuestSaveSnapshot Recaptured;
		if (!Check(Next, Recaptured) || !Mode) continue;
		API::EndQuestlineRun(Next.World, Child.Graph);
		const auto Local = StepTag(*Left.Graph, TEXT("Placement.First"));
		auto* A = Cast<UQuestEditingObjectiveProbe>(API::GetActiveObjectiveForTag(Next.World, Local));
		auto* B = Cast<UQuestEditingObjectiveProbe>(API::GetActiveObjectiveForTag(Next.World, StepTag(*Right.Graph, TEXT("Placement.First"))));
		if (!TestTrue(TEXT("Linked waits survive"), A && B && A != B)) continue;
		SpawnTrigger(*Next.World, FGameplayTagContainer(Local))->SendTriggerEvent();
		TestTrue(TEXT("Only addressed sibling advances"), A->Triggers == 1 && B->Triggers == 0);
		if (Mode == 1)
		{
			for (const auto& Entry : Before.RequiredPlacements)
				if (Entry.Value.Route == First.GetTagName()) Data.RequiredPlacements.Add(Entry.Key, Entry.Value);
			TArray<uint8> Inconsistent;
			if (!UGameplayStatics::SaveGameToMemory(Save, Inconsistent)) return false;
			const auto Untouched = Inconsistent;
			auto* OldArchive = UGameplayStatics::LoadGameFromMemory(Inconsistent);
			if (!OldArchive || !OldArchive->IsA(Type)) return false;
			const FQuestWorld Conflict;
			API::RestoreQuestState(Conflict.World, *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(OldArchive));
			TestTrue(TEXT("Rejected archive intact"), Untouched == Inconsistent);
			FString Reason;
			TestFalse(TEXT("Three claims on two contributions are ambiguous"), API::IsQuestRestoreComplete(Conflict.World, Reason));
			TestTrue(TEXT("Conflict identifies placement and root"), Reason.Contains(TEXT("placement")) && Reason.Contains(TEXT("/Temp/")));
			TestTrue(TEXT("Cannot overwrite failed slot"), API::TryCaptureWithoutAdvancing(Conflict.World, Recaptured) != EQuestSnapshotCaptureResult::Captured);
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCaptureMutation, "SimpleQuest.Save.Schema.MutationDuringCapture", QuestCompilePublicationTests::Flags)
bool FQuestCaptureMutation::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Setup;
	if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
	const FQuestWorld Game;
	auto* Objective = Cast<UQuestEditingObjectiveProbe>(Setup.Start(Game));
	if (!Objective) return false;
	Objective->SetCurrentElements(1);
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	const auto Fact = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	Objective->OnCapture = [=] { Facts->AddFact(Fact); };
	FSimpleQuestSaveSnapshot Data;
	auto Capture = [&] { return USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Data); };
	TestTrue(TEXT("A mutation invalidates the candidate"), Capture() != EQuestSnapshotCaptureResult::Captured);
	TestTrue(TEXT("Refused snapshot cannot be written"), Facts->HasFact(Fact) && Data.Version == FSimpleQuestSaveSnapshot::InvalidVersion);
	if (!TestTrue(TEXT("A retry captures the coherent state"), Capture() == EQuestSnapshotCaptureResult::Captured && Data.WorldFacts.Contains(Fact))) return false;
	// T09. Same live objective, same counters, different author policy.
	TestTrue(TEXT("Counters require progress by default"), Objective->GetProgressPolicy() == EQuestProgressPolicy::Required);
	Objective->SetPolicy(EQuestProgressPolicy::BlockCapture);
	TestTrue(TEXT("A blocked counter vetoes the whole snapshot"), Capture() != EQuestSnapshotCaptureResult::Captured
		&& Data.Version == FSimpleQuestSaveSnapshot::InvalidVersion);
	Objective->SetPolicy(EQuestProgressPolicy::Required);
	TestTrue(TEXT("Removing the veto re-enables capture"), Capture() == EQuestSnapshotCaptureResult::Captured);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRegistryDiagnostic, "SimpleQuest.Save.RegistryReentryDiagnostic", QuestCompilePublicationTests::Flags)
bool FQuestRegistryDiagnostic::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	const FQuestWorld Origin;
	if (!Graph.Build() || !Graph.Start(Origin)) return false;
	Graph.Get(Origin)->SetCurrentElements(2);
	FSimpleQuestSaveSnapshot Saved;
	if (API::TryCaptureWithoutAdvancing(Origin.World, Saved) != EQuestSnapshotCaptureResult::Captured) return false;
	for (bool Delayed : {false, true})
	for (bool Manual : {false, true})
	{
		const FQuestWorld Target;
		auto* State = Target.Instance->GetSubsystem<UQuestStateSubsystem>();
		TFunction<void()> Reply;
		if (Delayed)
		{
			Target.Instance->GetSubsystem<UQuestManagerSubsystem>()->HoldLoadResponse =
				[&Reply](TFunction<void()> Deliver) { Reply = MoveTemp(Deliver); };
		}
		bool Sent = false, Early = false;
		const auto Subscription = State->OnAnyRegistryChanged.AddLambda([&]
		{
			if (Sent) return;
			Sent = true;
			FString Reason;
			Early = API::IsQuestRestoreComplete(Target.World, Reason);
			if (Manual) API::RestoreQuestline(Target.World, Graph.Source.Graph);
		});
		API::TryApplyQuestSnapshot(Target.World, Saved, false);
		State->OnAnyRegistryChanged.Remove(Subscription);
		API::RestoreQuestGraphs(Target.World);
		if (Delayed)
		{
			if (!TestTrue(TEXT("The actual loader supplied its answer"), !!Reply)) return false;
			Reply();
		}
		FSimpleQuestSaveSnapshot Next;
		const auto Status = API::TryCaptureWithoutAdvancing(Target.World, Next);
		int32 Progress = Graph.Get(Target) ? Graph.Get(Target)->GetCurrentElements() : -1;
		AddInfo(FString::Printf(TEXT("D01 delayed=%d manual=%d notified=%d early=%d progress=%d capture=%d placements=%d"),
			Delayed, Manual, Sent, Early, Progress, Status == EQuestSnapshotCaptureResult::Captured, Next.RequiredPlacements.Num()));
		if (!Manual) TestTrue(TEXT("Standard restore keeps 2/3 and capture"), Sent && !Early && Progress == 2 &&
			Status == EQuestSnapshotCaptureResult::Captured && Next.RequiredPlacements.Num() == 1);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestSlotOwner, "SimpleQuest.Save.QuickStartSlotOwners", QuestCompilePublicationTests::Flags)
bool FQuestSlotOwner::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FQuestWorld Game;
	auto* Type = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveGame"));
	auto* Service = Game.Instance->GetSubsystemBase(FindObjectChecked<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveSubsystem")));
	const auto* Field = FindFProperty<FStructProperty>(Type, TEXT("Snapshot"));
	if (!Service || !Field) return false;
	const auto Command = [&](FName Name, const FString& Slot)
	{
		auto* Func = Service->FindFunctionChecked(Name);
		FStructOnScope Params(Func);
		*FindFProperty<FStrProperty>(Func, TEXT("SlotName"))->ContainerPtrToValuePtr<FString>(Params.GetStructMemory()) = Slot;
		Service->ProcessEvent(Func, Params.GetStructMemory());
		auto* Result = CastField<FBoolProperty>(Func->GetReturnProperty());
		return Result && Result->GetPropertyValue_InContainer(Params.GetStructMemory());
	};
	const auto Bytes = [](const FString& Slot)
	{
		TArray<uint8> Image;
		UGameplayStatics::LoadDataFromSlot(Image, Slot, 0);
		return Image;
	};
	auto* State = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	const auto Fact = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	for (bool Reverse : {false,true})
	{
		const FString A = UniqueName(), B = A + TEXT(".v2"), C = B + TEXT(".v2");
		ON_SCOPE_EXIT { for (const auto& Path : {A,B,C}) if (UGameplayStatics::DoesSaveGameExist(Path,0)) UGameplayStatics::DeleteGameInSlot(Path,0); };
		const auto Store = [&](const FString& Name, int32 Value)
		{
			State->RestoreFacts({{Fact,Value}});
			Command(TEXT("RequestSave"), Name);
			TestTrue(TEXT("Owner sees own slot"), Command(TEXT("HasSave"), Name));
		};
		Store(Reverse ? B : A, Reverse ? 20 : 10);
		TestFalse(TEXT("A single file has only one logical name"), Command(TEXT("HasSave"), Reverse ? A : B));
		const auto First = Bytes(Reverse ? C : B);
		Store(Reverse ? A : B, Reverse ? 10 : 20);
		TestTrue(TEXT("Neighbor bytes unchanged"), First.Num() && Bytes(Reverse ? C : B) == First);
		for (const auto& Name : {A,B})
		{
			State->RestoreFacts({});
			Command(TEXT("RequestLoad"), Name);
			TestEqual(TEXT("Load selects the logical owner"), State->GetFactValue(Fact), Name == A ? 10 : 20);
			USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		}
	}
	for (int32 Schema : {1,2,3,99,0,-1,-2,-3,-4})
	{
		const FString A = UniqueName(), B = A + TEXT(".v2");
		ON_SCOPE_EXIT { if (UGameplayStatics::DoesSaveGameExist(B,0)) UGameplayStatics::DeleteGameInSlot(B,0); };
		TArray<uint8> Image;
		if (Schema == 0)
		{
			if (!FFileHelper::LoadFileToArray(Image, *(FPaths::ProjectDir() / TEXT("Scripts/Fixtures/HardQuest-v1.sav")))) return false;
		}
		else if (Schema == -4)
		{
			if (!FFileHelper::LoadFileToArray(Image, *(FPaths::ProjectDir() / TEXT("Scripts/Fixtures/HardQuest-v2.sav")))) return false;
		}
		else if (Schema == -1) Image = {0,0,0,0};
		else
		{
			auto* File = UGameplayStatics::CreateSaveGameObject(Type);
			auto& Snapshot = *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(File);
			Snapshot.Version = Schema < 0 ? FSimpleQuestSaveSnapshot::CurrentVersion : Schema;
			if (Schema == -2)
				if (auto* Owner = FindFProperty<FStrProperty>(Type, TEXT("LogicalSlot")))
					*Owner->ContainerPtrToValuePtr<FString>(File) = TEXT("another owner");
			if (!UGameplayStatics::SaveGameToMemory(File, Image)) return false;
			if (Schema == -3) Image.Pop(); // Retain the header and schema, truncate the payload.
		}
		if (!UGameplayStatics::SaveDataToSlot(Image,B,0)) return false;
		TestEqual(TEXT("Owner under suffix convention"), Command(TEXT("HasSave"), A), Schema == 2 || Schema == 3 || Schema == -4);
		TestEqual(TEXT("Owner under literal convention"), Command(TEXT("HasSave"), B), Schema == 1 || Schema == 0);
		if (Schema == 3) continue;
		for (int32 Attempt = 0; Attempt < 2; ++Attempt)
		{
			Command(TEXT("RequestSave"), A);
			TestTrue(TEXT("A refused write preserves every byte"), Image == Bytes(B));
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestSaveDuringColdStart, "SimpleQuest.Save.ColdStartUsesItsOwnSession",
	QuestCompilePublicationTests::Flags)
bool FQuestSaveDuringColdStart::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FString Mount = TEXT("/SimpleQuestColdStart") + UniqueName() + TEXT("/");
	const FString Directory = FPaths::ProjectSavedDir() / TEXT("Automation") / UniqueName() / TEXT("");
	FPackageName::RegisterMountPoint(Mount, Directory);
	const auto Fixture = MakeShared<QuestTestFixtures::FCompileFixture>(*(Mount + TEXT("Source")));
	Fixture->Graph->SetQuestlineID(UniqueName());
	const auto Unmount = [Mount, Directory] { FPackageName::UnRegisterMountPoint(Mount, Directory); };
	auto* Start = StartFirst(*Fixture->Graph);
	if (!Start) { Unmount(); return false; }
	AssignMissingPlacementIds(*Fixture->Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture->Graph)) { Unmount(); return false; }
	const FGameplayTag Target = StepTag(*Fixture->Graph, TEXT("First"));
	const FString ColdPackage = Mount + TEXT("Cold");
	const auto Filename = [](const FString& Package)
	{
		return FPackageName::LongPackageNameToFilename(Package, FPackageName::GetAssetPackageExtension());
	};
	const FString SavedSource = Filename(Fixture->Package->GetName());
	const FString SavedCold = Filename(ColdPackage);
	const auto Cleanup = [Fixture, ColdPackage, Unmount]
	{
		if (UPackage* Package = FindPackage(nullptr, *ColdPackage)) ResetLoaders(Package);
		ResetLoaders(Fixture->Package);
		Unmount();
	};
	FSavePackageArgs SaveArgs;
	SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(SavedSource), true);
	if (!TestTrue(TEXT("Write a real package for the cold start"), UPackage::SavePackage(Fixture->Package, Fixture->Graph, *SavedSource, SaveArgs)
		&& IFileManager::Get().Copy(*SavedCold, *SavedSource) == COPY_OK))
	{
		Cleanup();
		return false;
	}
	const TSoftObjectPtr<UQuestlineGraph> Cold(FSoftObjectPath(ColdPackage + TEXT(".") + Fixture->Graph->GetName()));
	if (!TestNull(TEXT("The soft start target begins unloaded"), Cold.Get()))
	{
		Cleanup();
		return false;
	}
	// Reuse the cold package before the first load. A hold can launch a manual restore while capture is draining it.
	// T09. Hold actual load completions, including the inline fast path when the package is resident.
	using FAnswer = TFunction<void()>;
	const auto NestedReply = MakeShared<FAnswer>();
	const auto RetiredReply = MakeShared<FAnswer>();
	const auto Restoring = MakeShared<FQuestWorld>();
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	AssignMissingPlacementIds(*Source.Graph);
	auto* Step = StartFirst(*Source.Graph);
	TArray<UQuestlineNode_Step*> Steps;
	Source.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	if (!Step || Steps.Num() != 2 || !Wire(Step, TEXT("Any Outcome"), Steps[1], TEXT("Activate"))
		|| !Compiler.Compile(Source.Graph)) { Cleanup(); return false; }
	USimpleQuestBlueprintLibrary::StartQuestline(Restoring->World, Source.Graph);
	const auto Hold = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(Restoring->World,
		StepTag(*Source.Graph, TEXT("First")), TEXT("Cutscene"));
	const TStrongObjectPtr<UQuestEditingStartObserver> Receiver(NewObject<UQuestEditingStartObserver>());
	Restoring->Instance->GetSubsystem<UQuestManagerSubsystem>()->HoldLoadResponse =
		[NestedReply](FAnswer Answer) { *NestedReply = MoveTemp(Answer); };
	Receiver->FirstStart = [World = Restoring->World, Cold] { USimpleQuestBlueprintLibrary::RestoreQuestline(World, Cold); };
	Restoring->Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(StepTag(*Source.Graph, TEXT("Second")),
		Receiver.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	if (!Hold.IsValid() || !Complete(*Restoring, *Source.Graph, TEXT("First"),
		FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")))) { Cleanup(); return false; }
	TestEqual(TEXT("The successor is held"), Receiver->Starts, 0);
	FSimpleQuestSaveSnapshot Partial;
	const auto Status = USimpleQuestBlueprintLibrary::TryCaptureQuestState(Restoring->World, Partial);
	TestEqual(TEXT("The drain started a cold restore"), Receiver->Starts, 1);
	TestEqual(TEXT("Capture waits for the nested manual restore"), Status, EQuestSnapshotCaptureResult::Busy);
	TestEqual(TEXT("The in-flight snapshot stays invalid"), Partial.Version, FSimpleQuestSaveSnapshot::InvalidVersion);
	const auto Cancelled = MakeShared<FQuestWorld>();
	const auto Accepted = MakeShared<FQuestWorld>();
	if (!Cancelled->World || !Accepted->World)
	{
		Cleanup();
		return false;
	}
	const FString Slot = UniqueName();
	auto* SaveClass = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveSubsystem"));
	auto* Save = SaveClass ? Cancelled->Instance->GetSubsystemBase(SaveClass) : nullptr;
	auto* Request = Save ? Save->FindFunction(TEXT("RequestSave")) : nullptr;
	if (!TestNotNull(TEXT("Find the demo's normal save entry point"), Request))
	{
		Cleanup();
		return false;
	}
	const FString Existing = Slot + TEXT("_existing");
	// Make an erroneous rewrite observable even if the test world has not advanced its clock.
	auto* Facts = Cancelled->Instance->GetSubsystem<UWorldStateSubsystem>();
	const auto Marker = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	Facts->RestoreFacts({{Marker, 37}});
	FStructOnScope Previous(Request);
	*FindFProperty<FStrProperty>(Request, TEXT("SlotName"))->ContainerPtrToValuePtr<FString>(Previous.GetStructMemory()) = Existing;
	Save->ProcessEvent(Request, Previous.GetStructMemory());
	TArray<uint8> Before;
	if (!TestTrue(TEXT("A complete save before a request"), UGameplayStatics::LoadDataFromSlot(Before, Existing + TEXT(".v2"), 0)
		&& UGameplayStatics::LoadGameFromMemory(Before) != nullptr)) { Cleanup(); return false; }
	Facts->RestoreFacts({});
	Cancelled->Instance->GetSubsystem<UQuestManagerSubsystem>()->HoldLoadResponse =
		[RetiredReply](FAnswer Answer) { *RetiredReply = MoveTemp(Answer); };
	USimpleQuestBlueprintLibrary::StartQuestline(Cancelled->World, Cold);
	FSimpleQuestSaveSnapshot Snapshot;
	TestEqual(TEXT("An accepted cold start keeps capture busy"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Cancelled->World, Snapshot),
		EQuestSnapshotCaptureResult::Busy);
	FStructOnScope Arguments(Request);
	*FindFProperty<FStrProperty>(Request, TEXT("SlotName"))->ContainerPtrToValuePtr<FString>(Arguments.GetStructMemory()) = Slot;
	Save->ProcessEvent(Request, Arguments.GetStructMemory());
	Save->ProcessEvent(Request, Previous.GetStructMemory());
	USimpleQuestBlueprintLibrary::ResetQuestState(Cancelled->World);
	USimpleQuestBlueprintLibrary::StartQuestline(Accepted->World, Cold);
	// Asset validation and async completion can span several frames. Wait on the observable
	// outcomes, and only retry Busy. A missing graph on a successful capture must fail immediately.
	const double Deadline = FPlatformTime::Seconds() + 10.0;
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, Cancelled, Accepted, Restoring, Slot, Target, Cleanup, Cold, Deadline, NestedReply, RetiredReply, Existing, Before, Successor = Steps[1]->QuestGuid]
	{
		const auto* Started = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Accepted->World, Target);
		if ((!Started || !*NestedReply || !*RetiredReply) && FPlatformTime::Seconds() < Deadline) return false;
		ON_SCOPE_EXIT
		{
			for (const auto& Name : {Existing, Slot, Slot + TEXT("_live")})
				for (auto Suffix : {TEXT(""),TEXT(".v2")})
					if (UGameplayStatics::DoesSaveGameExist(Name + Suffix,0)) UGameplayStatics::DeleteGameInSlot(Name + Suffix,0);
			Cleanup();
		};
		if (!TestTrue(TEXT("Both loader responses arrived"), !!*NestedReply && !!*RetiredReply)) return true;
		(*RetiredReply)();
		(*NestedReply)();
		FSimpleQuestSaveSnapshot Result;
		const auto Restored = USimpleQuestBlueprintLibrary::TryCaptureQuestState(Restoring->World, Result);
		Cancelled->Instance->GetTimerManager().Tick(0.016f);
		TArray<uint8> After;
		TestTrue(TEXT("Reset preserves previous slot bytes"), UGameplayStatics::LoadDataFromSlot(After, Existing + TEXT(".v2"), 0) && Before == After);
		TestFalse(TEXT("No literal legacy slot"), UGameplayStatics::DoesSaveGameExist(Existing,0));
		TestFalse(TEXT("QuickStart never writes a requested slot from a replacement session"), (UGameplayStatics::DoesSaveGameExist(Slot, 0) || UGameplayStatics::DoesSaveGameExist(Slot + TEXT(".v2"), 0)));
		TestNull(TEXT("The old async callback does not restart the reset session"),
			USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Cancelled->World, Target));
		TestNotNull(TEXT("An identical request in a separate session does finish"), Started);
		TestEqual(TEXT("Capture resumes after the nested restore"), Restored, EQuestSnapshotCaptureResult::Captured);
		TestTrue(TEXT("The snapshot contains the graph registered by the nested restore"), Result.ActiveGraphs.Contains(Cold.ToSoftObjectPath()));
		bool bFoundSuccessor = false;
		for (const auto& Work : Result.RequiredPlacements)
			bFoundSuccessor |= Work.Value.Placement == Successor && Work.Value.bLive;
		TestTrue(TEXT("The source step survives registering the cold graph"), bFoundSuccessor);
		auto* Class = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveSubsystem"));
		auto* Live = Accepted->Instance->GetSubsystemBase(Class);
		auto* Action = Live->FindFunctionChecked(TEXT("RequestSave"));
		FStructOnScope Params(Action);
		*FindFProperty<FStrProperty>(Action, TEXT("SlotName"))->ContainerPtrToValuePtr<FString>(Params.GetStructMemory()) = Slot + TEXT("_live");
		Live->ProcessEvent(Action, Params.GetStructMemory());
		TestNotNull(TEXT("Independent cold start wrote readable bytes"), UGameplayStatics::LoadGameFromSlot(Slot + TEXT("_live.v2"),0));
		TestEqual(TEXT("Capture resumes after all starts finish"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Accepted->World, Result),
			EQuestSnapshotCaptureResult::Captured);
		return true;
	}));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRestoreVersionContract, "SimpleQuest.Save.Schema.ActivePlacement", QuestCompilePublicationTests::Flags)
bool FQuestRestoreVersionContract::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Graph(FGuid(0x6E9444F5, 0x55724082, 0x9187BA38, 0x03AF2CC9));
	if (!Graph.Build()) return false;
	{
		const auto File = FPaths::ProjectDir() / TEXT("Scripts/Fixtures/HardQuest-v2.sav");
		TArray<uint8> Original, After;
		if (!FFileHelper::LoadFileToArray(Original, *File)) return false;
		auto* Loaded = UGameplayStatics::LoadGameFromMemory(Original);
		auto* Field = Loaded ? FindFProperty<FStructProperty>(Loaded->GetClass(), TEXT("Snapshot")) : nullptr;
		if (!Field || Field->Struct != FSimpleQuestSaveSnapshot::StaticStruct()) return false;
		const FQuestWorld Archived;
		const auto& Snapshot = *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Loaded);
		if (Snapshot.Version != 2 || !RestoreChecked(*this, Archived.World, Snapshot)) return false;
		TestTrue(TEXT("Archived v2 progress"), Graph.Get(Archived) && Graph.Get(Archived)->GetCurrentElements() == 2);
		auto Filtered = Snapshot;
		for (auto& Pair : Filtered.ObjectiveStates) Pair.Value.bHasState = false;
		const FQuestWorld Next;
		TestTrue(TEXT("v2 filtered progress survives"), RestoreChecked(*this, Next.World, Filtered)
			&& Graph.Get(Next) && Graph.Get(Next)->GetCurrentElements() == 2);
		TestTrue(TEXT("Historical file unchanged"), FFileHelper::LoadFileToArray(After,*File) && Original == After);
	}
	const FQuestWorld Game;
	auto* First = Graph.Start(Game);
	if (!First) return false;
	First->SetCurrentElements(2);
	const auto Saved = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
	TestEqual(TEXT("New saves use placement input schema v3"), Saved.Version, 3);
	for (int32 Count : {0, 2})
	{
		auto Legacy = Saved;
		Legacy.RequiredPlacements.Reset();
		Legacy.Version = 1;
		for (auto& Pair : Legacy.ObjectiveStates)
		{
			Pair.Value.bHasState = false;
			Pair.Value.CurrentElements = Count;
		}
		const FQuestWorld Previous;
		if (!RestoreChecked(*this, Previous.World, Legacy)) return false;
		auto* Loaded = Graph.Get(Previous);
		TestTrue(TEXT("v1 filtered counter resumes"), Loaded && Loaded->GetCurrentElements() == Count && Loaded->GetMaxElements() == 3);
		auto Written = USimpleQuestBlueprintLibrary::CaptureQuestState(Previous.World);
		const FQuestWorld Again;
		TestTrue(TEXT("Rewritten progress resumes"), RestoreChecked(*this, Again.World, Written) &&
			Graph.Get(Again) && Graph.Get(Again)->GetCurrentElements() == Count);
		for (const auto& Pair : Legacy.ObjectiveStates) TestFalse(TEXT("Input not mutated"), Pair.Value.bHasState);
	}
	{
		auto Ambiguous = Saved;
		for (auto& Pair : Ambiguous.ObjectiveStates) Pair.Value.bHasState = false;
		const FQuestWorld Previous;
		auto* Live = Graph.Start(Previous);
		TestFalse(TEXT("Missing v3 marker refused"), USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Previous.World, Ambiguous));
		FSimpleQuestSaveSnapshot Refused;
		TestTrue(TEXT("Ambiguous state cannot be overwritten"),
			USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Previous.World, Refused) != EQuestSnapshotCaptureResult::Captured);
		TestTrue(TEXT("Refusal keeps previous instance"), Graph.Get(Previous) == Live);
		TestTrue(TEXT("Valid retry restores the original count"), RestoreChecked(*this, Previous.World, Saved) &&
			Graph.Get(Previous) && Graph.Get(Previous)->GetCurrentElements() == 2);
	}
	const auto HoldA = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(Game.World, Graph.Tag, TEXT("A"), true);
	const auto HoldB = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(Game.World, Graph.Tag, TEXT("B"), true);
	FSimpleQuestSaveSnapshot Strict;
	for (const auto& Hold : {HoldA, HoldB})
	{
		TestEqual(TEXT("Strict capture preserves holds"), USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Strict), EQuestSnapshotCaptureResult::Busy);
		TestEqual(TEXT("Busy does not leave a writable result"), Strict.Version, FSimpleQuestSaveSnapshot::InvalidVersion);
		USimpleQuestBlueprintLibrary::ReleaseQuestAdvancement(Game.World, Hold);
	}
	TestEqual(TEXT("Release allows strict capture"), USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Strict), EQuestSnapshotCaptureResult::Captured);
	TestTrue(TEXT("Capture preserves the exact activation"), First == Graph.Get(Game) && First->GetCurrentElements() == 2);
	auto Unknown = Saved;
	Unknown.Version = 99;
	TestFalse(TEXT("Future version refused before replacement"), USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Game.World, Unknown));
	TestTrue(TEXT("Refusal leaves original activation"), Graph.Get(Game) == First);
	for (const bool Extended : {false, true})
	{
		auto Legacy = Saved;
		Legacy.Version = 1;
		if (Extended) for (const auto& Work : Legacy.RequiredPlacements) Legacy.RequiredSteps.Add(Work.Key, Work.Value.Route);
		Legacy.RequiredPlacements.Reset();
		const FQuestWorld Previous;
		USimpleQuestBlueprintLibrary::RestoreQuestState(Previous.World, Legacy);
		FString Reason;
		TestTrue(TEXT("Earlier reader contract restores scoped progress"), Graph.Get(Previous) && Graph.Get(Previous)->GetCurrentElements() == 2
			&& USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(Previous.World, Reason));
	}
	const FQuestWorld Other;
	// HQ-PHASE. A synchronous subscriber must see pending work before the first notification.
	auto* StateDuringLoad = Other.Instance->GetSubsystem<UQuestStateSubsystem>();
	bool Notified = false;
	bool Premature = false;
	const auto Listener = StateDuringLoad->OnAnyRegistryChanged.AddLambda([&]
	{
		Notified = true;
		FString During;
		Premature |= USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(Other.World, During);
	});
	USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Other.World, Saved, false);
	StateDuringLoad->OnAnyRegistryChanged.Remove(Listener);
	TestTrue(TEXT("Restore not complete inside registry notifications"), Notified && !Premature);
	USimpleQuestBlueprintLibrary::RestoreQuestGraphs(Other.World);
	if (!TestTrue(TEXT("Restore in another session resumes 2/3"), Graph.Get(Other) && Graph.Get(Other)->GetCurrentElements() == 2)) return false;
	// Simulate a shipped replacement under the old routing name, without asking
	// the authoring compiler to approve an identity collision.
	auto* Published = Graph.Source.Graph->GetCompiledNodes().FindRef(Graph.Tag.GetTagName()).Get();
	auto* Guid = FindFProperty<FStructProperty>(Published->GetClass(), TEXT("QuestContentGuid"));
	if (!TestNotNull(TEXT("Placement identity on disk"), Guid)) return false;
	*Guid->ContainerPtrToValuePtr<FGuid>(Published) = FGuid::NewGuid();
	const FQuestWorld Changed;
	USimpleQuestBlueprintLibrary::RestoreQuestState(Changed.World, Saved);
	FSimpleQuestSaveSnapshot Lossy;
	TestTrue(TEXT("Missing original placement blocks a lossy save"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Changed.World, Lossy) != EQuestSnapshotCaptureResult::Captured);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResumeAfterExit, "SimpleQuest.Save.Schema.Continuation", QuestCompilePublicationTests::Flags)
bool FQuestResumeAfterExit::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FString Arg, Mode, Token;
	FGuid Key = FGuid::NewGuid();
	if (FParse::Value(FCommandLine::Get(), TEXT("QuestProbe="), Arg) &&
		(!Arg.Split(TEXT(":"), &Mode, &Token) || (Mode != TEXT("Write") && Mode != TEXT("Read"))
			|| !FGuid::ParseExact(Token, EGuidFormats::Digits, Key))) return false;
	const FString Path = FPaths::ProjectSavedDir() / TEXT("Automation") / (TEXT("Continuation_") + Key.ToString() + TEXT(".sav"));
	FCountingGraph Graph(Key);
	if (!Graph.Build()) return false;
	const auto Outcome = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto Finish = [&](const FQuestWorld& Game)
	{
		auto* Objective = Graph.Get(Game);
		if (!TestTrue(TEXT("Two actions before the final one"), Objective && Objective->GetCurrentElements() == 2)) return false;
		if (!CompleteInstance(Objective, Outcome)) return false;
		return TestEqual(TEXT("Exactly one resolution"), Game.Instance->GetSubsystem<UQuestStateSubsystem>()->GetResolutionCount(Graph.Tag), 1);
	};
	auto* Type = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveGame"));
	const auto* Field = Type ? FindFProperty<FStructProperty>(Type, TEXT("Snapshot")) : nullptr;
	if (!TestTrue(TEXT("The sample uses the public snapshot type"), Field && Field->Struct == FSimpleQuestSaveSnapshot::StaticStruct())) return false;
	TArray<uint8> Bytes;
	if (Mode != TEXT("Read"))
	{
		const FQuestWorld Game;
		auto* Objective = Graph.Start(Game);
		if (!Objective) return false;
		Objective->SetCurrentElements(2);
		auto* Save = UGameplayStatics::CreateSaveGameObject(Type);
		if (!Save) return false;
		auto& Data = *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Save);
		if (USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Data) != EQuestSnapshotCaptureResult::Captured ||
			!UGameplayStatics::SaveGameToMemory(Save, Bytes) || !Finish(Game)) return false;
		if (Mode == TEXT("Write")) return FFileHelper::SaveArrayToFile(Bytes, *Path, &IFileManager::Get(), FILEWRITE_NoReplaceExisting);
	}
	else if (!FFileHelper::LoadFileToArray(Bytes, *Path)) return false;
	auto* Loaded = UGameplayStatics::LoadGameFromMemory(Bytes);
	if (!TestTrue(TEXT("A real SaveGame was deserialized"), Loaded && Loaded->IsA(Type))) return false;
	const FQuestWorld Resumed;
	const auto& Snapshot = *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Loaded);
	for (int32 Repeat = 0; Repeat < 2; ++Repeat)
	{
		USimpleQuestBlueprintLibrary::RestoreQuestState(Resumed.World, Snapshot);
		FString Reason;
		if (!USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(Resumed.World, Reason))
		{
			AddError(TEXT("Checkpoint did not settle: ") + Reason);
			return false;
		}
		if (!Finish(Resumed)) return false;
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestOwnershipRoundTripTest, "SimpleQuest.Ownership.RoundTrip", QuestCompilePublicationTests::Flags)
bool FQuestOwnershipRoundTripTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FPlacementGraphs Layout;
	if (!Layout.Build(true)) return false;
	auto& [Child, Left, Right] = Layout;
	const FQuestWorld Game;
	const TArray<UQuestlineGraph*> Roots{Child.Graph, Left.Graph, Right.Graph};
	const TArray<FGameplayTag> Tags{StepTag(*Child.Graph, TEXT("First")), StepTag(*Left.Graph, TEXT("Placement.First")),
		StepTag(*Right.Graph, TEXT("Placement.First"))};
	for (int32 Index = 0; Index < Roots.Num(); ++Index)
	{
		FQuestObjectiveActivationParams Input;
		Input.Config.NumElementsRequired = 31 + Index;
		API::StartQuestline(Game.World, Roots[Index], Input);
	}
	const auto Check = [&](const FQuestWorld& Session)
	{
		for (int32 Index = 0; Index < Roots.Num(); ++Index)
		{
			auto* Current = Cast<UQuestEditingObjectiveProbe>(API::GetActiveObjectiveForTag(Session.World, Tags[Index]));
			if (TestNotNull(TEXT("Live placement"), Current))
			{
				TestEqual(TEXT("Exact placement"), Current->GetOwningStepTag(), Tags[Index]);
				TestEqual(TEXT("Each placement owns its input"), Current->ReceivedCount, 31 + Index);
			}
		}
	};
	Check(Game);
	if (!TestTrue(TEXT("One group key names multiple owners"),
		Game.Instance->GetSubsystem<UQuestStateSubsystem>()->ResolveCanonicalTags(Tags[0]).Num() > 1)) return false;
	API::ResetQuestRunState(Game.World, Tags[0]);
	Check(Game);
	const auto Data = API::CaptureQuestState(Game.World);
	const FQuestWorld Next;
	if (!RestoreChecked(*this, Next.World, Data)) return false;
	Check(Next);
	auto* Before = API::GetActiveObjectiveForTag(Next.World, Tags[0]);
	API::RestoreQuestline(Next.World, Child.Graph);
	TestTrue(TEXT("Repeated attachment keeps the same instance"), Before && Before == API::GetActiveObjectiveForTag(Next.World, Tags[0]));
	const auto Recaptured = API::CaptureQuestState(Next.World);
	TestEqual(TEXT("Repeated attachment preserves all obligations"), Recaptured.RequiredPlacements.Num(), 3);
	const FQuestWorld Again;
	if (RestoreChecked(*this, Again.World, Recaptured)) Check(Again);
	API::EndQuestlineRun(Next.World, Child.Graph);
	TestNull(TEXT("The stopped placement cannot borrow a linked target"), API::GetActiveObjectiveForTag(Next.World, Tags[0]));
	TestNotNull(TEXT("Independent sibling survives"), API::GetActiveObjectiveForTag(Next.World, Tags[1]));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestMissingProgressTest, "SimpleQuest.Ownership.RequiredProgress", QuestCompilePublicationTests::Flags)
bool FQuestMissingProgressTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const FQuestWorld Game;
	auto* Objective = Graph.Start(Game);
	if (!Objective) return false;
	Objective->SetCurrentElements(2);
	auto Data = API::CaptureQuestState(Game.World);
	if (!TestEqual(TEXT("Progress present"), Data.ObjectiveStates.Num(), 1)) return false;
	const FQuestWorld Healthy;
	if (!RestoreChecked(*this, Healthy.World, Data)) return false;
	TestTrue(TEXT("Control restores 2/3"), Graph.Get(Healthy) && Graph.Get(Healthy)->GetCurrentElements() == 2);
	// A v3 record is not admissible unless its exact placement declares the work.
	// Every failure must precede replacing the live world, including surplus records.
	for (int32 Kind = 0; Kind != 4; ++Kind)
	{
		auto Candidate = Data;
		const auto Key = FGuid::NewGuid();
		switch (Kind)
		{
		case 0: Candidate.DeferredActivations.Add(Key); break;
		case 1: Candidate.DeferredEntryQueues.Add(Key); break;
		case 2: Candidate.DeferredCompletions.Add(Key); break;
		case 3: Candidate.ObjectiveStates.Add(Key); break;
		}
		const FQuestWorld Active;
		auto* Original = Graph.Start(Active);
		if (!Original) return false;
		Original->SetCurrentElements(1);
		const auto Message = FString::Printf(TEXT("Surplus work kind %d rejected before commit"), Kind);
		TestFalse(Message, API::TryApplyQuestSnapshot(Active.World, Candidate, false));
		TestTrue(Message + TEXT(" preserves owner"), Graph.Get(Active) == Original && Original->GetCurrentElements() == 1);
	}
	Data.ObjectiveStates.Reset();
	const FQuestWorld Broken;
	API::RestoreQuestState(Broken.World, Data);
	FString Reason;
	TestFalse(TEXT("A live counting objective cannot silently resume at zero"), API::IsQuestRestoreComplete(Broken.World, Reason));
	TestFalse(TEXT("Failure identifies the missing progress"), Reason.IsEmpty());
	FCountingGraph Previous;
	if (!Previous.Build()) return false;
	auto* Live = Previous.Start(Game);
	if (!Live) return false;
	Live->SetCurrentElements(1);
	TestFalse(TEXT("Reject incomplete data before replacing an active session"), API::TryApplyQuestSnapshot(Game.World, Data, false));
	TestTrue(TEXT("Rejecting a damaged slot preserves the previous objective and progress"),
		Previous.Get(Game) == Live && Live->GetCurrentElements() == 1);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestMissingOwnerTest, "SimpleQuest.Ownership.MissingOwner", QuestCompilePublicationTests::Flags)
bool FQuestMissingOwnerTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const FQuestWorld Game;
	if (!Graph.Start(Game)) return false;
	FSimpleQuestSaveSnapshot Saved, Probe;
	if (API::TryCaptureWithoutAdvancing(Game.World, Saved) != EQuestSnapshotCaptureResult::Captured) return false;
	if (!TestEqual(TEXT("Saved active work"), Saved.RequiredPlacements.Num(), 1)) return false;
	Saved.RequiredPlacements.Reset();
	Saved.RequiredSteps.Reset();
	Saved.ObjectiveStates.Reset();
	API::RestoreQuestState(Game.World, Saved);
	TestTrue(TEXT("Live facts without any responsible placement block capture"),
		API::TryCaptureWithoutAdvancing(Game.World, Probe) != EQuestSnapshotCaptureResult::Captured);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPreflightDefinitionTest, "SimpleQuest.Ownership.DefinitionChange", QuestCompilePublicationTests::Flags)
bool FQuestPreflightDefinitionTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A, B;
	if (!A.Build() || !B.Build()) return false;
	const FQuestWorld Writer;
	auto* Old = B.Start(Writer);
	if (!Old) return false;
	Old->SetCurrentElements(2);
	const auto Save = API::CaptureQuestState(Writer.World);
	if (!TestEqual(TEXT("B recorded one placement"), Save.RequiredPlacements.Num(), 1)) return false;
	const FQuestWorld Reader;
	auto* Live = A.Start(Reader);
	if (!Live) return false;
	Live->SetCurrentElements(1);
	const auto* State = Reader.Instance->GetSubsystem<UQuestStateSubsystem>();
	const auto Entries = State->GetEntryCount(A.Tag);
	if (!TestTrue(TEXT("A has a history to protect"), Entries > 0)) return false;
	auto* Published = B.Source.Graph->GetCompiledNodes().FindRef(B.Tag.GetTagName()).Get();
	if (!Published) return false;
	auto* Field = FindFProperty<FSoftClassProperty>(Published->GetClass(), TEXT("QuestObjective"));
	if (!Field) return false;
	auto& Type = *Field->ContainerPtrToValuePtr<TSoftClassPtr<UQuestObjective>>(Published);
	const auto Original = Type;
	for (auto* Replacement : {UQuestEditingObjectiveProbe::StaticClass(), static_cast<UClass*>(nullptr)})
	{
		Type = Replacement;
		API::RestoreQuestState(Reader.World, Save);
		FString Failure;
		TestFalse(TEXT("Incompatible objective rejected"), API::IsQuestRestoreComplete(Reader.World, Failure));
		TestTrue(TEXT("Report identifies B and placement"), Failure.Contains(B.Source.Graph->GetPathName()) &&
			Failure.Contains(Save.RequiredPlacements.CreateConstIterator().Key().ToString()));
		TestTrue(TEXT("Same A, with prior progress"), A.Get(Reader) == Live && Live->GetCurrentElements() == 1);
		TestEqual(TEXT("A retains its history"), State->GetEntryCount(A.Tag), Entries);
		TestEqual(TEXT("B history was never installed"), State->GetEntryCount(B.Tag), 0);
	}
	Type = Original;
	if (!RestoreChecked(*this, Reader.World, Save)) return false;
	TestTrue(TEXT("Compatible B replaces A and recovers 2/3"), !A.Get(Reader) && B.Get(Reader) && B.Get(Reader)->GetCurrentElements() == 2);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObserverProjection, "SimpleQuest.Observer.RestoreProjection", QuestCompilePublicationTests::Flags)
bool FQuestObserverProjection::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A,B,C;
	if (!A.Build() || !B.Build() || !C.Build()) return false;
	FGameplayTagContainer Tags(A.Tag);
	Tags.AddTag(B.Tag);
	Tags.AddTag(C.Tag);
	const FQuestWorld Source;
	const auto Empty = API::CaptureQuestState(Source.World);
	if (!C.Start(Source)) return false;
	const auto Other = API::CaptureQuestState(Source.World);
	for (const auto* Snapshot : {&Empty, &Other})
	{
		const FQuestWorld Game, Fresh;
		auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		FQuestWatch Watch(Game, Tags), Control(Fresh, Tags);
		if (!A.Start(Game) || !B.Start(Game)) return false;
		API::ActivateQuest(Game.World, A.Tag, {}, false);
		auto Invalid = *Snapshot;
		++Invalid.Version;
		TestFalse(TEXT("Unsupported version is refused"), API::TryApplyQuestSnapshot(Game.World, Invalid));
		TestTrue(TEXT("Old projection and refusal history intact"), Watch.Active().Num() == 2 && !State->GetRefusalHistory(A.Tag).IsEmpty());
		if (!RestoreChecked(*this, Game.World, *Snapshot) || !RestoreChecked(*this, Fresh.World, *Snapshot)) return false;
		const auto Expected = Snapshot == &Other ? FGameplayTagContainer(C.Tag) : FGameplayTagContainer();
		TestTrue(TEXT("Existing observer matches slot"), Watch.Active() == Expected);
		TestTrue(TEXT("Fresh observer matches slot"), Control.Active() == Expected);
		TestTrue(TEXT("Refusal history belongs to old session"), State->GetRefusalHistory(A.Tag).IsEmpty());
		TestEqual(TEXT("No synthetic start on restore"), Watch.Events->Starts, 2);
		TestEqual(TEXT("No replay to fresh observer"), Control.Events->Starts, 0);
		API::ResetQuestState(Game.World);
		TestTrue(TEXT("Reset removes all active tags"), Watch.Active().IsEmpty());
	}
	return !HasAnyErrors();
}

#endif
