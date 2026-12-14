// SPDX-License-Identifier: MIT
// A consumer of upstream headers only. Build these exact sources with both plugins.
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "CoreMinimal.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/MemoryReader.h"
#include "Quests/Quest.h"
#include "ISimpleQuestEditorModule.h"
#include "Quests/Types/QuestAdvancementHold.h"
#include "Quests/Types/QuestEntryRecord.h"
#include "Quests/Types/PrerequisiteExpression.h"
#include "Quests/Types/QuestEventPayload.h"
#include "Resolver/QuestInPlacePlan.h"
#include "Utilities/QuestCatchUpFanout.h"
#include "Subsystems/SignalSubsystem.h"
#include "Components/QuestGiverComponent.h"
#include "Misc/AutomationTest.h"
#include "Modules/ModuleManager.h"
#include "Kismet/GameplayStatics.h"
#include "GameFramework/SaveGame.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Rewards/QuestRewardBase.h"
#include "Quests/QuestNodeBase.h"
#include "Quests/QuestStep.h"
#include "Objectives/QuestObjective.h"
#include "Components/QuestObserverComponent.h"
#include "Components/SimpleCoreObserverComponent.h"
#include "Graph/QuestlineGraphSchema.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/QuestlineNode_ContentBase.h"
#include "Utilities/QuestActivationGuard.h"
#include "Resolver/QuestEdgeVerbs.h"
#include "Quests/Types/SimpleQuestSaveSnapshot.h"
#include "Objectives/CountingQuestObjective.h"
#include "Components/QuestRewardRecipientComponent.h"

