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


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestLinkedVerification, "SimpleQuest.Resolver.Verification.Transitive", QuestCompilePublicationTests::Flags)
bool FQuestLinkedVerification::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture A(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture B(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture C(*(TEXT("/Temp/") + UniqueName()));
	for (auto* Source : {&A, &B, &C}) Source->Graph->SetQuestlineID(UniqueName());
	auto Link = [](UQuestlineGraph& Owner, UQuestlineGraph& Child)
	{
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(*Owner.QuestlineEdGraph);
		Placement->NodeLabel = INVTEXT("Placement");
		Placement->LinkedGraph = &Child;
		Placement->RebuildOutcomePinsFromLinkedGraph();
		return Wire(EntryOf(*Owner.QuestlineEdGraph), TEXT("Entered"), Placement, TEXT("Activate")) ? Placement : nullptr;
	};
	auto* Exit = AddNode<UQuestlineNode_Exit>(*C.Graph->QuestlineEdGraph);
	Exit->OutcomeTag = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	if (!Wire(StartFirst(*C.Graph), TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return false;
	auto* BC = Link(*B.Graph, *C.Graph);
	if (!BC || !Link(*A.Graph, *B.Graph)) return false;
	// Warm the real chain before removing a pin. Verification must reuse the registered
	// tags, without publishing tags for the transient copy or repairing the source.
	FQuestlineGraphCompiler Published;
	for (auto* Source : {&C, &B, &A})
	{
		AssignMissingPlacementIds(*Source->Graph);
		if (!Published.Compile(Source->Graph)) return false;
	}
	// Simulate an older view of C. No wires are attached to this output.
	auto* Pin = BC->FindPin(Exit->OutcomeTag.GetTagName(), EGPD_Output);
	if (!TestNotNull(TEXT("Fixture exposes the exit"), Pin)) return false;
	const auto Output = Pin->PinName;
	BC->RemovePin(Pin);
	const auto Before = BC->Pins;
	const bool WasDirty = B.Package->IsDirty();
	const auto Copy = QuestGraphStaging::Copy(*A.Graph);
	if (!TestNotNull(TEXT("Staged authoring graph"), Copy.Get())) return false;
	FQuestlineGraphCompiler Compiler;
	TestTrue(TEXT("Can inspect the temporary graph"), Compiler.CompileForVerification(*Copy, *A.Graph));
	return TestTrue(TEXT("Verification leaves nested source pins untouched"), BC->Pins == Before && !BC->FindPin(Output, EGPD_Output) && B.Package->IsDirty() == WasDirty);
}

#endif
