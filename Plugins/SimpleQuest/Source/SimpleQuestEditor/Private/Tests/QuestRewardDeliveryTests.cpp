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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestLinkedRewardVersions, "SimpleQuest.Compile.LinkedRewardVersions",
	QuestCompilePublicationTests::Flags)
bool FQuestLinkedRewardVersions::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Child(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture First(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Second(*(TEXT("/Temp/") + UniqueName()));
	Child.Graph->SetQuestlineID(UniqueName());
	First.Graph->SetQuestlineID(UniqueName());
	Second.Graph->SetQuestlineID(UniqueName());
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Child.Graph->QuestlineEdGraph);
	Exit->OutcomeTag = Solved;
	if (!TestTrue(TEXT("The child has a reachable Solved exit"), Wire(StartFirst(*Child.Graph), TEXT("Any Outcome"), Exit, TEXT("Outcome")))) return false;
	const FGuid Reward = AddXP(*Child.Graph, Solved, 5);
	FQuestlineGraphCompiler Compiler;
	for (UQuestlineGraph* Parent : {First.Graph, Second.Graph})
	{
		auto& Root = *Parent->QuestlineEdGraph;
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(Root);
		Placement->NodeLabel = FText::FromString(TEXT("Placement"));
		Placement->LinkedGraph = Child.Graph;
		Placement->RebuildOutcomePinsFromLinkedGraph();
		if (!TestTrue(TEXT("Publish the parent's embedded child with the current reward"),
			Wire(EntryOf(Root), TEXT("Entered"), Placement, TEXT("Activate")) && Compiler.Compile(Parent))) return false;
		auto* AuthoredReward = Child.Graph->QuestlineRewards.FindChecked(Solved).Rewards[0].Get();
		FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(AuthoredReward, 10);
	}

	for (bool bRegisterFirstLast : {false, true})
	{
		const FQuestWorld Game;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *Observer, Reward);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, bRegisterFirstLast ? Second.Graph : First.Graph);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, bRegisterFirstLast ? First.Graph : Second.Graph);
		auto AdvertisedXP = [&](const UQuestlineGraph& Parent)
		{
			const auto Previews = USimpleQuestBlueprintLibrary::GetAdvertisedRewards(Game.World, StepTag(Parent, TEXT("Placement")), nullptr);
			const FQuestRewardPreviewList* List = Previews.Find(Solved);
			const auto* XP = List && List->Previews.Num() == 1 ? List->Previews[0].PreviewData.GetPtr<FQuestRewardAmount>() : nullptr;
			return XP ? XP->Amount : INDEX_NONE;
		};
		TestEqual(TEXT("First parent advertises the earlier reward"), AdvertisedXP(*First.Graph), 5);
		TestEqual(TEXT("Second parent advertises the later reward"), AdvertisedXP(*Second.Graph), 10);
		TestTrue(TEXT("The earlier child completes"), Complete(Game, *First.Graph, TEXT("Placement.First"), Solved));
		TestTrue(TEXT("The later child completes"), Complete(Game, *Second.Graph, TEXT("Placement.First"), Solved));
		TestTrue(TEXT("Each completion grants exactly its own version, independent of registration order"),
			Observer->Grants == 2 && Observer->Amounts == TArray<int32>{5, 10});
	}
	return true;
}