namespace QuestCompatibility
{
// This is the complete set of pure hooks required by the original public module.
// Additional extension points must provide usable defaults.
struct FExistingEditor : ISimpleQuestEditorModule
{
	void RegisterCompilerFactory(FQuestlineCompilerFactoryDelegate InFactory) override;
	void UnregisterCompilerFactory() override;
	TUniquePtr<FQuestlineGraphCompiler> CreateCompiler() const override;
	void BeginCompileBatch() override;
	void EndCompileBatch() override;
	void RegisterCompiledTags(const FString& GraphPath, const TArray<FName>& TagNames) override;
	void CollectLinkedNeighborhood(UQuestlineGraph* Primary, TArray<UQuestlineGraph*>& OutNeighborhood) const override;
	bool CompileQuestlineAndNeighborhood(UQuestlineGraph* Primary, int32& OutCompiledCount) override;
	void CompileAllQuestlineGraphs() override;
	bool ExportQuestline(UQuestlineGraph* Graph, const FString& FormatName, const UQuestImportMapping* Mapping, TMap<FString, FString>& OutFiles, TArray<FString>& OutWarnings, FString& OutError) override;
	bool ImportQuestline(const TMap<FString, FString>& Files,
        const FString& FormatName,
        const FString& DestPackagePath,
        const UQuestImportMapping* Mapping,
        FString& OutAssetPath,
        TArray<FString>& OutWarnings,
        FString& OutError) override;
	bool PlanInPlaceImport(const TMap<FString, FString>& Files,
        const FString& FormatName,
        UQuestlineGraph* Target,
        const UQuestImportMapping* Mapping,
        bool bResetAbsent,
        FQuestInPlacePlan& OutPlan,
        FString& OutError) override;
	bool ApplyInPlaceImport(const TMap<FString, FString>& Files,
        const FString& FormatName,
        UQuestlineGraph* Target,
        const UQuestImportMapping* Mapping,
        bool bResetAbsent,
        bool bDeleteOrphans,
        const FQuestInPlacePlan& ReviewedPlan,
        FQuestInPlacePlan& OutAppliedPlan,
        FString& OutError) override;
	void AccumulateCompiledDisplay(const UQuestlineGraph* Graph) override;
	FOnQuestlineCompiled& OnQuestlineCompiled() override;
};
static_assert(!std::is_abstract_v<FExistingEditor>);

// Keep the upstream initializer prefix. Appending fields is allowed. Assigning a new
// meaning to a positional argument (including two adjacent FNames) is not.
static_assert(static_cast<uint8>(EQuestPropertyChangeKind::ChildRemoved) == 2);
static_assert(std::is_aggregate_v<FQuestAdvancementHold>);
static_assert(std::is_member_function_pointer_v<decltype(&FPrerequisiteExpression::AddEntryLeaf)>);
bool CheckInitializers()
{
	const FQuestAdvancementHold Hold{41};
	const FQuestObjectiveRuntimeContext Runtime{{}, EQuestActivationProvenance::Unknown, FGameplayTag{}};
	const FQuestEventPayload Event{{}, {}, FQuestObjectiveTriggerContext{}, EQuestEventDelivery::Live};
	const FQuestEntryArrival Arrival{{}, {}, 1., 2, EQuestActivationProvenance::Unknown, {}, {}, FName(TEXT("Exit"))};
	const FPrerequisiteExpressionNode Leaf{EPrerequisiteExpressionType::Always, {}, {}, {}, FName(TEXT("Entry")), true, {}};
	const FSimpleQuestSaveSnapshot Archive{1, 123.5, 42};
	const FQuestInPlacePlan Plan{TEXT("/Game/Q"), TEXT("/Game/D"), 19u, TArray<FQuestNodePlanEntry>{}};
	const FSignalSubscriberRecord Subscriber{{}, {}, 7, {}, FSignalRoutingDefaults::ExactOnly};
	const FQuestCatchUpFanout::FTagReconstruction CatchUp{FGameplayTag{}, Event};
	return Hold.Id == 41 && Runtime.Provenance == EQuestActivationProvenance::Unknown
		&& CatchUp.Payload.Delivery == EQuestEventDelivery::Live && Arrival.PathIdentity == TEXT("Exit")
		&& Leaf.LeafPathIdentity == TEXT("Entry") && Leaf.bResettableRead && Archive.PlayTime == 123.5
		&& Archive.NextEntrySequence == 42 && Plan.SourceFingerprint == 19u && Subscriber.Routing == FSignalRoutingDefaults::ExactOnly;
}

struct FQuestAccess : UQuest
{
	void Enqueue(const FQuestObjectiveRuntimeContext& Runtime) { PendingEntryActivations.Add(Runtime); }
};
struct FGiverAccess : UQuestGiverComponent
{
	// The member pointer is obtained by a regular C++ subclass, just like an authored component.
	static auto Source() { return &FGiverAccess::QuestTagsToGive; }
	static const TArray<FGameplayTag>& ReadOrder(const auto& Giver)
	{
		if constexpr (requires { Giver.GetOfferOrder(); }) return Giver.GetOfferOrder();
		else return Giver.GetQuestTagsToGive().GetGameplayTagArray();
	}
};
struct FObserverAccess : UQuestObserverComponent
{
	using UQuestObserverComponent::RegisterSingleObservedTag;
	using USimpleCoreObserverComponent::RegisterSingleObservedFact;
	static_assert(std::is_same_v<decltype(&FObserverAccess::RegisterSingleObservedTag),
		void (UQuestObserverComponent::*)(const FGameplayTag&, const FObservedQuestEventSettings&, TSet<FGameplayTag>*)>);
	static_assert(std::is_same_v<decltype(&FObserverAccess::RegisterSingleObservedFact),
		void (USimpleCoreObserverComponent::*)(const FGameplayTag&, const FObservedFactSettings&)>);
};
struct FRecipientAccess : UQuestRewardRecipientComponent
{
	using UQuestRewardRecipientComponent::HandleRewardGranted;
};
static_assert(std::is_same_v<decltype(&UQuestRewardBase::ApplyModifiers),
	bool (UQuestRewardBase::*)(FQuestRewardContext&, const FQuestRewardActivationContext&) const>);
static_assert(std::is_same_v<decltype(&UQuestlineNode_ContentBase::IsLabelAvailable),
	bool (UQuestlineNode_ContentBase::*)(const FString&, FText&) const>);
static_assert(std::is_same_v<decltype(&QuestEdgeVerbs::VerbForPinCategory), FString(*)(FName)>);
static_assert(std::is_same_v<decltype(&FQuestActivationGuard::Evaluate), EQuestActivationGuardDecision(*)(
	const UWorldStateSubsystem*, const UQuestNodeBase*, FGameplayTag, FGameplayTag, bool, bool)>);

// Export to keep the linker from discarding expressions that require a public module symbol.
QUESTCOMPATIBILITY_API void UseExtensionAPI(UQuestNodeBase& Node, UQuestStep& Step, UQuestObjective& Objective, UQuestRewardBase& Reward)
{
	Node.Activate({});
	Node.OnNodeStarted.Unbind();
	Node.OnNodeCompleted.Unbind();
	Node.OnNodeActivationRefused.Unbind();
	Node.OnNodeForwardActivated.Unbind();
	(void)Node.GetLastIncomingEventID();
	Step.Activate({});
	Step.RestoreObjective(FQuestObjectiveActivationParams{}, {});
	Step.OnNodeProgress.Unbind();
	Step.OnNodeRefused.Unbind();
	Step.OnNodeTriggerDeactivation.Unbind();
	Step.OnNodeTriggerSatisfied.Unbind();
	Step.ReceivedRuntimeContext = FQuestObjectiveRuntimeContext{};
	Step.CompletionForwardParams = FQuestObjectiveActivationParams{};
	Objective.OnQuestObjectiveComplete.Clear();
	Objective.OnQuestObjectiveProgress.Clear();
	Objective.OnQuestObjectiveRefused.Clear();
	Objective.OnQuestObjectiveTriggerDeactivation.Clear();
	Objective.OnQuestObjectiveTriggerSatisfied.Clear();
	Objective.DispatchOnObjectiveDeactivated(EQuestObjectiveDeactivationReason{});
	Objective.MarkReleased();
	Reward.DispatchTryGrantReward({});
	(void)Reward.TakePendingGrants();
	UQuestlineNode_Quest::RegenerateInnerGraphIdentitiesRecursive(nullptr, false);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FConsumer, "Compatibility.Quest.External",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FConsumer::RunTest(const FString&)
{
	TestTrue(TEXT("Upstream initializer arguments retain their meaning"), CheckInitializers());
	auto* State = NewObject<UQuestStateSubsystem>(NewObject<UGameInstance>());
	auto* First = NewObject<UCountingQuestObjective>();
	auto* Second = NewObject<UCountingQuestObjective>();
	const auto Tag = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Giver = NewObject<UQuestGiverComponent>();
	auto& Offers = Giver->*FGiverAccess::Source();
	const auto Other = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Reward.Experience"));
	Offers.AddTag(Tag);
	Offers.AddTag(Other);
	TestEqual(TEXT("Native order before registration"), FGiverAccess::ReadOrder(*Giver), TArray<FGameplayTag>{Tag, Other});
	Offers.Reset();
	Offers.AddTag(Other);
	Offers.AddTag(Tag);
	TestEqual(TEXT("Same membership in another order"), FGiverAccess::ReadOrder(*Giver), TArray<FGameplayTag>{Other, Tag});
	State->RegisterActiveObjective(First, {Tag});
	State->RegisterActiveObjective(Second, {Tag});
	State->UnregisterActiveObjective(First);
	TestTrue(TEXT("Later registration survives stale removal"), State->GetActiveObjectiveForTag(Tag) == Second);
	State->UnregisterActiveObjective(Second);
	TestNull(TEXT("Withdrawal does not resurrect an earlier entry"), State->GetActiveObjectiveForTag(Tag));
	UQuestlineGraphSchema::SetActiveDragFromPin(nullptr);
	UQuestlineGraphSchema::ClearActiveDragFromPin();
	TestNull(TEXT("Drag lifetime"), UQuestlineGraphSchema::GetActiveDragFromPin());
	auto* Type = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveGame"));
	const auto* Field = Type ? FindFProperty<FStructProperty>(Type, TEXT("Snapshot")) : nullptr;
	if (!Field) return false;
	const FString Filename = FPaths::ProjectSavedDir() / TEXT("Compatibility.sav");
	const FString Filtered = FPaths::ProjectSavedDir() / TEXT("Filtered.sav");
	const FGuid Key(73, 14, 10, 2);
	const FSoftObjectPath Root(TEXT("/Game/Compatibility.Compatibility"));
	TArray<uint8> Bytes;
	const bool bWrite = FParse::Param(FCommandLine::Get(), TEXT("WriteQuestCompatibilityFixtures"));
	if (!TestTrue(TEXT("Fixtures must already exist for a reader and must never be replaced by a writer"),
		FPaths::FileExists(Filename) != bWrite)) return false;
	if (bWrite)
	{
		auto* File = UGameplayStatics::CreateSaveGameObject(Type);
		auto& Source = *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(File);
		Source.PlayTime = 125.25;
		Source.NextEntrySequence = 32;
		Source.WorldFacts.Add(Tag, 13);
		Source.ActiveGraphs.Add(Root);
		auto& Arrival = Source.Entries.FindOrAdd(Tag).History.AddDefaulted_GetRef();
		Arrival.EntrySequence = 31;
		Arrival.PathIdentity = TEXT("PreviousEntry");
		Arrival.SourceQuestTag = Other;
		auto& End = Source.Resolutions.FindOrAdd(Other).History.AddDefaulted_GetRef();
		End.OutcomeTag = Tag;
		End.PathIdentity = TEXT("PriorOutcome");
		Source.DeferredActivations.FindOrAdd(Key).IncomingOutcomeTag = Other;
		auto& Progress = Source.ObjectiveStates.FindOrAdd(Key);
		Progress.bHasState = true;
		Progress.CurrentElements = 2;
		Progress.MaxElements = 3;
		TArray<uint8> Fields;
		{
			FMemoryWriter Memory(Fields, true);
			FObjectAndNameAsStringProxyArchive Archive(Memory, false);
			Archive.ArIsSaveGame = true;
			File->Serialize(Archive);
			if (Archive.IsError()) return false;
		}
		if (!FFileHelper::SaveArrayToFile(Fields, *Filtered)) return false;
		if (!UGameplayStatics::SaveGameToMemory(File, Bytes) || !FFileHelper::SaveArrayToFile(Bytes, *Filename)) return false;
	}
	if (!FFileHelper::LoadFileToArray(Bytes, *Filename)) return false;
	auto* Loaded = UGameplayStatics::LoadGameFromMemory(Bytes);
	if (!Loaded || !Loaded->IsA(Type)) return false;
	const auto Check = [&](const USaveGame* Input)
	{
		const auto& Snap = *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Input);
		TestEqual(TEXT("Original writer version"), Snap.Version, 1);
		TestEqual(TEXT("Previous game time"), Snap.PlayTime, 125.25);
		TestEqual(TEXT("Previous counter"), Snap.NextEntrySequence, 32);
		TestEqual(TEXT("Previous fact"), Snap.WorldFacts.FindRef(Tag), 13);
		TestTrue(TEXT("Previous graph"), Snap.ActiveGraphs == TArray<FSoftObjectPath>{Root});
		const auto* Entry = Snap.Entries.Find(Tag);
		const auto* Result = Snap.Resolutions.Find(Other);
		const auto* Count = Snap.ObjectiveStates.Find(Key);
		TestTrue(TEXT("Previous history"), Entry && Entry->History.Num() == 1 && Entry->History[0].EntrySequence == 31
			&& Entry->History[0].PathIdentity == TEXT("PreviousEntry") && Entry->History[0].SourceQuestTag == Other);
		TestTrue(TEXT("Previous outcome"), Result && Result->History.Num() == 1 && Result->History[0].OutcomeTag == Tag
			&& Result->History[0].PathIdentity == TEXT("PriorOutcome"));
		TestEqual(TEXT("Deferred input"), Snap.DeferredActivations.FindRef(Key).IncomingOutcomeTag, Other);
		TestTrue(TEXT("Previous progress"), Count && Count->CurrentElements == 2 && Count->MaxElements == 3);
	};
	Check(Loaded);
	TArray<uint8> FilteredBytes;
	if (!FFileHelper::LoadFileToArray(FilteredBytes, *Filtered)) return false;
	FMemoryReader Memory(FilteredBytes, true);
	FObjectAndNameAsStringProxyArchive Archive(Memory, false);
	Archive.ArIsSaveGame = true;
	auto* FilteredFile = UGameplayStatics::CreateSaveGameObject(Type);
	FilteredFile->Serialize(Archive);
	if (!TestTrue(TEXT("Read the complete filtered stream"), !Archive.IsError() && Memory.AtEnd())) return false;
	Check(FilteredFile);
	return !HasAnyErrors();
}
}
