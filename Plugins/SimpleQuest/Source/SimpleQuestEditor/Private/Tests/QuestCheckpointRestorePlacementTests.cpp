// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/QuestPlacementFixture.h"
#include "Tests/QuestManagerExtensionProbe.h"
#include "Quests/QuestStep.h"
#include "GameFramework/SaveGame.h"
#include "Kismet/GameplayStatics.h"
#include "Settings/SimpleQuestSettings.h"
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
#include "Events/QuestUnblockedEvent.h"
#include "Events/QuestClearBlockRequestEvent.h"
#include "Events/QuestDeactivateRequestEvent.h"
#include "Nodes/Groups/QuestlineNode_PrerequisiteRuleEntry.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteFactTag.h"

// A1/F2/R2/R6/C02: cross the registration, admission and checkpoint boundaries using compiled assets.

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

	API::ResetQuestState(Reader.World);
	API::SetQuestBlocked(Reader.World, B.Tag, {}, false);
	TestEqual(TEXT("A warmed listener starts the new session without an old local block"), Facts->GetFactValue(Block), 1);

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

#endif