class FQuestCompileRewardOnceThroughGate : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestCompileRewardOnceThroughGate::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto* Root = Fixture.Graph->QuestlineEdGraph.Get();
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Step = StartFirst(*Fixture.Graph);
	if (!Step) return false;
	Step->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	Step->RefreshOutcomePins();

	auto* TestFact = AddNode<UQuestlineNode_PrerequisiteFactTag>(*Root);
	TestFact->FactTag = Solved;
	auto* Gate = AddNode<UQuestlineNode_PrereqGate>(*Root);
	for (auto* From : {static_cast<UEdGraphNode*>(Step), static_cast<UEdGraphNode*>(Gate)})
	{
		auto* Exit = AddNode<UQuestlineNode_Exit>(*Root);
		Exit->OutcomeTag = Solved;
		if (!Wire(From, From == Step ? TEXT("Any Outcome") : TEXT("Forward"), Exit, TEXT("Outcome"))) return false;
	}
	if (!TestTrue(TEXT("The Gate receives the named output and checks a separate condition"),
		Wire(Step, Solved.GetTagName(), Gate, TEXT("Enter"))
		&& Wire(TestFact, TEXT("Exit"), Gate, TEXT("Prerequisites")))) return false;

	const FGuid Reward = AddXP(*Fixture.Graph, Solved, 5);
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile direct and conditional routes to a single completion"), Compiler.Compile(Fixture.Graph))) return false;

	const FQuestWorld Game;
	TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
	ObserveXP(Game, *Observer, Reward);
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	if (!Facts || !State) return false;
	if (Scenario == TEXT("Immediate")) Facts->AddFact(Solved);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
	if (!Complete(Game, *Fixture.Graph, TEXT("First"), Solved)) return false;
	if (Scenario == TEXT("Deferred")) Facts->AddFact(Solved);
	const auto RootTag = Fixture.Graph->GetIdentityTag();
	const bool bRewardOnce = TestEqual(TEXT("Both routes award XP once"), Observer->Grants, 1);
	const bool bResolveOnce = TestEqual(TEXT("Both routes record one completion"), State->GetResolutionCount(RootTag), 1);

	USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, StepTag(*Fixture.Graph, TEXT("First")));
	if (!Complete(Game, *Fixture.Graph, TEXT("First"), Solved)) return false;
	return TestEqual(TEXT("A second independent completion still earns its reward"), Observer->Grants, 2)
		&& TestEqual(TEXT("Independent completions are distinct even in one frame"), State->GetResolutionCount(RootTag), 2)
		&& bRewardOnce && bResolveOnce;
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCompileRewardOnceThroughGate_Deferred, FQuestCompileRewardOnceThroughGate, "SimpleQuest.Compile.RewardsOnceThroughGate.Deferred", QuestCompilePublicationTests::Flags)
bool FQuestCompileRewardOnceThroughGate_Deferred::RunTest(const FString&)
{
	return RunVariant(TEXT("Deferred"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCompileRewardOnceThroughGate_Immediate, FQuestCompileRewardOnceThroughGate, "SimpleQuest.Compile.RewardsOnceThroughGate.Immediate", QuestCompilePublicationTests::Flags)
bool FQuestCompileRewardOnceThroughGate_Immediate::RunTest(const FString&)
{
	return RunVariant(TEXT("Immediate"));
}

class FQuestDirectRewardStopsForward : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestDirectRewardStopsForward::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	UEdGraph& Graph = *Fixture.Graph->QuestlineEdGraph;
	TArray<UQuestlineNode_Step*> Steps;
	Graph.GetNodesOfClass(Steps);
	auto* First = StartFirst(*Fixture.Graph);
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const bool bOnRecord = Scenario.EndsWith(TEXT("OnRootRecord"));
	const bool bOnRootEnded = bOnRecord || Scenario.EndsWith(TEXT("OnRootEnded"));
	const bool bReset = Scenario.StartsWith(TEXT("Reset"));
	const bool bTwoRewards = Scenario.EndsWith(TEXT("SecondGrant")) || Scenario == TEXT("ResetBetweenGrants");
	const bool bBlockSecond = bTwoRewards && Scenario != TEXT("AllowedSecondGrant");
	const FString FactName = TEXT("SimpleQuest.Automation.") + UniqueName();
	FGameplayTag BlockingFact;
	const FScopedFixtureGameplayTags FactTags(TEXT("SimpleQuest"), TEXT("SimpleQuest"), {{BlockingFact, *FactName}});
	FGuid RewardID;
	FGuid SecondID;
	if (bOnRootEnded)
	{
		auto* Exit = AddNode<UQuestlineNode_Exit>(Graph);
		Exit->OutcomeTag = Solved;
		if (!Wire(First, TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return false;
		RewardID = AddXP(*Fixture.Graph, Solved, 25);
	}
	else
	{
		auto* Grant = AddNode<UQuestlineNode_Reward>(Graph);
		if (!Wire(First, TEXT("Any Outcome"), Grant, TEXT("Enter")) || !Wire(Grant, TEXT("Forward"), Steps[1], TEXT("Activate"))) return false;
		auto* Reward = NewObject<UXPReward>(Grant);
		Reward->RewardGuid = FGuid::NewGuid();
		RewardID = Reward->RewardGuid;
		FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(Reward, 25);
		Grant->Rewards.Add(Reward);
		if (bTwoRewards)
		{
			auto* SecondReward = NewObject<UXPReward>(Grant);
			SecondID = SecondReward->RewardGuid = FGuid::NewGuid();
			FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(SecondReward, 100);
			auto* Condition = NewObject<URequireFactModifier>(SecondReward);
			const auto* FactField = FindFProperty<FStructProperty>(Condition->GetClass(), TEXT("RequiredFact"));
			*FactField->ContainerPtrToValuePtr<FGameplayTag>(Condition) = BlockingFact;
			FindFProperty<FBoolProperty>(Condition->GetClass(), TEXT("bRequireAbsent"))->SetPropertyValue_InContainer(Condition, true);
			AppendModifier(*SecondReward, *Condition);
			Grant->Rewards.Add(SecondReward);
		}
	}
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;
	const FQuestWorld Game;
	if (!Game.World) return false;
	AActor* Actor = Game.World->SpawnActor<AActor>();
	if (!Actor) return false;
	auto* Receiver = NewObject<UQuestRewardRecipientComponent>(Actor);
	Receiver->ReactsToRewardTypes.Add(FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Reward.Experience")));
	TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
	TStrongObjectPtr<UQuestCompileRewardObserver> SecondGrant(NewObject<UQuestCompileRewardObserver>());
	if (bTwoRewards) ObserveXP(Game, *SecondGrant, SecondID);
	if (bBlockSecond) Game.Instance->GetSubsystem<UWorldStateSubsystem>()->AddFact(BlockingFact);
	Observer->ExpectedReward = RewardID;
	Receiver->OnRewardGranted.AddDynamic(Observer.Get(), &UQuestCompileRewardObserver::OnRecipientGrant);
	Actor->AddInstanceComponent(Receiver);
	Receiver->RegisterComponent();
	if (!Actor->HasActorBegunPlay()) Actor->DispatchBeginPlay();
	const auto Stop = [&]
	{
		if (bReset) USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		else USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Fixture.Graph);
	};
	const FGameplayTag Root = Fixture.Graph->GetIdentityTag();
	TStrongObjectPtr<UQuestEditingStartObserver> RootEnded(NewObject<UQuestEditingStartObserver>());
	if (bOnRootEnded)
	{
		RootEnded->FirstStart = Stop;
		auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
		if (bOnRecord)
			Signals->SubscribeMessage(Root, RootEnded.Get(), &UQuestEditingStartObserver::ObserveResolution, FSignalRoutingDefaults::ExactOnly);
		else
			Signals->SubscribeMessage(Root, RootEnded.Get(), &UQuestEditingStartObserver::ObserveEnded, FSignalRoutingDefaults::ExactOnly);
	}
	else if (bReset || Scenario == TEXT("EndOnGrant")) Observer->FirstGrant = Stop;
	const FGameplayTag Second = StepTag(*Fixture.Graph, TEXT("Second"));
	TStrongObjectPtr<UQuestEditingStartObserver> Successor(NewObject<UQuestEditingStartObserver>());
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Second, Successor.Get(),
		&UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
	if (!Complete(Game, *Fixture.Graph, TEXT("First"), Solved, bTwoRewards ? Actor : nullptr)) return false;
	const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	if (bOnRootEnded)
	{
		const int32 Expected = bReset ? 0 : 1;
		return TestEqual(TEXT("A root reward belongs to the session accepting its completion"), Observer->Grants, Expected)
			&& TestEqual(TEXT("End keeps root history and Reset clears it"), State->GetResolutionCount(Root), Expected);
	}
	if (bTwoRewards && !TestEqual(TEXT("The second grant uses only the active session's world state"), SecondGrant->Grants, bBlockSecond ? 0 : 1)) return false;
	const bool bNormal = Scenario == TEXT("Normal") || (bTwoRewards && !bReset);
	return TestEqual(TEXT("The recipient receives the original grant exactly once"), Observer->Amounts, TArray<int32>{25})
		&& TestTrue(TEXT("Only a current run continues from Grant Rewards to the next Step"), Successor->Starts == (bNormal ? 1 : 0)
			&& State->GetEntryCount(Second) == (bNormal ? 1 : 0) && Game.IsActive(*Fixture.Graph, TEXT("Second")) == bNormal);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_AllowedSecondGrant, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.AllowedSecondGrant", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_AllowedSecondGrant::RunTest(const FString&)
{
	return RunVariant(TEXT("AllowedSecondGrant"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_BlockedSecondGrant, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.BlockedSecondGrant", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_BlockedSecondGrant::RunTest(const FString&)
{
	return RunVariant(TEXT("BlockedSecondGrant"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_EndOnGrant, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.EndOnGrant", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_EndOnGrant::RunTest(const FString&)
{
	return RunVariant(TEXT("EndOnGrant"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_EndOnRootEnded, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.EndOnRootEnded", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_EndOnRootEnded::RunTest(const FString&)
{
	return RunVariant(TEXT("EndOnRootEnded"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_EndOnRootRecord, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.EndOnRootRecord", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_EndOnRootRecord::RunTest(const FString&)
{
	return RunVariant(TEXT("EndOnRootRecord"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_Normal, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.Normal", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_Normal::RunTest(const FString&)
{
	return RunVariant(TEXT("Normal"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_ResetBetweenGrants, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.ResetBetweenGrants", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_ResetBetweenGrants::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetBetweenGrants"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_ResetOnGrant, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.ResetOnGrant", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_ResetOnGrant::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetOnGrant"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_ResetOnRootEnded, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.ResetOnRootEnded", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_ResetOnRootEnded::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetOnRootEnded"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_ResetOnRootRecord, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.ResetOnRootRecord", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_ResetOnRootRecord::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetOnRootRecord"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestGrantContractTest, "SimpleQuest.Ownership.RewardDelivery", QuestCompilePublicationTests::Flags)
bool FQuestGrantContractTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	enum class ECase { Apply, Last, None, Two, Reject, Partial, ResetAfter, Broadcast, MissingType, OptionalMissingType, Empty, ResetOnFailure };
	const auto XP = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Reward.Experience"));
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	FGameplayTag Subtype;
	const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"),
		{{Subtype, TEXT("SimpleQuest.Reward.Experience.AutomationChild")}});
	for (bool Final : {false, true})
	for (auto Mode : {ECase::Apply, ECase::Last, ECase::None, ECase::Two, ECase::Reject, ECase::Partial, ECase::ResetAfter, ECase::Broadcast, ECase::MissingType, ECase::OptionalMissingType, ECase::Empty, ECase::ResetOnFailure})
	{
		const bool MissingType = Mode == ECase::MissingType || Mode == ECase::ResetOnFailure;
		const bool Invalid = MissingType || Mode == ECase::OptionalMissingType;
		if (Final && (Invalid || Mode == ECase::Empty)) continue;
		QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
		Fixture.Graph->SetQuestlineID(UniqueName());
		UEdGraph& Graph = *Fixture.Graph->QuestlineEdGraph;
		auto* First = StartFirst(*Fixture.Graph);
		const bool Required = Mode != ECase::Broadcast && Mode != ECase::OptionalMissingType;
		if (Final)
		{
			auto* Exit = AddNode<UQuestlineNode_Exit>(Graph);
			Exit->OutcomeTag = Solved;
			if (!Wire(First, TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return false;
			AddXP(*Fixture.Graph, Solved, 10);
			if (Mode == ECase::Partial) AddXP(*Fixture.Graph, Solved, 10);
			for (auto& Reward : Fixture.Graph->QuestlineRewards.FindChecked(Solved).Rewards) Reward->bRequiresApplication = Required;
		}
		else
		{
			TArray<UQuestlineNode_Step*> Steps;
			Graph.GetNodesOfClass(Steps);
			auto* Grant = AddNode<UQuestlineNode_Reward>(Graph);
			if (!Wire(First, TEXT("Any Outcome"), Grant, TEXT("Enter")) || !Wire(Grant, TEXT("Forward"), Steps[1], TEXT("Activate"))) return false;
			for (int32 I = 0; I < (Mode == ECase::Partial ? 2 : 1); ++I)
			{
				UXPReward* Reward = Invalid ? NewObject<UQuestUnroutableReward>(Grant) : NewObject<UXPReward>(Grant);
				Reward->RewardGuid = FGuid::NewGuid();
				Reward->bRequiresApplication = Required;
				FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(Reward, Mode == ECase::Empty ? 0 : 10);
				Grant->Rewards.Add(Reward);
			}
		}
		FQuestlineGraphCompiler Compiler;
		if (!Compiler.Compile(Fixture.Graph)) return false;
		const FQuestWorld Game;
		auto* Actor = Game.World->SpawnActor<AActor>();
		auto* Other = Game.World->SpawnActor<AActor>();
		const auto Attach = [&](AActor* Owner, bool Apply, FGameplayTag Tag)
		{
			auto* Component = NewObject<UQuestInventoryProbe>(Owner);
			Component->ReactsToRewardTypes.Add(Tag);
			Component->bAppliesRewards = Apply;
			Component->OnRewardGranted.AddDynamic(Component, &UQuestInventoryProbe::Notify);
			Owner->AddInstanceComponent(Component);
			Component->RegisterComponent();
			return Component;
		};
		auto* One = Attach(Actor, Mode != ECase::None && Mode != ECase::Last, XP);
		auto* Hud = Attach(Actor, false, XP.RequestDirectParent());
		auto* Two = Attach(Actor, Mode == ECase::Two || Mode == ECase::Last, XP);
		// T06. A child subscription cannot consume a parent grant the bus will not deliver.
		if (Mode == ECase::Apply || Mode == ECase::None)
		{
			auto* Child = Attach(Actor, true, Subtype);
			Child->ReactsToRewardTypes.FindChecked(Subtype).Routing = ESignalRoutingMode::Ancestors;
		}
		auto* Foreign = Attach(Other, true, XP);
		if (!Actor->HasActorBegunPlay()) Actor->DispatchBeginPlay();
		if (!Other->HasActorBegunPlay()) Other->DispatchBeginPlay();
		One->RejectAt = Mode == ECase::Reject ? 1 : Mode == ECase::Partial ? 2 : 0;
		auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
		Manager->OnRewardFailed.AddDynamic(One, &UQuestInventoryProbe::Failed);
		if (Mode == ECase::ResetOnFailure)
		{
			One->AfterFailure = [&]
			{
				API::ResetQuestState(Game.World);
				API::StartQuestline(Game.World, Fixture.Graph);
			};
		}
		One->AfterApply = [&]
		{
			FSimpleQuestSaveSnapshot Partial;
			TestEqual(TEXT("During inventory application"), API::TryCaptureWithoutAdvancing(Game.World, Partial), EQuestSnapshotCaptureResult::Busy);
			if (Mode == ECase::ResetAfter) API::ResetQuestState(Game.World);
		};
		API::StartQuestline(Game.World, Fixture.Graph);
		if (!Complete(Game, *Fixture.Graph, TEXT("First"), Solved, Actor)) return false;
		const bool Reset = Mode == ECase::ResetAfter;
		const bool Failure = MissingType || Mode == ECase::None || Mode == ECase::Two || Mode == ECase::Reject || Mode == ECase::Partial;
		const int32 Paid = (!Failure || Mode == ECase::Partial) && !Invalid && Mode != ECase::Empty ? 1 : 0;
		const int32 Notified = Reset ? 0 : Paid;
		TestEqual(TEXT("One committed effect per accepted item"), One->Balance + Two->Balance, Required ? 10 * Paid : 0);
		TestEqual(TEXT("HUD listens via parent"), Hud->Grants, Notified);
		TestEqual(TEXT("Two distinct exact listeners"), One->Grants + Two->Grants, 2 * Notified);
		TestEqual(TEXT("Foreign actor sees nothing"), Foreign->Balance + Foreign->Grants, 0);
		if (Mode == ECase::ResetOnFailure)
			TestTrue(TEXT("Failure handler starts a fresh run, unreachable by the retired reward"), Game.IsActive(*Fixture.Graph, TEXT("First")));
		TestEqual(TEXT("Exactly one explicit failure"), One->Failures.Num(), Failure ? 1 : 0);
		if (Failure && One->Failures.Num()) TestEqual(TEXT("Failure reason"), One->Failures[0],
			MissingType ? EQuestGrantResult::InvalidRewardType :
			Mode == ECase::None ? EQuestGrantResult::MissingHandler : Mode == ECase::Two ? EQuestGrantResult::MultipleHandlers : EQuestGrantResult::Rejected);
		if (Final)
			TestEqual(TEXT("Terminal record remains committed unless reset"), Game.Instance->GetSubsystem<UQuestStateSubsystem>()->GetResolutionCount(Fixture.Graph->GetIdentityTag()), Reset ? 0 : 1);
		else
			TestEqual(TEXT("Required failure stops Forward"), Game.IsActive(*Fixture.Graph, TEXT("Second")), !Failure && !Reset);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestEffectIsolationTest, "SimpleQuest.Ownership.EffectIsolation", QuestCompilePublicationTests::Flags)
bool FQuestEffectIsolationTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FQuestWorld Game;
	TStrongObjectPtr<UQuestCompileNestedReward> Reward(NewObject<UQuestCompileNestedReward>());
	Reward->RewardGuid = FGuid::NewGuid();
	const FGameplayTag Type = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Reward.Experience"));
	const auto AddReceiver = [&](UQuestCompileRewardObserver& Sink) -> AActor*
	{
		auto* Actor = Game.World->SpawnActor<AActor>();
		if (!Actor) return nullptr;
		auto* Component = NewObject<UQuestRewardRecipientComponent>(Actor);
		Sink.ExpectedReward = Reward->RewardGuid;
		Component->ReactsToRewardTypes.Add(Type);
		Component->OnRewardGranted.AddDynamic(&Sink, &UQuestCompileRewardObserver::OnRecipientGrant);
		Actor->AddInstanceComponent(Component);
		Component->RegisterComponent();
		if (!Actor->HasActorBegunPlay()) Actor->DispatchBeginPlay();
		return Actor;
	};
	TStrongObjectPtr<UQuestCompileRewardObserver> First(NewObject<UQuestCompileRewardObserver>());
	TStrongObjectPtr<UQuestCompileRewardObserver> Second(NewObject<UQuestCompileRewardObserver>());
	FQuestRewardActivationContext Outer, Inner;
	Reward->DispatchTryGrantReward(Outer);
	Reward->DispatchTryGrantReward(Inner);
	TestEqual(TEXT("Two unread batches survive before consumption"), Reward->TakePendingGrants().Num(), 2);
	TestTrue(TEXT("Taking consumes grants"), Reward->TakePendingGrants().IsEmpty());
	Outer.Instigator = AddReceiver(*First);
	Inner.Instigator = AddReceiver(*Second);
	if (!Outer.Instigator.IsValid() || !Inner.Instigator.IsValid()) return false;
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	Reward->AfterEmission = [&]
	{
		FSimpleQuestSaveSnapshot Partial;
		TestEqual(TEXT("No partial effect snapshot"), USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Partial),
			EQuestSnapshotCaptureResult::Busy);
		UQuestRewardNode::GrantRewardSet({Reward.Get()}, Inner, Signals);
	};
	UQuestRewardNode::GrantRewardSet({Reward.Get()}, Outer, Signals);
	TestEqual(TEXT("Outer actor received only the outer effect"), First->Amounts, TArray<int32>{7});
	TestEqual(TEXT("Inner actor received only the inner effect"), Second->Amounts, TArray<int32>{7});
	const auto BeforeEcho = First->Grants;
	FQuestRewardContext Echo;
	Echo.RewardGuid = Reward->RewardGuid;
	Echo.RewardType = Type;
	Echo.Recipient = Outer.Instigator;
	Signals->PublishMessage(Type, FQuestRewardGrantedEvent(Echo));
	TestEqual(TEXT("An external publisher notifies a matching recipient once"), First->Grants, BeforeEcho + 1);
	TestEqual(TEXT("A public event cannot apply an effect"), First->Amounts, TArray<int32>{7});
	TestEqual(TEXT("A targeted event does not reach a different recipient"), Second->Grants, 1);
	return !HasAnyErrors();
}

#endif
