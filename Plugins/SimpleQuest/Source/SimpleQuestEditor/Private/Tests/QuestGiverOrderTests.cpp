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

class FQuestGiveKeepsItsSession : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestGiveKeepsItsSession::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	const bool bCancelOther = Scenario == TEXT("CancelOtherPlacement");
	const bool bTwoPlacements = bCancelOther || Scenario == TEXT("ResetBetweenPlacements") || Scenario == TEXT("EndFirstPlacement");
	const bool bReset = Scenario.StartsWith(TEXT("Reset"));
	QuestTestFixtures::FCompileFixture Child(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture A(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture B(*(TEXT("/Temp/") + UniqueName()));
	AssignMissingPlacementIds(*Child.Graph);
	Child.Graph->SetQuestlineID(UniqueName());
	FQuestlineGraphCompiler Compiler;
	if (!StartFirst(*Child.Graph) || !Compiler.Compile(Child.Graph)) return false;
	const FGameplayTag Offered = StepTag(*Child.Graph, TEXT("First"));
	TArray<TPair<UQuestlineGraph*, FGameplayTag>> Placements;
	if (bTwoPlacements)
	{
		for (UQuestlineGraph* Parent : {A.Graph, B.Graph})
		{
			Parent->SetQuestlineID(UniqueName());
			auto& Root = *Parent->QuestlineEdGraph;
			auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(Root);
			Placement->NodeLabel = INVTEXT("Placement");
			Placement->LinkedGraph = Child.Graph;
			if (!Wire(EntryOf(Root), TEXT("Entered"), Placement, TEXT("Activate")) || !Compiler.Compile(Parent)) return false;
			Placements.Emplace(Parent, StepTag(*Parent, TEXT("Placement.First")));
		}
	}
	else Placements.Emplace(Child.Graph, Offered);

	const FQuestWorld Game;
	if (!Game.World) return false;
	AActor* Owner = Game.World->SpawnActor<AActor>();
	if (!Owner) return false;
	auto* Giver = NewObject<UQuestGiverComponent>(Owner);
	Giver->AddTagsToGive(FGameplayTagContainer(Offered));
	Owner->AddInstanceComponent(Giver);
	Giver->RegisterComponent();
	if (!Giver->HasBeenInitialized()) static_cast<UActorComponent*>(Giver)->InitializeComponent();
	if (!Owner->HasActorBegunPlay()) Owner->DispatchBeginPlay();
	Game.World->GetTimerManager().Tick(0.01f);

	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	const auto* WorldState = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	const auto* QuestState = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	if (Scenario == TEXT("Cancel") || Scenario == TEXT("CancelOnActivated"))
	{
		TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
		bool bCancelled = false;
		auto Cancel = [&]
		{
			bCancelled = WorldState->HasFact(FQuestTagComposer::ResolveStateFactTag(Offered, EQuestStateLeaf::PendingGiver));
			USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Offered);
		};
		if (Scenario == TEXT("CancelOnActivated"))
		{
			Observer->OnAvailability = Cancel;
			Giver->OnGiveAvailabilityChanged.AddDynamic(Observer.Get(), &UQuestEditingStartObserver::OnOffersChanged);
		}
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Child.Graph);
		Observer->OnAvailability = nullptr;
		Giver->OnGiveAvailabilityChanged.RemoveDynamic(Observer.Get(), &UQuestEditingStartObserver::OnOffersChanged);
		if (Scenario == TEXT("Cancel")) Cancel();
		TestTrue(TEXT("A pending offer existed when the designer cancelled it"), bCancelled);
		TestFalse(TEXT("No availability remains after cancellation"), Giver->IsQuestEnabled(Offered));
		FSimpleQuestSaveSnapshot Saved;
		if (!TestEqual(TEXT("Cancellation settled"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Saved),
			EQuestSnapshotCaptureResult::Captured)) return false;
		TestFalse(TEXT("Cancellation releases the last pending child in the captured root"),
			Saved.WorldFacts.Contains(FQuestTagComposer::ResolveStateFactTag(Child.Graph->GetIdentityTag(), EQuestStateLeaf::Live)));
		return !HasAnyErrors();
	}
	UQuestlineGraph* First = nullptr;
	TArray<TStrongObjectPtr<UQuestEditingStartObserver>> Listeners;
	for (const auto& [Graph, Tag] : Placements)
	{
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Graph);
		const auto Pending = FQuestTagComposer::ResolveStateFactTag(Tag, EQuestStateLeaf::PendingGiver);
		if (!TestTrue(TEXT("A registered giver leaves this exact placement waiting"), WorldState->HasFact(Pending))) return false;
		auto& Listener = Listeners.Emplace_GetRef(NewObject<UQuestEditingStartObserver>());
		Listener->FirstStart = [&, Graph]
		{
			if (First) return;
			First = Graph;
			if (bReset) USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
			else if (bCancelOther)
				USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Placements[Graph == A.Graph ? 1 : 0].Value);
			else if (bTwoPlacements) USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Graph);
		};
		Signals->SubscribeMessage(Pending, Listener.Get(), &UQuestEditingStartObserver::ObserveFactRemoved,
			FSignalRoutingDefaults::ExactOnly);
	}
	if (Scenario == TEXT("ReofferDuringDeactivation"))
	{
		if (!TestTrue(TEXT("The first offer reached the initialized giver"), Giver->IsQuestEnabled(Offered))) return false;
		Listeners[0]->FirstStart = [&] { USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, Offered); };
		USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Offered);
		TestTrue(TEXT("The callback created a new pending offer"),
			WorldState->HasFact(FQuestTagComposer::ResolveStateFactTag(Offered, EQuestStateLeaf::PendingGiver)));
		TestFalse(TEXT("The old removal cannot mark a new offer deactivated"),
			WorldState->HasFact(FQuestTagComposer::ResolveStateFactTag(Offered, EQuestStateLeaf::Deactivated)));
		return TestTrue(TEXT("The new offer stays enabled"), Giver->IsQuestEnabled(Offered));
	}
	FQuestObjectiveActivationParams Params;
	Params.Instigator = Owner;
	USimpleQuestBlueprintLibrary::GiveQuest(Game.World, Offered, Params);
	TestNotNull(TEXT("The public give triggered a canonical PendingGiver removal"), First);
	FSimpleQuestSaveSnapshot Snapshot;
	if (!TestEqual(TEXT("The world can be captured after the accepted request returns"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Snapshot), EQuestSnapshotCaptureResult::Captured)) return false;
	for (const auto& [Graph, Tag] : Placements)
	{
		const bool bExpected = !bReset && (!bTwoPlacements || (bCancelOther ? Graph == First : Graph != First));
		const UQuestObjective* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag);
		TestEqual(TEXT("Only an accepted current placement owns an objective"), Objective && Objective->GetOwningStepTag() == Tag, bExpected);
		TestEqual(TEXT("No superseded request writes a new Entry"), QuestState->GetEntryCount(Tag), bExpected ? 1 : 0);
		for (const EQuestStateLeaf Leaf : {EQuestStateLeaf::PendingGiver, EQuestStateLeaf::Live, EQuestStateLeaf::Started})
		{
			const int32 Expected = bExpected && Leaf != EQuestStateLeaf::PendingGiver ? 1 : 0;
			const FGameplayTag Fact = FQuestTagComposer::ResolveStateFactTag(Tag, Leaf);
			TestEqual(TEXT("The captured placement contains exactly the accepted lifecycle facts"), Snapshot.WorldFacts.FindRef(Fact), Expected);
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveKeepsItsSession_Cancel, FQuestGiveKeepsItsSession, "SimpleQuest.Runtime.GiveKeepsItsSession.Cancel", QuestCompilePublicationTests::Flags)
bool FQuestGiveKeepsItsSession_Cancel::RunTest(const FString&)
{
	return RunVariant(TEXT("Cancel"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveKeepsItsSession_CancelOnActivated, FQuestGiveKeepsItsSession, "SimpleQuest.Runtime.GiveKeepsItsSession.CancelOnActivated", QuestCompilePublicationTests::Flags)
bool FQuestGiveKeepsItsSession_CancelOnActivated::RunTest(const FString&)
{
	return RunVariant(TEXT("CancelOnActivated"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveKeepsItsSession_CancelOtherPlacement, FQuestGiveKeepsItsSession, "SimpleQuest.Runtime.GiveKeepsItsSession.CancelOtherPlacement", QuestCompilePublicationTests::Flags)
bool FQuestGiveKeepsItsSession_CancelOtherPlacement::RunTest(const FString&)
{
	return RunVariant(TEXT("CancelOtherPlacement"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveKeepsItsSession_EndFirstPlacement, FQuestGiveKeepsItsSession, "SimpleQuest.Runtime.GiveKeepsItsSession.EndFirstPlacement", QuestCompilePublicationTests::Flags)
bool FQuestGiveKeepsItsSession_EndFirstPlacement::RunTest(const FString&)
{
	return RunVariant(TEXT("EndFirstPlacement"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveKeepsItsSession_Ordinary, FQuestGiveKeepsItsSession, "SimpleQuest.Runtime.GiveKeepsItsSession.Ordinary", QuestCompilePublicationTests::Flags)
bool FQuestGiveKeepsItsSession_Ordinary::RunTest(const FString&)
{
	return RunVariant(TEXT("Ordinary"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveKeepsItsSession_ReofferDuringDeactivation, FQuestGiveKeepsItsSession, "SimpleQuest.Runtime.GiveKeepsItsSession.ReofferDuringDeactivation", QuestCompilePublicationTests::Flags)
bool FQuestGiveKeepsItsSession_ReofferDuringDeactivation::RunTest(const FString&)
{
	return RunVariant(TEXT("ReofferDuringDeactivation"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveKeepsItsSession_ResetBetweenPlacements, FQuestGiveKeepsItsSession, "SimpleQuest.Runtime.GiveKeepsItsSession.ResetBetweenPlacements", QuestCompilePublicationTests::Flags)
bool FQuestGiveKeepsItsSession_ResetBetweenPlacements::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetBetweenPlacements"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveKeepsItsSession_ResetFromPendingRemoval, FQuestGiveKeepsItsSession, "SimpleQuest.Runtime.GiveKeepsItsSession.ResetFromPendingRemoval", QuestCompilePublicationTests::Flags)
bool FQuestGiveKeepsItsSession_ResetFromPendingRemoval::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetFromPendingRemoval"));
}

class FQuestGiveAllKeepsItsSession : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestGiveAllKeepsItsSession::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	const bool bReset = Scenario == TEXT("ResetAndRestart");
	const bool bRestartRoot = Scenario == TEXT("RestartOneRoot");
	const bool bSave = Scenario == TEXT("CaptureAndSave");
	const bool bNested = Scenario == TEXT("CaptureDuringNestedDispatch");
	const auto Fixture = MakeShared<QuestTestFixtures::FCompileFixture>(*(TEXT("/Temp/") + UniqueName()));
	auto& Main = *Fixture;
	QuestTestFixtures::FCompileFixture Other(*(TEXT("/Temp/") + UniqueName()));
	Main.Graph->SetQuestlineID(UniqueName());
	TArray<UQuestlineNode_Step*> Steps;
	Main.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	AssignMissingPlacementIds(*Main.Graph);
	if (Steps.Num() != 2 || !StartFirst(*Main.Graph)
		|| !Wire(EntryOf(*Main.Graph->QuestlineEdGraph), TEXT("Entered"), Steps[1], TEXT("Activate"))) return false;
	const bool bEnabled = Scenario == TEXT("RestoreEnabledOffer");
	const bool bRestoreOffer = bEnabled || Scenario == TEXT("RestoreBlockedOffer");
	const auto Required = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	if (bRestoreOffer)
	{
		auto* Condition = AddNode<UQuestlineNode_PrerequisiteFactTag>(*Main.Graph->QuestlineEdGraph);
		Condition->FactTag = Required;
		if (!Wire(Condition, TEXT("Exit"), Steps[1], TEXT("Prerequisites"))) return false;
	}
	SetReplay(*Main.Graph, true);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Main.Graph)) return false;
	const FGameplayTag First = StepTag(*Main.Graph, TEXT("First"));
	const FGameplayTag Second = StepTag(*Main.Graph, TEXT("Second"));
	FGameplayTag Independent;
	if (bRestartRoot)
	{
		AssignMissingPlacementIds(*Other.Graph);
	Other.Graph->SetQuestlineID(UniqueName());
		if (!StartFirst(*Other.Graph) || !Compiler.Compile(Other.Graph)) return false;
		Independent = StepTag(*Other.Graph, TEXT("First"));
	}

	const auto SourceGame = MakeShared<FQuestWorld>();
	const FQuestWorld& Game = *SourceGame;
	FGameplayTagContainer Offered;
	Offered.AddTag(First);
	Offered.AddTag(Second);
	if (bRestartRoot) Offered.AddTag(Independent);
	const auto SpawnGiver = [&](const FQuestWorld& Target) -> UQuestGiverComponent*
	{
		AActor* NPC = Target.World ? Target.World->SpawnActor<AActor>() : nullptr;
		if (!NPC) return nullptr;
		auto* Component = NewObject<UQuestGiverComponent>(NPC);
		Component->AddTagsToGive(Offered);
		NPC->AddInstanceComponent(Component);
		Component->RegisterComponent();
		if (!Component->HasBeenInitialized()) static_cast<UActorComponent*>(Component)->InitializeComponent();
		if (!NPC->HasActorBegunPlay()) NPC->DispatchBeginPlay();
		Target.World->GetTimerManager().Tick(0.01f);
		return Component;
	};
	auto* Giver = SpawnGiver(Game);
	if (!TestNotNull(TEXT("An NPC exists in the quest world"), Giver)) return false;
	auto* Owner = Giver->GetOwner();
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Main.Graph);
	if (bRestartRoot) USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Other.Graph);
	if (bRestoreOffer)
	{
		FSimpleQuestSaveSnapshot Saved;
		if (!TestFalse(TEXT("The offer starts disabled"), Giver->GetEnabledQuests().HasTagExact(Second)) ||
			!TestEqual(TEXT("Pending offers support strict save"), USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Saved),
				EQuestSnapshotCaptureResult::Captured)) return false;
		if (bEnabled)
		{
			using API = USimpleQuestBlueprintLibrary;
			for (bool Direct : {false,true})
			for (int Registration : {0,1,2})
			{
				TUniquePtr<FQuestWorld> Fresh;
				if (Registration) Fresh = MakeUnique<FQuestWorld>();
				const FQuestWorld& Target = Fresh ? *Fresh : Game;
				auto* NPC = Registration == 0 ? Giver : Registration == 1 ? SpawnGiver(Target) : nullptr;
				if (!Registration && Giver->GetEnabledQuests().HasTagExact(First)) Giver->GiveAllQuests();
				TStrongObjectPtr<UQuestEditingStartObserver> Events(NewObject<UQuestEditingStartObserver>());
				if (NPC)
				{
					NPC->OnGiveAvailabilityChanged.AddDynamic(Events.Get(), &UQuestEditingStartObserver::OnOffersChanged);
					Events->OnAvailability = [&]
					{
						FString Reason;
						TestFalse(TEXT("No readiness during offer publication"), API::IsQuestRestoreComplete(Target.World, Reason));
					};
				}
				if (!RestoreChecked(*this, Target.World, Saved)) return false;
				if (!NPC) NPC = SpawnGiver(Target);
				if (!NPC) return false;
				if (Registration != 2)
				{
					NPC->OnGiveAvailabilityChanged.RemoveDynamic(Events.Get(), &UQuestEditingStartObserver::OnOffersChanged);
					TestEqual(TEXT("One change to the available set"), Events->OffersChanged, 1);
				}
				TestTrue(TEXT("First offer restored"), NPC->GetEnabledQuests().HasTagExact(First));
				TestTrue(TEXT("No old grants"), NPC->GetGivenQuests().IsEmpty());
				TestFalse(TEXT("No grant on load"), API::GetActiveObjectiveForTag(Target.World, First) != nullptr);
				if (Direct) NPC->GiveQuest(First); else NPC->GiveAllQuests();
				TestTrue(TEXT("Only the available quest was given"), NPC->GetGivenQuests() == FGameplayTagContainer(First));
				TestFalse(TEXT("Second remains blocked"), NPC->GetEnabledQuests().HasTagExact(Second));
				TestNotNull(TEXT("First actually started"), API::GetActiveObjectiveForTag(Target.World, First));
				const auto* State = Target.Instance->GetSubsystem<UQuestStateSubsystem>();
				TestEqual(TEXT("Exactly one activation"), State->GetEntryHistory(First).Num(), 1);
				TestTrue(TEXT("No blocked activation"), State->GetEntryHistory(Second).IsEmpty());
			}
			return !HasAnyErrors();
		}
		const FQuestWorld Next;
		auto* Restored = SpawnGiver(Next);
		if (!Restored) return false;
		USimpleQuestBlueprintLibrary::RestoreQuestState(Next.World, Saved);
		FString Why;
		if (!TestTrue(TEXT("Restored pending offers are ready"), USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(Next.World, Why))) return false;
		TestFalse(TEXT("The second offer still waits"), Restored->GetEnabledQuests().HasTagExact(Second));
		auto* Facts = Next.Instance->GetSubsystem<UWorldStateSubsystem>();
		Facts->AddFact(Required);
		TestTrue(TEXT("The first matching fact unlocks the restored offer"), Restored->GetEnabledQuests().HasTagExact(Second));
		// A status callback can tear down the very watch being reevaluated.
		auto* Registry = Next.Instance->GetSubsystem<UQuestStateSubsystem>();
		bool Cancelled = false;
		const auto Handle = Registry->OnAnyRegistryChanged.AddLambda([&]
		{
			if (Cancelled || Registry->GetQuestPrereqStatus(Second).bSatisfied) return;
			Cancelled = true;
			USimpleQuestBlueprintLibrary::DeactivateQuest(Next.World, Second);
		});
		Facts->RemoveFact(Required);
		Registry->OnAnyRegistryChanged.Remove(Handle);
		Facts->AddFact(Required);
		return TestTrue(TEXT("A removed offer cannot be revived by an old watch"), Cancelled && !Restored->GetEnabledQuests().HasTagExact(Second));
	}
	for (FGameplayTag Tag : Offered)
	{
		if (!TestTrue(TEXT("The registered NPC offers every quest before interaction"), Giver->GetEnabledQuests().HasTagExact(Tag))) return false;
	}

	const TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	if (Scenario == TEXT("Reoffer"))
	{
		Giver->OnGiveAvailabilityChanged.AddDynamic(Observer.Get(), &UQuestEditingStartObserver::OnOffersChanged);
		Observer->OnAvailability = [Giver, Offered] { Giver->AddTagsToGive(Offered); };
		Giver->SetQuestTagsToGive({});
		Giver->OnGiveAvailabilityChanged.RemoveDynamic(Observer.Get(), &UQuestEditingStartObserver::OnOffersChanged);
		TestEqual(TEXT("The reoffered quest retains its registered NPC"),
			USimpleQuestBlueprintLibrary::GetActiveGiversForTag(Game.World, First).Num(), 1);
	}
	Giver->OnQuestGiven.AddDynamic(Observer.Get(), &UQuestEditingStartObserver::OnQuestGiven);
	ON_SCOPE_EXIT { Giver->OnQuestGiven.RemoveDynamic(Observer.Get(), &UQuestEditingStartObserver::OnQuestGiven); };
	Observer->FirstStart = [&]
	{
		if (bReset) USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		else if (bRestartRoot) USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Main.Graph);
		if (bReset || bRestartRoot) USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Main.Graph);
	};

	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	const FGameplayTag GiveChannel = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.Given"));
	FDelegateHandle Listener;
	ON_SCOPE_EXIT { if (Listener.IsValid()) Signals->UnsubscribeMessage(GiveChannel, Listener); };
	const FString Slot = UniqueName();
	UObject* Save = nullptr;
	UFunction* RequestSave = nullptr;
	if (bSave)
	{
		auto* SaveClass = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveSubsystem"));
		Save = SaveClass ? Game.Instance->GetSubsystemBase(SaveClass) : nullptr;
		RequestSave = Save ? Save->FindFunction(TEXT("RequestSave")) : nullptr;
		if (!TestNotNull(TEXT("The game has a real QuickStart save entry point"), RequestSave)) return false;
	}
	int32 OfferedRequests = 0;
	if (bSave || bNested)
	{
		const auto CheckBusy = [&]
		{
			FSimpleQuestSaveSnapshot Partial;
			TestEqual(TEXT("A listener after the manager cannot capture an in-flight GiveAll"),
				USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Busy);
			TestEqual(TEXT("A busy snapshot is invalid for saving"), Partial.Version, FSimpleQuestSaveSnapshot::InvalidVersion);
		};
		Observer->OnGiveRequest = [&, CheckBusy](const FQuestGivenEvent& Event)
		{
			++OfferedRequests;
			CheckBusy();
			if (Event.GetQuestTag() != First) return;
			TestTrue(TEXT("This observer sees the first grant with the second still pending"), Game.IsActive(*Main.Graph, TEXT("First"))
				&& Giver->GetEnabledQuests().HasTagExact(Second));
			if (bNested)
			{
				Giver->GiveAllQuests();
				CheckBusy();
				return;
			}
			FStructOnScope Arguments(RequestSave);
			auto* SlotName = FindFProperty<FStrProperty>(RequestSave, TEXT("SlotName"));
			if (!TestNotNull(TEXT("The QuickStart action accepts a slot"), SlotName)) return;
			*SlotName->ContainerPtrToValuePtr<FString>(Arguments.GetStructMemory()) = Slot;
			Save->ProcessEvent(RequestSave, Arguments.GetStructMemory());
			TestFalse(TEXT("The save cannot be written between the accepted requests"), (UGameplayStatics::DoesSaveGameExist(Slot, 0) || UGameplayStatics::DoesSaveGameExist(Slot + TEXT(".v2"), 0)));
		};
		Listener = Signals->SubscribeMessage(GiveChannel, Observer.Get(), &UQuestEditingStartObserver::ObserveGiveRequest,
			FSignalRoutingDefaults::ExactOnly);
	}
	Giver->GiveAllQuests();
	if (bSave || bNested) TestEqual(TEXT("The public request listener saw both grants"), OfferedRequests, 2);
	TArray<FGameplayTag> ExpectedGives{First};
	if (bRestartRoot) ExpectedGives.Add(Independent);
	else if (!bReset) ExpectedGives.Add(Second);
	TArray<FGameplayTag> Given;
	for (const auto& [Tag, Instigator] : Observer->QuestGives)
	{
		Given.Add(Tag);
		TestTrue(TEXT("The public callback still knows which NPC gave each quest"), Instigator.Get() == Owner);
	}
	TestTrue(TEXT("The NPC delivers the accepted quests once in authored order"), Given == ExpectedGives);

	FSimpleQuestSaveSnapshot Snapshot;
	if (!TestEqual(TEXT("Capture is available after the interaction returns"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Snapshot), EQuestSnapshotCaptureResult::Captured)) return false;
	const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	for (FGameplayTag Tag : Offered)
	{
		if (bRestartRoot && Tag == First) continue;
		const bool bLive = !bReset && (Tag == Independent || !bRestartRoot);
		const UQuestObjective* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag);
		TestEqual(TEXT("Only an accepted current quest owns the exact objective"), Objective && Objective->GetOwningStepTag() == Tag, bLive);
		TestEqual(TEXT("A stale give does not record an Entry in the replacement run"), State->GetEntryCount(Tag), bLive ? 1 : 0);
		TestEqual(TEXT("The NPC still offers a quest which the old interaction did not consume"),
			Giver->GetEnabledQuests().HasTagExact(Tag), !bLive);
		for (const EQuestStateLeaf Leaf : {EQuestStateLeaf::PendingGiver, EQuestStateLeaf::Live, EQuestStateLeaf::Started})
		{
			const FGameplayTag Fact = FQuestTagComposer::ResolveStateFactTag(Tag, Leaf);
			const bool bExpectedFact = Leaf == EQuestStateLeaf::PendingGiver ? !bLive : bLive;
			TestEqual(TEXT("Captured state reflects just the accepted interaction"), Snapshot.WorldFacts.FindRef(Fact), bExpectedFact ? 1 : 0);
		}
	}
	if (bSave && !HasAnyErrors())
	{
		ADD_LATENT_AUTOMATION_COMMAND(FDelayedFunctionLatentCommand([this, SourceGame, Fixture, Slot, First, Second]
		{
			SourceGame->Instance->GetTimerManager().Tick(0.016f);
			const FString Versioned = Slot + TEXT(".v2");
			ON_SCOPE_EXIT { UGameplayStatics::DeleteGameInSlot(Versioned, 0); };
			TestFalse(TEXT("Old slot untouched"), UGameplayStatics::DoesSaveGameExist(Slot, 0));
			auto* SaveGame = UGameplayStatics::LoadGameFromSlot(Versioned, 0);
			const auto* Saved = SaveGame ? FindFProperty<FStructProperty>(SaveGame->GetClass(), TEXT("Snapshot")) : nullptr;
			if (!TestTrue(TEXT("A later tick writes a complete QuickStart save"), Saved && Saved->Struct == FSimpleQuestSaveSnapshot::StaticStruct())) return;
			const auto& SavedSnapshot = *Saved->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(SaveGame);
			if (!TestTrue(TEXT("The saved slot identifies the granted questline"), SavedSnapshot.ActiveGraphs.Contains(FSoftObjectPath(Fixture->Graph)))) return;
			const FQuestWorld Restored;
			if (!TestNotNull(TEXT("A fresh world can consume the save"), Restored.World)) return;
			if (!TestTrue(TEXT("The actual saved snapshot can be applied"),
				USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Restored.World, SavedSnapshot))) return;
			USimpleQuestBlueprintLibrary::RestoreQuestGraphs(Restored.World);
			for (FGameplayTag Tag : {First, Second})
			{
				const auto* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Restored.World, Tag);
				TestTrue(TEXT("Both granted objectives are restored on their original steps"), Objective && Objective->GetOwningStepTag() == Tag);
			}
		}, 0.3f));
	}
	return !HasAnyErrors();
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveAllKeepsItsSession_AuthoredOrder, FQuestGiveAllKeepsItsSession, "SimpleQuest.Runtime.GiveAllKeepsItsSession.AuthoredOrder", QuestCompilePublicationTests::Flags)
bool FQuestGiveAllKeepsItsSession_AuthoredOrder::RunTest(const FString&)
{
	return RunVariant(TEXT("AuthoredOrder"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveAllKeepsItsSession_CaptureAndSave, FQuestGiveAllKeepsItsSession, "SimpleQuest.Runtime.GiveAllKeepsItsSession.CaptureAndSave", QuestCompilePublicationTests::Flags)
bool FQuestGiveAllKeepsItsSession_CaptureAndSave::RunTest(const FString&)
{
	return RunVariant(TEXT("CaptureAndSave"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveAllKeepsItsSession_CaptureDuringNestedDispatch, FQuestGiveAllKeepsItsSession, "SimpleQuest.Runtime.GiveAllKeepsItsSession.CaptureDuringNestedDispatch", QuestCompilePublicationTests::Flags)
bool FQuestGiveAllKeepsItsSession_CaptureDuringNestedDispatch::RunTest(const FString&)
{
	return RunVariant(TEXT("CaptureDuringNestedDispatch"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveAllKeepsItsSession_Reoffer, FQuestGiveAllKeepsItsSession, "SimpleQuest.Runtime.GiveAllKeepsItsSession.Reoffer", QuestCompilePublicationTests::Flags)
bool FQuestGiveAllKeepsItsSession_Reoffer::RunTest(const FString&)
{
	return RunVariant(TEXT("Reoffer"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveAllKeepsItsSession_ResetAndRestart, FQuestGiveAllKeepsItsSession, "SimpleQuest.Runtime.GiveAllKeepsItsSession.ResetAndRestart", QuestCompilePublicationTests::Flags)
bool FQuestGiveAllKeepsItsSession_ResetAndRestart::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetAndRestart"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveAllKeepsItsSession_RestartOneRoot, FQuestGiveAllKeepsItsSession, "SimpleQuest.Runtime.GiveAllKeepsItsSession.RestartOneRoot", QuestCompilePublicationTests::Flags)
bool FQuestGiveAllKeepsItsSession_RestartOneRoot::RunTest(const FString&)
{
	return RunVariant(TEXT("RestartOneRoot"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveAllKeepsItsSession_RestoreBlockedOffer, FQuestGiveAllKeepsItsSession, "SimpleQuest.Runtime.GiveAllKeepsItsSession.RestoreBlockedOffer", QuestCompilePublicationTests::Flags)
bool FQuestGiveAllKeepsItsSession_RestoreBlockedOffer::RunTest(const FString&)
{
	return RunVariant(TEXT("RestoreBlockedOffer"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveAllKeepsItsSession_RestoreEnabledOffer, FQuestGiveAllKeepsItsSession, "SimpleQuest.Runtime.GiveAllKeepsItsSession.RestoreEnabledOffer", QuestCompilePublicationTests::Flags)
bool FQuestGiveAllKeepsItsSession_RestoreEnabledOffer::RunTest(const FString&)
{
	return RunVariant(TEXT("RestoreEnabledOffer"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestEarlyGiverTest, "SimpleQuest.Ownership.OfferAdmission", QuestCompilePublicationTests::Flags)
bool FQuestEarlyGiverTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	auto* First = StartFirst(*Graph.Source.Graph);
	if (!First) return false;
	const auto Required = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Condition = AddNode<UQuestlineNode_PrerequisiteFactTag>(*Graph.Source.Graph->QuestlineEdGraph);
	Condition->FactTag = Required;
	if (!Wire(Condition, TEXT("Exit"), First, TEXT("Prerequisites"))) return false;
	First->ObjectiveClass = UCountingQuestObjective::StaticClass();
	AssignMissingPlacementIds(*Graph.Source.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Graph.Source.Graph)) return false;
	const auto Tag = StepTag(*Graph.Source.Graph, TEXT("First"));
	const FQuestWorld Game;
	// T08. Existing subclasses assign the protected container between serialized edits.
	{
		auto* Legacy = NewObject<UQuestLegacyOfferProbe>(Game.World->SpawnActor<AActor>());
		const auto Other = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.QuestTrigger"));
		FGameplayTagContainer Offers(Tag);
		Offers.AddTag(Other);
		Legacy->AddTagsToGive(Offers);
		Offers.RemoveTag(Other);
		Offers.AddTag(Required);
		Legacy->Assign(Offers);
		USimpleCoreObserverComponent* Cleanup = Legacy;
		TestEqual(TEXT("Remove only the requested legacy offer"), Cleanup->RemoveTags({Tag}), 1);
		TestEqual(TEXT("Cleanup preserves current offers in order"), Legacy->GetOfferOrder(), TArray<FGameplayTag>{Required});
	}
	AActor* NPC = Game.World->SpawnActor<AActor>();
	auto* Giver = NewObject<UQuestGiverComponent>(NPC);
	Giver->AddTagsToGive(FGameplayTagContainer(Tag));
	NPC->AddInstanceComponent(Giver);
	Giver->RegisterComponent();
	if (!Giver->HasBeenInitialized()) static_cast<UActorComponent*>(Giver)->InitializeComponent();
	if (!NPC->HasActorBegunPlay()) NPC->DispatchBeginPlay();
	Game.World->GetTimerManager().Tick(0.01f);
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	const auto Pending = FQuestTagComposer::ResolveStateFactTag(Tag, EQuestStateLeaf::PendingGiver);
	TStrongObjectPtr<UQuestEditingStartObserver> Early(NewObject<UQuestEditingStartObserver>());
	bool Asked = false;
	Early->FirstStart = [&] { Asked = true; Giver->GiveAllQuests(); };
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Pending, Early.Get(),
		&UQuestEditingStartObserver::ObserveFact, FSignalRoutingDefaults::ExactOnly);
	API::StartQuestline(Game.World, Graph.Source.Graph);
	TestTrue(TEXT("NPC attempted acceptance during offer notification"), Asked);
	Facts->AddFact(Required);
	TestTrue(TEXT("Prerequisite only enables the existing offer"), Facts->HasFact(Pending));
	TestNull(TEXT("The early attempt did not reserve delivery"), API::GetActiveObjectiveForTag(Game.World, Tag));
	Giver->GiveAllQuests();
	TestNotNull(TEXT("A new player request accepts it"), API::GetActiveObjectiveForTag(Game.World, Tag));
	API::ResetQuestState(Game.World);
	API::StartQuestline(Game.World, Graph.Source.Graph);
	Facts->AddFact(Required);
	FQuestObjectiveActivationParams PlayerRequest;
	PlayerRequest.Instigator = Game.World->SpawnActor<AActor>();
	Giver->GiveQuest(Tag, PlayerRequest);
	const auto* Live = API::GetActiveObjectiveForTag(Game.World, Tag);
	TestTrue(TEXT("The giver owns the acknowledgement even with an explicit player instigator"), Giver->GetGivenQuests().HasTagExact(Tag));
	const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	TestTrue(TEXT("History remembers the actual giver and the player independently"), State->GetLastGiverActor(Tag) == NPC &&
		State->GetLastInstigatorActor(Tag) == PlayerRequest.Instigator.Get());
	const auto* Step = Live ? Live->GetTypedOuter<UQuestStep>() : nullptr;
	TestTrue(TEXT("The original instigator is still the player"), Step &&
		Step->GetReceivedRuntimeContext().IncomingParams.Instigator == PlayerRequest.Instigator);
	Facts->RemoveFact(Required);
	TestTrue(TEXT("Removing the offer condition does not revoke accepted work"), Live && Live == API::GetActiveObjectiveForTag(Game.World, Tag));
	FSimpleQuestSaveSnapshot Accepted;
	if (API::TryCaptureWithoutAdvancing(Game.World, Accepted) != EQuestSnapshotCaptureResult::Captured) return false;
	if (!RestoreChecked(*this, Game.World, Accepted)) return false;
	TestNotNull(TEXT("An accepted objective survives without the offer condition"), API::GetActiveObjectiveForTag(Game.World, Tag));
	return !HasAnyErrors();
}

#endif
