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
#include "Tests/QuestEditingTestNode.h"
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

namespace QuestCompilePublicationTests
{
	using namespace QuestTestFixtures;
	inline constexpr auto Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObserverRemovedDuringReplay, "SimpleCore.Signal.Observer.RemoveDuringRegistration", QuestCompilePublicationTests::Flags)
bool FQuestObserverRemovedDuringReplay::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FQuestWorld Game;
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	auto* Component = NewObject<USimpleCoreObserverComponent>(Game.World->SpawnActor<AActor>());
	TStrongObjectPtr<UQuestEditingStartObserver> Watch(NewObject<UQuestEditingStartObserver>());
	const FGameplayTag A = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const FGameplayTag B = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.QuestTrigger"));
	for (auto Tag : { A, B }) { Facts->AddFact(Tag); Component->AddObservedFact(Tag, {}); }
	Watch->FirstStart = [&] { for (auto Tag : { A, B }) Component->RemoveObservedFact(Tag); };
	Component->OnFactAdded.AddDynamic(Watch.Get(), &UQuestEditingStartObserver::OnFactAdded);
	Component->RegisterFactObserver();
	TestTrue(TEXT("No authored records remain"), Component->GetObservedFacts().IsEmpty());
	TestEqual(TEXT("Only the first replay was requested"), Watch->AddedFacts.Num(), 1);
	for (auto Tag : { A, B }) { Facts->ClearFact(Tag); Facts->AddFact(Tag); }
	return TestEqual(TEXT("A removed observer stays removed"), Watch->AddedFacts.Num(), 1);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestFactReplay, "SimpleCore.Signal.Observer.ReRegister", QuestCompilePublicationTests::Flags)
bool FQuestFactReplay::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FGameplayTag A = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const FGameplayTag B = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.QuestTrigger"));
	for (const bool Reverse : {false, true})
	for (const bool Change : {false, true})
	{
		const FQuestWorld Game;
		auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		auto* Component = NewObject<USimpleCoreObserverComponent>(Game.World->SpawnActor<AActor>());
		TStrongObjectPtr<UQuestEditingStartObserver> Watch(NewObject<UQuestEditingStartObserver>());
		for (auto Tag : { Reverse ? A : B, Reverse ? B : A }) { Facts->AddFact(Tag); Component->AddObservedFact(Tag, {}); }
		Component->RegisterFactObserver();
		Component->OnFactAdded.AddDynamic(Watch.Get(), &UQuestEditingStartObserver::OnFactAdded);
		Component->OnFactRemoved.AddDynamic(Watch.Get(), &UQuestEditingStartObserver::OnFactRemoved);
		if (Change) Watch->FirstStart = [&] { Facts->ClearFact(Watch->AddedFacts[0] == A ? B : A); };
		Component->RegisterFactObserver();
		TestEqual(TEXT("No stale replay"), Watch->AddedFacts.Num(), Change ? 1 : 2);
		TestEqual(TEXT("All keys listened before replay"), Watch->RemovedFacts.Num(), Change ? 1 : 0);
		for (auto Tag : {A,B}) Facts->ClearFact(Tag);
		TestEqual(TEXT("One loss per key"), Watch->RemovedFacts.Num(), 2);
		// T07. The public bus may retire the binding independently of the component.
		auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
		TestTrue(TEXT("Remove live observer through the channel"), Signals->UnsubscribeFromChannel(A, Component) > 0);
		Component->RegisterFactObserver();
		Watch->AddedFacts.Reset();
		Facts->AddFact(A);
		TestEqual(TEXT("Explicit registration restores exactly one live delivery"), Watch->AddedFacts.Num(), 1);
	}
	return !HasAnyErrors();
}

#endif
