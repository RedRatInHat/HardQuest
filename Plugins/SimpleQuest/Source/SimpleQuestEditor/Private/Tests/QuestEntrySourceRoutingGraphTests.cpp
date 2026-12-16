// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/QuestGraphFixture.h"
#include "Tests/QuestEditingTestNode.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/Commands/InputBindingManager.h"
#include "GraphEditorActions.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupEntry.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupExit.h"
#include "HAL/PlatformApplicationMisc.h"
#include "K2Node_IfThenElse.h"
#include "NativeGameplayTags.h"
#include "Resolver/JsonQuestDataFormat.h"
#include "Resolver/QuestBundleTransforms.h"
#include "Resolver/QuestImportOperations.h"
#include "Resolver/QuestInPlacePlan.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/EngineVersionComparison.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/QuestlineNode_Entry.h"
#include "Nodes/Utility/QuestlineNode_AddFact.h"
#include "Nodes/Utility/QuestlineNode_PrereqGate.h"
#include "Nodes/QuestlineNode_Exit.h"
#include "Nodes/QuestlineNode_LinkedQuestline.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteAnd.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteFactTag.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteOr.h"
#include "Algo/AllOf.h"
#include "Algo/Reverse.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "IAssetTools.h"
#include "BlueprintFunctionLibs/SimpleQuestBlueprintLibrary.h"
#include "QuestRuntimeFixture.h"
#include "DetailLayoutBuilder.h"
#include "EdGraphNode_Comment.h"
#include "Editor.h"
#include "TimerManager.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/MultiBox/MultiBox.h"
#include "GraphEditor.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "IDetailCustomization.h"
#include "IDetailsView.h"
#include "Layout/Children.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "Quests/Types/SimpleQuestSaveSnapshot.h"
#include "SGraphPanel.h"
#include "SGraphNode.h"
#include "SGraphPin.h"
#include "ScopedTransaction.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Events/QuestGiverRegisteredEvent.h"
#include "Quests/Types/QuestAdvancementHold.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "ToolMenu.h"
#include "ToolMenus.h"
#include "Toolkit/QuestlineGraphEditor.h"
#include "Toolkit/QuestlineGraphPanel.h"
#include "Graph/QuestlineGraphSchema.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/SWindow.h"
#include "ConnectionDrawingPolicy.h"
#include "Rendering/DrawElements.h"
#include "UObject/Linker.h"
#include "UObject/LinkerInstancingContext.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/StructOnScope.h"
#include "Quests/Quest.h"
#include "Utilities/QuestlineGraphCompiler.h"
#include "Utilities/QuestLifecycleQuery.h"
#include "Utilities/ScopedFixtureGameplayTags.h"

#include "Tests/QuestGraphCreationTestSupport.h"
#include "Tests/QuestEditorCommandTestSupport.h"

#include "Tests/QuestEntryExportTestSupport.h"
#include "Tests/QuestEntryPlayTestSupport.h"
namespace QuestGraphEditingTests
{
	bool ExecuteEntryMenu(UQuestlineNode_Entry& Entry, FName Action)
	{
		auto* Menu = NewObject<UToolMenu>();
		auto* Context = NewObject<UGraphNodeContextMenuContext>(Menu);
		Context->Init(Entry.GetGraph(), &Entry, nullptr, false);
		Entry.GetNodeContextMenuActions(Menu, Context);
		const auto Widget = UToolMenus::Get()->GenerateWidget(Menu);
		if (Widget->GetType() != TEXT("SMultiBoxWidget")) return false;
		for (const auto& Block : StaticCastSharedRef<SMultiBoxWidget>(Widget)->GetMultiBox()->GetBlocks())
		{
			if (Block->GetExtensionHook() == Action) return Block->GetDirectActions().Execute();
		}
		return false;
	}

	// Drive the same nested property handle as the Entry Details panel, with its real transaction.
	class FEntryExposureHandle final : public IDetailCustomization
	{
	public:
		FEntryExposureHandle(int32 InIndex, TSharedPtr<IPropertyHandle>& InHandle) : Index(InIndex), Handle(InHandle) {}

		virtual void CustomizeDetails(IDetailLayoutBuilder& Layout) override
		{
			const auto Array = Layout.GetProperty(GET_MEMBER_NAME_CHECKED(UQuestlineNode_Entry, IncomingSignals))->AsArray();
			if (Array) Handle = Array->GetElement(Index)->GetChildHandle(GET_MEMBER_NAME_CHECKED(FIncomingSignalPinSpec, bExposed));
		}

	private:
		int32 Index;
		TSharedPtr<IPropertyHandle>& Handle;
	};

	bool SetEntryExposure(UQuestlineNode_Entry& Entry, const FGuid& Source, bool bExposed)
	{
		const int32 Index = Entry.IncomingSignals.IndexOfByPredicate([&Source](const FIncomingSignalPinSpec& Spec)
		{
			return Spec.SourceNodeGuid == Source;
		});
		if (Index == INDEX_NONE) return false;
		TSharedPtr<IPropertyHandle> Handle;
		FDetailsViewArgs Args;
		Args.bUpdatesFromSelection = false;
		auto& Properties = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
		const auto View = Properties.CreateDetailView(Args);
		View->RegisterInstancedCustomPropertyLayout(Entry.GetClass(), FOnGetDetailCustomizationInstance::CreateLambda([Index, &Handle]
		{
			return MakeShared<FEntryExposureHandle>(Index, Handle);
		}));
		View->SetObject(&Entry);
		return Handle && Handle->SetValue(bExposed) == FPropertyAccess::Success && Entry.IncomingSignals[Index].bExposed == bExposed;
	}

	bool PlaysEntryRoute(FAutomationTestBase& Test, UQuestlineGraph& Graph, FGameplayTag Outcome, bool bFirstSource, bool bExpectTarget,
		const FString& Placement = FString(), const TCHAR* OtherPlacement = nullptr,
		bool bExpectOrdinaryEntry = false, const TCHAR* TargetPath = TEXT("Receiver.Target"))
	{
		const QuestTestFixtures::FQuestWorld Game;
		UWorld* World = Game.World;
		if (!Test.TestNotNull(TEXT("A standalone game world is available"), World)) return false;

		auto Active = [&](const TCHAR* Leaf)
		{
			const FName Name(Graph.GetCompiledIdentityTag().ToString() + TEXT(".") + Placement + Leaf);
			return USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(World, FGameplayTag::RequestGameplayTag(Name, false));
		};
		USimpleQuestBlueprintLibrary::StartQuestline(World, &Graph);
		auto* Objective = Active(bFirstSource ? TEXT("FirstSource.Work") : TEXT("SecondSource.Work"));
		if (!Test.TestTrue(TEXT("The selected source is active, and Target is waiting"), Objective && !Active(TargetPath))
			|| !Test.TestTrue(TEXT("Complete the selected source"), CompleteInstance(Objective, Outcome)))
		{
			return false;
		}
		if (bExpectOrdinaryEntry)
		{
			Test.TestNotNull(TEXT("The ordinary Entered route starts independently of the named outcome"),
				Active(TEXT("Receiver.Ordinary")));
		}
		if (OtherPlacement)
		{
			const FName Other(Graph.GetCompiledIdentityTag().ToString() + TEXT(".") + OtherPlacement + TEXT(".") + TargetPath);
			const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
			const auto OtherTag = FGameplayTag::RequestGameplayTag(Other, false);
			Test.TestTrue(TEXT("There is no entry for the other contextual target"),
				OtherTag.IsValid() && State && !State->GetAllEntries().Contains(OtherTag));
		}
		return Test.TestEqual(bFirstSource ? TEXT("First source owns the wire when exposed") : TEXT("Second source never uses the first source's wire"),
			Active(TargetPath) != nullptr, bExpectTarget);
	}
}


namespace QuestEntryTests
{
using namespace QuestGraphEditingTests;

enum class ECase : uint8
{
	ImportReturnedSources, ClearUnused, DetailsExposure,
	ApplyFree, ApplyWired, ApplyAmbiguousCreate,
	EnteredRoundTrip, LinkedPlacements, LinkedPlacementsThroughForward,
	DeactivatedOutput, DeactivatedLegacy, ExternalSourceMoved,
	OutcomeToDeactivate, UnavailableWireDestination, DeferredEntryRoundTrip,
	DeferredEntryLegacy, CancelledEntry, QualifiedPrerequisite,
	EnteredGatePrerequisite, HiddenDeactivationInput, HeldEntryOrder,
	HoldDeactivationHandoff, HoldDeactivationForwardBypass, HoldDeactivationForwardParked,
	DeactivationDoesNotQualifyAsOutcome, HoldDeactivationGroupBypass, HoldDeactivationGroupParked,
	ReentrantDeferredEntry, CaptureReplaysHeldEntryOnce, RefusedActivationKeepsProgressContext,
	GiveStartsWithFreshContext, DeferredOwnerRemovedDuringPublish, DeferredOwnerCancelledDuringPublish,
	StepCancelledInStarted, CaptureWhileStartedAddsHold, RefusalCallbackCanCancel,
	CaptureWaitsForRelease, CaptureWaitsForRestore, DeferredCompletionSave,
	DeferredCompletionAfterRename, DeferredCompletionAfterRenameInQuestlinePath, EndRunCancelsReplayBatch,
	EndRunCancelsRootEntry, EndRunCancelsContainerEntry, EndRunCancelsContainerEntryFromTarget,
	CaptureWaitsForBlockAndDeactivate, DeferredCompletionAfterFinalProgress, ImportedRootsOwnTheirSaveState,
	ImportedRootsLegacyForward, ImportedRootsLegacyReverse, ImportedRootsLegacyAutomatic, ImportedRootsLegacyMixed,
};

struct FExample
{
	const TCHAR* Label;
	ECase Mode;
	const TCHAR* Format = TEXT("JSON");
};

const FExample EditorCases[] =
{
	{TEXT("ImportReturnedSources"), ECase::ImportReturnedSources},
	{TEXT("ClearUnused"), ECase::ClearUnused},
	{TEXT("DetailsExposure"), ECase::DetailsExposure},
	{TEXT("ApplyJsonFree"), ECase::ApplyFree},
	{TEXT("ApplyJsonWired"), ECase::ApplyWired},
	{TEXT("ApplyTsvFree"), ECase::ApplyFree, TEXT("TSV")},
	{TEXT("ApplyTsvWired"), ECase::ApplyWired, TEXT("TSV")},
	{TEXT("ApplyJsonAmbiguousCreate"), ECase::ApplyAmbiguousCreate},
	{TEXT("ApplyTsvAmbiguousCreate"), ECase::ApplyAmbiguousCreate, TEXT("TSV")},
	{TEXT("EnteredRoundTrip"), ECase::EnteredRoundTrip},
	{TEXT("LinkedPlacements"), ECase::LinkedPlacements},
	{TEXT("LinkedPlacementsThroughForward"), ECase::LinkedPlacementsThroughForward},
	{TEXT("DeactivatedOutput"), ECase::DeactivatedOutput},
	{TEXT("DeactivatedLegacyJson"), ECase::DeactivatedLegacy},
	{TEXT("DeactivatedLegacyTsv"), ECase::DeactivatedLegacy, TEXT("TSV")},
	{TEXT("ExternalSourceMoved"), ECase::ExternalSourceMoved},
	{TEXT("OutcomeToDeactivateJson"), ECase::OutcomeToDeactivate},
	{TEXT("OutcomeToDeactivateTsv"), ECase::OutcomeToDeactivate, TEXT("TSV")},
	{TEXT("UnavailableWireDestination"), ECase::UnavailableWireDestination},
};

const FExample ActivationCases[] =
{
	{TEXT("QualifiedPrerequisite"), ECase::QualifiedPrerequisite},
	{TEXT("EnteredGatePrerequisite"), ECase::EnteredGatePrerequisite},
	{TEXT("HiddenDeactivationInput"), ECase::HiddenDeactivationInput},
	{TEXT("HoldDeactivationHandoff"), ECase::HoldDeactivationHandoff},
	{TEXT("HoldDeactivationForwardBypass"), ECase::HoldDeactivationForwardBypass},
	{TEXT("HoldDeactivationForwardParked"), ECase::HoldDeactivationForwardParked},
	{TEXT("DeactivationDoesNotQualifyAsOutcome"), ECase::DeactivationDoesNotQualifyAsOutcome},
	{TEXT("HoldDeactivationGroupBypass"), ECase::HoldDeactivationGroupBypass},
	{TEXT("HoldDeactivationGroupParked"), ECase::HoldDeactivationGroupParked},
	{TEXT("RefusedActivationKeepsProgressContext"), ECase::RefusedActivationKeepsProgressContext},
	{TEXT("GiveStartsWithFreshContext"), ECase::GiveStartsWithFreshContext},
	{TEXT("StepCancelledInStarted"), ECase::StepCancelledInStarted},
};

const FExample DeliveryCases[] =
{
	{TEXT("ReentrantDeferredEntry"), ECase::ReentrantDeferredEntry},
	{TEXT("CaptureReplaysHeldEntryOnce"), ECase::CaptureReplaysHeldEntryOnce},
	{TEXT("DeferredOwnerRemovedDuringPublish"), ECase::DeferredOwnerRemovedDuringPublish},
	{TEXT("DeferredOwnerCancelledDuringPublish"), ECase::DeferredOwnerCancelledDuringPublish},
	{TEXT("CaptureWhileStartedAddsHold"), ECase::CaptureWhileStartedAddsHold},
	{TEXT("RefusalCallbackCanCancel"), ECase::RefusalCallbackCanCancel},
	{TEXT("EndRunCancelsReplayBatch"), ECase::EndRunCancelsReplayBatch},
	{TEXT("EndRunCancelsRootEntry"), ECase::EndRunCancelsRootEntry},
	{TEXT("EndRunCancelsContainerEntry"), ECase::EndRunCancelsContainerEntry},
	{TEXT("EndRunCancelsContainerEntryFromTarget"), ECase::EndRunCancelsContainerEntryFromTarget},
};

const FExample CheckpointCases[] =
{
	{TEXT("DeferredEntryRoundTrip"), ECase::DeferredEntryRoundTrip},
	{TEXT("DeferredEntryLegacy"), ECase::DeferredEntryLegacy},
	{TEXT("CancelledEntry"), ECase::CancelledEntry},
	{TEXT("HeldEntryOrder"), ECase::HeldEntryOrder},
	{TEXT("CaptureWaitsForRelease"), ECase::CaptureWaitsForRelease},
	{TEXT("CaptureWaitsForRestore"), ECase::CaptureWaitsForRestore},
	{TEXT("DeferredCompletionSave"), ECase::DeferredCompletionSave},
	{TEXT("DeferredCompletionAfterRename"), ECase::DeferredCompletionAfterRename},
	{TEXT("DeferredCompletionAfterRenameInQuestlinePath"), ECase::DeferredCompletionAfterRenameInQuestlinePath},
	{TEXT("CaptureWaitsForBlockAndDeactivate"), ECase::CaptureWaitsForBlockAndDeactivate},
	{TEXT("DeferredCompletionAfterFinalProgress"), ECase::DeferredCompletionAfterFinalProgress},
};

const FExample ImportedRootsCases[] =
{
	{TEXT("ImportedRootsOwnTheirSaveState"), ECase::ImportedRootsOwnTheirSaveState},
	{TEXT("ImportedRootsLegacyForward"), ECase::ImportedRootsLegacyForward},
	{TEXT("ImportedRootsLegacyReverse"), ECase::ImportedRootsLegacyReverse},
	{TEXT("ImportedRootsLegacyAutomatic"), ECase::ImportedRootsLegacyAutomatic},
	{TEXT("ImportedRootsLegacyMixed"), ECase::ImportedRootsLegacyMixed},
};

// All scenarios use the same two sources. Each contract owns its setup beyond that point.
struct FEntryGraph
{
	FAutomationTestBase& Verify;
	const ECase Mode;
	const FString Format;
	const FString UniqueID = TEXT("EntryRouting_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString PackageName = TEXT("/Game/SimpleQuestAutomation/") + UniqueID + TEXT("/QL_EntryRouting");
	FCompileFixture Fixture{*PackageName};
	FGameplayTag EnteredOutcome, DeactivatedOutcome;
	const FScopedFixtureGameplayTags FixtureTags{TEXT("SimpleQuest"), TEXT("SimpleQuest"), {
		{EnteredOutcome, TEXT("SimpleQuest.Outcome.Entered")}, {DeactivatedOutcome, TEXT("SimpleQuest.Outcome.Deactivated")}
	}};
	FGameplayTag Solved;
	UEdGraph* Root = nullptr;
	UEdGraph* Inner = nullptr;
	UQuestlineNode_Quest* Receiver = nullptr;
	UQuestlineNode_Quest* First = nullptr;
	UQuestlineNode_Quest* Second = nullptr;
	UQuestlineNode_Quest* Third = nullptr;
	UQuestlineNode_Entry* Entry = nullptr;
	UQuestlineNode_Step* Target = nullptr;
	UEdGraphPin* OriginalPin = nullptr;
	UEdGraphPin* TargetInput = nullptr;
	UQuestlineNode_Step* DeferredStep = nullptr;

	FEntryGraph(FAutomationTestBase& Test, const FExample& Example)
		: Verify(Test), Mode(Example.Mode), Format(Example.Format)
	{
		Fixture.Graph->SetQuestlineID(Mode == ECase::DeferredCompletionAfterRenameInQuestlinePath ? TEXT("Path") : UniqueID);
	}

	static UQuestlineNode_Entry* EntryOf(UEdGraph* Graph)
	{
		TArray<UQuestlineNode_Entry*> Entries;
		Graph->GetNodesOfClass(Entries);
		return Entries.Num() == 1 ? Entries[0] : nullptr;
	}

	static bool Wire(UEdGraphNode* From, FName Output, UEdGraphNode* To, FName Input = TEXT("Activate"))
	{
		return From && To && From->GetSchema()->TryCreateConnection(From->FindPin(Output, EGPD_Output), To->FindPin(Input, EGPD_Input));
	}

	bool Import() const { return ExecuteEntryMenu(*Entry, TEXT("ImportOutcomePins")); }
	FGameplayTag TagOf(const TCHAR* Path) const
	{
		return FGameplayTag::RequestGameplayTag(FName(Fixture.Graph->GetCompiledIdentityTag().ToString() + TEXT(".") + Path));
	}

	auto ActiveStep(const UWorld& World, const TCHAR* Path) const
	{
		return USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, TagOf(Path));
	}

	UEdGraphPin* PinFor(const UQuestlineNode_Quest& Source) const
	{
		const auto* Signal = Entry->IncomingSignals.FindByPredicate([&](const FIncomingSignalPinSpec& Spec)
		{
			return Spec.SourceNodeGuid == Source.QuestGuid;
		});
		return Signal ? Entry->FindActiveOutcomePin(*Signal) : nullptr;
	}

	UQuestlineNode_Quest* AddSource(const TCHAR* Label, bool bRouteToReceiver = true)
	{

		const bool bThroughForward = Mode == ECase::LinkedPlacementsThroughForward;
		const bool bHeld = Mode == ECase::HeldEntryOrder;
		const bool bGive = Mode == ECase::GiveStartsWithFreshContext;
		auto* Source = AddNode<UQuestlineNode_Quest>(*Root);
		Source->NodeLabel = FText::FromString(Label);
		auto* Level = Source->GetInnerGraph();
		auto* Work = AddNode<UQuestlineNode_Step>(*Level);
		Work->NodeLabel = FText::FromString(TEXT("Work"));
		Work->ObjectiveClass = UCountingQuestObjective::StaticClass();
		auto* Exit = AddNode<UQuestlineNode_Exit>(*Level);
		Exit->OutcomeTag = Solved;
		Source->RebuildOutcomePinsFromInnerGraph();
		if (!Wire(EntryOf(Root), TEXT("Entered"), Source) || !Wire(EntryOf(Level), TEXT("Entered"), Work)
			|| !Wire(Work, TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return static_cast<UQuestlineNode_Quest*>(nullptr);
		if (!bRouteToReceiver) return Source;
		const bool bUseForward = bThroughForward || (bHeld && FCString::Strcmp(Label, TEXT("SecondSource")) == 0)
			|| (bGive && FCString::Strcmp(Label, TEXT("FirstSource")) == 0);
		if (!bUseForward) return Wire(Source, Solved.GetTagName(), Receiver) ? Source : nullptr;

		auto* Relay = AddNode<UQuestlineNode_AddFact>(*Root);
		return Wire(Source, Solved.GetTagName(), Relay, TEXT("Enter")) && Wire(Relay, TEXT("Forward"), Receiver) ? Source : nullptr;
	}

	bool Build()
	{
		const bool bEntered = Mode == ECase::EnteredRoundTrip;
		const bool bDeactivated = Mode == ECase::DeactivatedOutput || Mode == ECase::DeactivatedLegacy || Mode == ECase::UnavailableWireDestination;
		const bool bCancelled = Mode == ECase::CancelledEntry;
		Solved = bEntered ? EnteredOutcome : bDeactivated ? DeactivatedOutcome
			: FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
		Root = Fixture.Graph->QuestlineEdGraph.Get();
		Receiver = AddNode<UQuestlineNode_Quest>(*Root);
		Receiver->NodeLabel = FText::FromString(TEXT("Receiver"));
		First = AddSource(TEXT("FirstSource"));
		Second = AddSource(TEXT("SecondSource"));
		Third = bCancelled ? AddSource(TEXT("ThirdSource")) : nullptr;
		Inner = Receiver->GetInnerGraph();
		Entry = EntryOf(Inner);
		Target = AddNode<UQuestlineNode_Step>(*Inner);
		Target->NodeLabel = FText::FromString(TEXT("Target"));
		Target->ObjectiveClass = UCountingQuestObjective::StaticClass();
		if (!Verify.TestTrue(TEXT("Import two sources with the same outcome"), First && Second && Entry && Import())) return false;
		TargetInput = Target->FindPinChecked(TEXT("Activate"));
		OriginalPin = PinFor(*First);
		return Verify.TestNotNull(TEXT("The first route has a pin"), OriginalPin);
	}

	bool Connect()
	{
		return Verify.TestTrue(TEXT("Wire only the first source's outcome to Target"), OriginalPin &&
			Inner->GetSchema()->TryCreateConnection(OriginalPin, TargetInput));
	}

	UQuestlineNode_Step* AddCountingStep(const TCHAR* Label) const
	{
		auto* Step = AddNode<UQuestlineNode_Step>(*Inner);
		Step->NodeLabel = FText::FromString(Label);
		Step->ObjectiveClass = UCountingQuestObjective::StaticClass();
		return Step;
	}
};

struct FActivationScenario : FEntryGraph
{
	using FEntryGraph::FEntryGraph;

	bool Check()
	{
		const bool bGive = Mode == ECase::GiveStartsWithFreshContext;
		if (Mode == ECase::StepCancelledInStarted)
		{
			TArray<UQuestlineNode_Step*> Steps;
			First->GetInnerGraph()->GetNodesOfClass(Steps);
			if (Steps.Num() != 1) return false;
			Steps[0]->ObjectiveClass = UQuestEditingObjectiveProbe::StaticClass();
			FQuestlineGraphCompiler Compiler;
			if (!Compiler.Compile(Fixture.Graph)) return false;
			return WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
			{
				const FGameplayTag Step = TagOf(TEXT("FirstSource.Work"));
				TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
				Observer->FirstStart = [&] { USimpleQuestBlueprintLibrary::DeactivateQuest(&World, Step); };
				Instance.GetSubsystem<USignalSubsystem>()->SubscribeMessage(Step, Observer.Get(),
					&UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
				UQuestEditingObjectiveProbe::Activations = 0;
				USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
				const auto* Facts = Instance.GetSubsystem<UWorldStateSubsystem>();
				Verify.TestFalse(TEXT("Cancellation during Started clears Live"), FQuestLifecycleQuery::IsLive(Facts, Step));
				Verify.TestTrue(TEXT("Cancellation publishes the Deactivated state"), FQuestLifecycleQuery::IsDeactivated(Facts, Step));
				Verify.TestNull(TEXT("The cancelled Step has no objective"), ActiveStep(World, TEXT("FirstSource.Work")));
				return Verify.TestEqual(TEXT("The cancelled objective was never activated"), UQuestEditingObjectiveProbe::Activations, 0);
			});
		}

		if ((Mode == ECase::HoldDeactivationHandoff || Mode == ECase::HoldDeactivationForwardBypass || Mode == ECase::HoldDeactivationForwardParked || Mode == ECase::HoldDeactivationGroupBypass || Mode == ECase::HoldDeactivationGroupParked))
		{
			auto* SourceLevel = First->GetInnerGraph();
			TArray<UQuestlineNode_Step*> Steps;
			SourceLevel->GetNodesOfClass(Steps);
			if (Steps.Num() != 1) return false;
			auto* Work = Steps[0];
			Work->EnsureDeactivationPinsForAutowire();
			auto* Next = AddNode<UQuestlineNode_Step>(*SourceLevel);
			Next->NodeLabel = FText::FromString(TEXT("Next"));
			Next->ObjectiveClass = UCountingQuestObjective::StaticClass();
			const bool bForward = (Mode == ECase::HoldDeactivationForwardBypass || Mode == ECase::HoldDeactivationForwardParked);
			const bool bHoldDeactivation = !(Mode == ECase::HoldDeactivationForwardBypass || Mode == ECase::HoldDeactivationGroupBypass);
			if ((Mode == ECase::HoldDeactivationGroupBypass || Mode == ECase::HoldDeactivationGroupParked))
			{
				auto* Sender = AddNode<UQuestlineNode_ActivationGroupEntry>(*SourceLevel);
				auto* Listener = AddNode<UQuestlineNode_ActivationGroupExit>(*SourceLevel);
				Sender->SetGroupTag(Solved);
				Listener->SetGroupTag(Solved);
				if (!Wire(Work, TEXT("Deactivated"), Sender, TEXT("Enter")) || !Wire(Listener, TEXT("Exit"), Next)) return false;
			}
			else if (bForward)
			{
				auto* Relay = AddNode<UQuestlineNode_AddFact>(*SourceLevel);
				if (!Wire(Work, TEXT("Deactivated"), Relay, TEXT("Enter")) || !Wire(Relay, TEXT("Forward"), Next)) return false;
			}
			else if (!Wire(Work, TEXT("Deactivated"), Next)) return false;
			FQuestlineGraphCompiler Compiler;
			if (!Verify.TestTrue(TEXT("Compile the deactivation handoff"), Compiler.Compile(Fixture.Graph))) return false;
			return WithEntryTestWorld(Verify, [&](UGameInstance&, UWorld& World)
			{
				USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
				const FGameplayTag Source = TagOf(TEXT("FirstSource.Work"));
				const auto Hold = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(&World, Source, TEXT("Cutscene"), bHoldDeactivation);
				if (!Verify.TestTrue(TEXT("The source is live and its handoff is held"), Hold.IsValid() && ActiveStep(World, TEXT("FirstSource.Work")))) return false;
				USimpleQuestBlueprintLibrary::DeactivateQuest(&World, Source);
				const bool bParked = Verify.TestEqual(TEXT("Forward preserves the hold's deactivation policy"),
					ActiveStep(World, TEXT("FirstSource.Next")) == nullptr, bHoldDeactivation);
				USimpleQuestBlueprintLibrary::ReleaseQuestAdvancement(&World, Hold);
				return Verify.TestNotNull(TEXT("Releasing the hold starts Next"), ActiveStep(World, TEXT("FirstSource.Next"))) && bParked;
			});
		}
		if (Mode == ECase::DeactivationDoesNotQualifyAsOutcome)
		{
			First->FindPinChecked(Solved.GetTagName())->BreakLinkTo(Receiver->FindPinChecked(TEXT("Activate")));
			First->EnsureDeactivationPinsForAutowire();
			if (!Wire(First, TEXT("Any Outcome"), Receiver) || !Wire(First, TEXT("Deactivated"), Receiver) || !Import()) return false;
			const auto* Wildcard = Entry->IncomingSignals.FindByPredicate([&](const auto& Signal)
			{
				return Signal.SourceNodeGuid == First->QuestGuid && !Signal.Outcome.IsValid();
			});
			const auto* Qualified = Wildcard ? Entry->FindActiveOutcomePin(*Wildcard) : nullptr;
			auto* Ordinary = AddCountingStep(TEXT("Ordinary"));
			if (!Qualified || !Wire(Entry, Qualified->PinName, Target) || !Wire(Entry, TEXT("Entered"), Ordinary)) return false;
			FQuestlineGraphCompiler Compiler;
			if (!Verify.TestTrue(TEXT("Compile both the lifecycle and qualified outcome wires"), Compiler.Compile(Fixture.Graph))) return false;
			return WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
			{
				USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
				const FGameplayTag Source = TagOf(TEXT("FirstSource"));
				USimpleQuestBlueprintLibrary::DeactivateQuest(&World, Source);
				auto* State = Instance.GetSubsystem<UQuestStateSubsystem>();
				return Verify.TestNotNull(TEXT("Deactivation still activates the ordinary entry"), ActiveStep(World, TEXT("Receiver.Ordinary")))
					&& Verify.TestNull(TEXT("No qualified outcome route fired"), ActiveStep(World, TEXT("Receiver.Target")))
					&& Verify.TestFalse(TEXT("Deactivation did not record a qualified outcome arrival"),
						State->HasEnteredFrom(TagOf(TEXT("Receiver")), Source.GetTagName(), FGameplayTag()));
			});
		}
		if (bGive)
		{
			auto* FirstSignal = Entry->IncomingSignals.FindByPredicate([&](const auto& Signal) { return Signal.SourceNodeGuid == First->QuestGuid; });
			if (!FirstSignal) return false;
			FirstSignal->Outcome = FGameplayTag();
			Entry->RefreshOutcomePins();
			auto* FirstPin = PinFor(*First);
			auto* OtherTarget = AddCountingStep(TEXT("OtherTarget"));
			if (!Verify.TestTrue(TEXT("Give both sources their own entry targets"),
				FirstPin && Wire(Entry, FirstPin->PinName, Target) && PinFor(*Second) && Wire(Entry, PinFor(*Second)->PinName, OtherTarget))) return false;
			FQuestlineGraphCompiler Compiler;
			if (!Verify.TestTrue(TEXT("Compile the giver gate"), Compiler.Compile(Fixture.Graph))) return false;
			return WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
			{
				auto* Signals = Instance.GetSubsystem<USignalSubsystem>();
				auto* State = Instance.GetSubsystem<UQuestStateSubsystem>();
				if (!Signals || !State) return false;
				const FGameplayTag ReceiverTag = TagOf(TEXT("Receiver"));
				const FGameplayTag GiverChannel = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.GiverRegistered"));
				Signals->PublishMessage(GiverChannel, FQuestGiverRegisteredEvent(ReceiverTag));
				USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
				if (!Verify.TestTrue(TEXT("A reaches the giver without starting Target"),
					CompleteInstance(ActiveStep(World, TEXT("FirstSource.Work")), Solved) && !ActiveStep(World, TEXT("Receiver.Target")))) return false;
				USimpleQuestBlueprintLibrary::GiveQuest(&World, ReceiverTag);
				const FQuestEntryArrival EntryRecord = State->GetLatestEntry(ReceiverTag);
				const bool bFresh = Verify.TestEqual(TEXT("Acceptance is a GiverGate entry"), EntryRecord.Provenance, EQuestActivationProvenance::GiverGate)
					&& Verify.TestFalse(TEXT("Acceptance is not attributed to the previous cascade"), EntryRecord.SourceQuestTag.IsValid())
					&& Verify.TestNull(TEXT("Give does not execute A's source-qualified route"), ActiveStep(World, TEXT("Receiver.Target")));

				auto* Facts = Instance.GetSubsystem<UWorldStateSubsystem>();
				if (!Facts) return false;
				USimpleQuestBlueprintLibrary::ActivateQuest(&World, TagOf(TEXT("Receiver.Target")));
				USimpleQuestBlueprintLibrary::ActivateQuest(&World, TagOf(TEXT("FirstSource.Work")));
				if (!Verify.TestTrue(TEXT("A reaches the Receiver again with its target already live"),
					ActiveStep(World, TEXT("Receiver.Target")) && CompleteInstance(ActiveStep(World, TEXT("FirstSource.Work")), Solved))) return false;
				const bool bSkippedA = Verify.TestFalse(TEXT("B's inactive target does not require a giver for A"),
					FQuestLifecycleQuery::IsPendingGiver(Facts, ReceiverTag));
				if (!Verify.TestTrue(TEXT("B now reaches its own target"), CompleteInstance(ActiveStep(World, TEXT("SecondSource.Work")), Solved))) return false;
				return Verify.TestTrue(TEXT("B still requires a giver"), FQuestLifecycleQuery::IsPendingGiver(Facts, ReceiverTag))
					&& bSkippedA && bFresh;
			});
		}
		if (Mode == ECase::QualifiedPrerequisite)
		{
			auto* Guarded = AddNode<UQuestlineNode_Quest>(*Inner);
			Guarded->NodeLabel = FText::FromString(TEXT("Guarded"));
			auto* Proof = AddNode<UQuestlineNode_Step>(*Guarded->GetInnerGraph());
			Proof->NodeLabel = FText::FromString(TEXT("Proof"));
			Proof->ObjectiveClass = UCountingQuestObjective::StaticClass();
			if (!Verify.TestTrue(TEXT("The nested quest only enters after FirstSource's Solved has been recorded"),
				OriginalPin && Wire(Entry, TEXT("Entered"), Guarded)
				&& Inner->GetSchema()->TryCreateConnection(OriginalPin, Guarded->FindPinChecked(TEXT("Prerequisites")))
				&& Wire(EntryOf(Guarded->GetInnerGraph()), TEXT("Entered"), Proof))) return false;
			FQuestlineGraphCompiler Compiler;
			if (!Verify.TestTrue(TEXT("Compile the prerequisite with two equal outcomes"), Compiler.Compile(Fixture.Graph))) return false;
			const TCHAR* GuardedStep = TEXT("Receiver.Guarded.Proof");
			const bool bSecondCannotSatisfy = PlaysEntryRoute(Verify, *Fixture.Graph, Solved, false, false, FString(), nullptr, false, GuardedStep);
			const bool bFirstSatisfies = PlaysEntryRoute(Verify, *Fixture.Graph, Solved, true, true, FString(), nullptr, false, GuardedStep);
			return bSecondCannotSatisfy && bFirstSatisfies;
		}
		if (Mode == ECase::EnteredGatePrerequisite)
		{
			auto* KeepAlive = AddNode<UQuestlineNode_Step>(*Inner);
			KeepAlive->NodeLabel = FText::FromString(TEXT("KeepAlive"));
			KeepAlive->ObjectiveClass = UCountingQuestObjective::StaticClass();
			auto* Gate = AddNode<UQuestlineNode_PrereqGate>(*Inner);
			if (!Verify.TestTrue(TEXT("Entered feeds the condition and the qualified outcome feeds execution"),
				Wire(Entry, TEXT("Entered"), KeepAlive) && Wire(Entry, TEXT("Entered"), Gate, TEXT("Prerequisites"))
				&& OriginalPin && Wire(Entry, OriginalPin->PinName, Gate, TEXT("Enter"))
				&& Wire(Gate, TEXT("Forward"), Target))) return false;
			FQuestlineGraphCompiler Compiler;
			if (!Verify.TestTrue(TEXT("Compile the Receiver for the first time"), Compiler.Compile(Fixture.Graph))) return false;
			const bool bSecondDoesNotExecuteGate = PlaysEntryRoute(Verify, *Fixture.Graph, Solved, false, false);
			return PlaysEntryRoute(Verify, *Fixture.Graph, Solved, true, true) && bSecondDoesNotExecuteGate;
		}
		if (Mode == ECase::HiddenDeactivationInput)
		{
			Target->EnsureDeactivationPinsForAutowire();
			if (!Verify.TestTrue(TEXT("Initially B activates Target and A deactivates it"),
				PinFor(*Second) && OriginalPin && Wire(Entry, PinFor(*Second)->PinName, Target)
				&& Wire(Entry, OriginalPin->PinName, Target, TEXT("Deactivate")))) return false;
			auto* Property = FindFProperty<FBoolProperty>(UQuestlineNode_ContentBase::StaticClass(), TEXT("bShowDeactivationPins"));
			if (!Property) return false;
			Target->PreEditChange(Property);
			Property->SetPropertyValue_InContainer(Target, false);
			FPropertyChangedEvent Changed(Property);
			Target->PostEditChangeProperty(Changed);
			const auto* Deactivate = Target->FindPin(TEXT("Deactivate"), EGPD_Input);
			if (!Verify.TestTrue(TEXT("Hiding the pin preserves the wire for editing but marks it orphaned"),
				Deactivate && Deactivate->bOrphanedPin && Deactivate->LinkedTo.Contains(OriginalPin))) return false;
			FQuestlineGraphCompiler Compiler;
			if (!Verify.TestTrue(TEXT("Compile with the old editor wire hidden"), Compiler.Compile(Fixture.Graph))) return false;
			return WithEntryTestWorld(Verify, [&](UGameInstance&, UWorld& World)
			{
				USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
				const auto Active = [&](const TCHAR* Path)
				{
					const FName Tag(*(Fixture.Graph->GetCompiledIdentityTag().ToString() + TEXT(".") + Path));
					return USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, FGameplayTag::RequestGameplayTag(Tag));
				};
				return Verify.TestTrue(TEXT("The first live wire still starts Target"), CompleteInstance(Active(TEXT("SecondSource.Work")), Solved)
						&& Active(TEXT("Receiver.Target")))
					&& Verify.TestTrue(TEXT("Completing A does not execute the hidden input"), CompleteInstance(Active(TEXT("FirstSource.Work")), Solved)
						&& Active(TEXT("Receiver.Target")));
			});
		}
		if (!Connect()) return false;
		if (!Verify.TestTrue(TEXT("B also reaches the same Target"), PinFor(*Second) && Wire(Entry, PinFor(*Second)->PinName, Target))) return false;
		FQuestlineGraphCompiler Compiler;
		if (!Verify.TestTrue(TEXT("Compile both routes to Target"), Compiler.Compile(Fixture.Graph))) return false;
		return WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
		{
			auto* Signals = Instance.GetSubsystem<USignalSubsystem>();
			if (!Signals) return false;
			const TStrongObjectPtr<UQuestEditingProgressObserver> Observer(NewObject<UQuestEditingProgressObserver>(&Instance));
			const FGameplayTag TargetTag = TagOf(TEXT("Receiver.Target"));
			Signals->SubscribeMessage<FQuestProgressEvent>(TargetTag, Observer.Get(), &UQuestEditingProgressObserver::Observe);
			USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
			if (!Verify.TestTrue(TEXT("A starts Target"), CompleteInstance(ActiveStep(World, TEXT("FirstSource.Work")), Solved))) return false;
			auto* Counting = Cast<UCountingQuestObjective>(ActiveStep(World, TEXT("Receiver.Target")));
			if (!Verify.TestNotNull(TEXT("The target objective is live"), Counting)) return false;
			auto* Report = Counting->FindFunction(TEXT("ReportProgress"));
			const auto* Progress = Report ? FindFProperty<FStructProperty>(Report, TEXT("ProgressContext")) : nullptr;
			if (!Progress) return false;
			FStructOnScope Parameters(Report);
			const auto Advance = [&](int32 Value)
			{
				auto* Payload = Progress->ContainerPtrToValuePtr<FQuestObjectiveTriggerContext>(Parameters.GetStructMemory());
				Payload->CurrentCount = Value;
				Counting->ProcessEvent(Report, Parameters.GetStructMemory());
			};
			Advance(1);
			if (!Verify.TestEqual(TEXT("Original progress was reported"), Observer->Reports, 1)) return false;
			const FQuestEventPayload OriginalProgress = Observer->Progress;
			if (!Verify.TestTrue(TEXT("B completes while Target is already live"),
				CompleteInstance(ActiveStep(World, TEXT("SecondSource.Work")), Solved) && ActiveStep(World, TEXT("Receiver.Target")) == Counting)) return false;
			Advance(2);
			return Verify.TestEqual(TEXT("Progress is still reported"), Observer->Reports, 2)
				&& Verify.TestTrue(TEXT("Refused activation did not replace the current objective's lineage"),
					Observer->Progress.OriginChain == OriginalProgress.OriginChain
					&& Observer->Progress.OriginatingEventID == OriginalProgress.OriginatingEventID);
		});
	}
};

struct FDeferredEntry : FEntryGraph
{
	using FEntryGraph::FEntryGraph;
	const bool bSaveDeferredCompletion = Mode == ECase::DeferredCompletionSave || Mode == ECase::DeferredCompletionAfterRename || Mode == ECase::DeferredCompletionAfterRenameInQuestlinePath || Mode == ECase::DeferredCompletionAfterFinalProgress;
	const bool bSaveFromFinalProgress = Mode == ECase::DeferredCompletionAfterFinalProgress;
	const bool bCaptureHold = Mode == ECase::CaptureReplaysHeldEntryOnce;
	const bool bStaleDelivery = Mode == ECase::DeferredOwnerRemovedDuringPublish || Mode == ECase::DeferredOwnerCancelledDuringPublish;
	const bool bCaptureAddsHold = Mode == ECase::CaptureWhileStartedAddsHold;
	const bool bCancelled = Mode == ECase::CancelledEntry;

	static bool Transfer(FArchive& Stream, FSimpleQuestSaveSnapshot& Snapshot)
	{
		FObjectAndNameAsStringProxyArchive Archive(Stream, false);
		Archive.ArIsSaveGame = true;
		FSimpleQuestSaveSnapshot::StaticStruct()->SerializeTaggedProperties(Archive, reinterpret_cast<uint8*>(&Snapshot), nullptr, nullptr);
		return !Archive.IsError();
	}

	bool PrepareDeferred()
	{
		if (!Connect()) return false;
		auto* OtherTarget = AddCountingStep(TEXT("OtherTarget"));
		if (!Wire(Entry, PinFor(*Second)->PinName, OtherTarget)) return false;
		if (bSaveDeferredCompletion)
		{
			auto* Level = First->GetInnerGraph();
			TArray<UQuestlineNode_Step*> Work;
			Level->GetNodesOfClass(Work);
			if (Work.Num() != 1) return false;
			DeferredStep = Work[0];
			DeferredStep->PrerequisiteGateMode = EPrerequisiteGateMode::GatesCompletion;
			if (bSaveFromFinalProgress) DeferredStep->ObjectiveClass = UQuestEditingObjectiveProbe::StaticClass();
			auto* Requirement = AddNode<UQuestlineNode_PrerequisiteFactTag>(*Level);
			Requirement->FactTag = Solved;
			if (!Wire(Requirement, TEXT("Exit"), DeferredStep, TEXT("Prerequisites"))) return false;
		}
		else if (bCaptureHold || bStaleDelivery || bCaptureAddsHold)
		{
			auto* Prerequisite = AddSource(TEXT("Prerequisite"), false);
			if (!Wire(Prerequisite, Solved.GetTagName(), Receiver, TEXT("Prerequisites"))) return false;
		}
		else
		{
			auto* Gate = AddNode<UQuestlineNode_PrerequisiteFactTag>(*Root);
			Gate->FactTag = Solved;
			if (!Wire(Gate, TEXT("Exit"), Receiver, TEXT("Prerequisites"))) return false;
		}
		if (bCancelled)
		{
			Entry->bShowDeactivationPins = true;
			Entry->CreatePin(EGPD_Output, TEXT("QuestDeactivated"), TEXT("Deactivated"));
			OtherTarget->EnsureDeactivationPinsForAutowire();
			if (!Verify.TestTrue(TEXT("Explicit cancellation stops B and a third source can start it again"),
				Third && PinFor(*Third) && Wire(Entry, PinFor(*Third)->PinName, OtherTarget)
				&& Wire(Entry, TEXT("Deactivated"), OtherTarget, TEXT("Deactivate")))) return false;
		}
		return true;
	}

	bool CompileReceiver(FQuestlineGraphCompiler& Compiler)
	{
		return PrepareDeferred() && Verify.TestTrue(TEXT("Compile the deferred receiver"), Compiler.Compile(Fixture.Graph));
	}

	bool Release(FQuestlineGraphCompiler& Compiler, bool bEndDuringReplay)
	{
		FSimpleQuestSaveSnapshot DeferredCapture;
		if (!WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
		{
			FCompileFixture Unrelated(*NewPackageName());
			Unrelated.Graph->SetQuestlineID(UniqueID + TEXT("_Unrelated"));
			FGameplayTag UnrelatedSource, UnrelatedTarget;
			if (bEndDuringReplay)
			{
				TArray<UQuestlineNode_Step*> Steps;
				auto* Graph = Unrelated.Graph->QuestlineEdGraph.Get();
				Graph->GetNodesOfClass(Steps);
				if (!Wire(EntryOf(Graph), TEXT("Entered"), Steps[0]) || !Wire(Steps[0], TEXT("Any Outcome"), Steps[1])
					|| !Compiler.Compile(Unrelated.Graph)) return false;
				const FString Prefix = Unrelated.Graph->GetCompiledIdentityTag().ToString() + TEXT(".");
				UnrelatedSource = FGameplayTag::RequestGameplayTag(FName(Prefix + Steps[0]->NodeLabel.ToString()));
				UnrelatedTarget = FGameplayTag::RequestGameplayTag(FName(Prefix + Steps[1]->NodeLabel.ToString()));
				USimpleQuestBlueprintLibrary::StartQuestline(&World, Unrelated.Graph);
			}
			USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
			Instance.GetSubsystem<UWorldStateSubsystem>()->AddFact(Solved);
			const auto Hold = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(&World,
				FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Questline")), TEXT("Wait"));
			const auto UnrelatedHold = bEndDuringReplay ? USimpleQuestBlueprintLibrary::HoldQuestAdvancement(&World,
				Unrelated.Graph->GetIdentityTag(), TEXT("Unrelated")) : FQuestAdvancementHold{};
			if (!Hold.IsValid() || !CompleteInstance(ActiveStep(World, TEXT("FirstSource.Work")), Solved)
				|| !CompleteInstance(ActiveStep(World, TEXT("SecondSource.Work")), Solved)) return false;
			if (bEndDuringReplay && !CompleteInstance(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, UnrelatedSource), Solved)) return false;
			if (!Verify.TestTrue(TEXT("The targets are still held"), !ActiveStep(World, TEXT("Receiver.Target")) && !ActiveStep(World, TEXT("Receiver.OtherTarget")))) return false;
			bool bObserverRan = false;
			TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
			Observer->FirstStart = [&]
			{
				bObserverRan = true;
				if (bEndDuringReplay)
				{
					USimpleQuestBlueprintLibrary::EndQuestlineRun(&World, Fixture.Graph);
					return;
				}
				FSimpleQuestSaveSnapshot Partial;
				Verify.TestEqual(TEXT("Capture from Started waits for release to finish"),
					USimpleQuestBlueprintLibrary::TryCaptureQuestState(&World, Partial), EQuestSnapshotCaptureResult::Busy);
				Instance.GetTimerManager().SetTimerForNextTick([&]
				{
					Verify.TestEqual(TEXT("The deferred capture succeeds"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(&World,
						DeferredCapture), EQuestSnapshotCaptureResult::Captured);
				});
			};
			Instance.GetSubsystem<USignalSubsystem>()->SubscribeMessage(TagOf(TEXT("Receiver.Target")), Observer.Get(),
				&UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
			USimpleQuestBlueprintLibrary::ReleaseQuestAdvancement(&World, Hold);
			if (!Verify.TestTrue(TEXT("A's Started observer ran during release"), bObserverRan)) return false;
			if (bEndDuringReplay)
			{
				Verify.TestTrue(TEXT("Teardown cancels A and queued B"),
					!ActiveStep(World, TEXT("Receiver.Target")) && !ActiveStep(World, TEXT("Receiver.OtherTarget")));
				Verify.TestNull(TEXT("The unrelated route still honors its own hold"),
					USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, UnrelatedTarget));
				USimpleQuestBlueprintLibrary::ReleaseQuestAdvancement(&World, UnrelatedHold);
				const auto* Record = Instance.GetSubsystem<UQuestStateSubsystem>()->GetAllEntries().Find(UnrelatedTarget);
				return Verify.TestTrue(TEXT("Releasing the unrelated hold starts its target exactly once"),
					USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, UnrelatedTarget) && Record && Record->History.Num() == 1);
			}
			Instance.GetTimerManager().Tick(0.016f);
			return Verify.TestTrue(TEXT("Both targets are active when the save is accepted"),
				ActiveStep(World, TEXT("Receiver.Target")) && ActiveStep(World, TEXT("Receiver.OtherTarget")));
		})) return false;
		if (bEndDuringReplay) return true;
		return WithEntryTestWorld(Verify, [&](UGameInstance&, UWorld& World)
		{
			USimpleQuestBlueprintLibrary::RestoreQuestState(&World, DeferredCapture);
			return Verify.TestTrue(TEXT("The first accepted capture restores both arrivals"),
				ActiveStep(World, TEXT("Receiver.Target")) && ActiveStep(World, TEXT("Receiver.OtherTarget")));
		});
	}
};

struct FImportedRootsScenario : FDeferredEntry
{
	using FDeferredEntry::FDeferredEntry;

	bool Check()
	{
		if (!PrepareDeferred()) return false;
		const bool bAmbiguousLegacy = Mode == ECase::ImportedRootsLegacyForward || Mode == ECase::ImportedRootsLegacyReverse || Mode == ECase::ImportedRootsLegacyAutomatic || Mode == ECase::ImportedRootsLegacyMixed;
		auto* ProgressStep = AddNode<UQuestlineNode_Step>(*Root);
		ProgressStep->NodeLabel = FText::FromString(TEXT("Progress"));
		ProgressStep->ObjectiveClass = UCountingQuestObjective::StaticClass();
		if (!Wire(EntryOf(Root), TEXT("Entered"), ProgressStep)) return false;
		PrepareEntryExport(*Root);
		TMap<FString, FString> Files;
		FQuestDataBundle Bundle;
		TArray<FString> Warnings;
		FString Error;
		FJsonQuestDataFormat JsonFormat;
		TMap<FString, const FQuestDataRow*> Rows;
		TSet<FString> Keys;
		if (!Verify.TestTrue(TEXT("One Source Data export supplies both imported assets"),
			ISimpleQuestEditorModule::Get().ExportQuestline(Fixture.Graph, TEXT("JSON"), nullptr, Files, Warnings, Error)
			&& JsonFormat.ReadBundle(Files, Bundle) && QuestBundle_Validate(Bundle, Rows, Keys, Error)))
		{
			Verify.AddError(Error);
			return false;
		}

		TArray<UQuestlineGraph*> Imports;
		ON_SCOPE_EXIT
		{
			for (auto* Imported : Imports)
			{
				auto* Package = Imported->GetPackage();
				const FString File = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
				ResetLoaders(Package);
				FAssetRegistryModule::PackageDeleted(Package);
				IFileManager::Get().Delete(*File);
			}
		};
		for (const TCHAR* Suffix : {TEXT("_A"), TEXT("_B")})
		{
			FQuestCreateOutcome Created;
			if (!Verify.TestTrue(TEXT("Create and save an independent asset from the same rows"),
				QuestImport_CreateFromBundle(Bundle, Rows, FPackageName::GetLongPackagePath(PackageName), Suffix, Created, Warnings, Error)
				&& Created.bCompiled && Created.Graph))
			{
				Verify.AddError(Error);
				return false;
			}
			Imports.Add(Created.Graph);
		}

		const auto TagFor = [](const UQuestlineGraph& Graph, const TCHAR* Path)
		{
			return FGameplayTag::RequestGameplayTag(FName(Graph.GetIdentityTag().ToString() + TEXT(".") + Path), false);
		};
		const auto Objective = [&](const UWorld& World, const UQuestlineGraph& Graph, const TCHAR* Path)
		{
			return USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, TagFor(Graph, Path));
		};
		for (const TCHAR* Name : {TEXT("Receiver"), TEXT("Progress")})
		{
			const auto* Left = Imports[0]->GetCompiledNodes().FindRef(TagFor(*Imports[0], Name).GetTagName()).Get();
			const auto* Right = Imports[1]->GetCompiledNodes().FindRef(TagFor(*Imports[1], Name).GetTagName()).Get();
			if (!Verify.TestTrue(TEXT("The imports really share placement GUIDs across roots"),
				Left && Right && Left->GetQuestGuid().IsValid() && Left->GetQuestGuid() == Right->GetQuestGuid())) return false;
		}

		TArray<uint8> Bytes;
		if (!WithEntryTestWorld(Verify, [&](UGameInstance&, UWorld& World)
		{
			for (int32 Index = 0; Index < Imports.Num(); ++Index)
			{
				auto* Graph = Imports[Index];
				FQuestObjectiveActivationParams Params;
				Params.Config.NumElementsRequired = 10;
				USimpleQuestBlueprintLibrary::StartQuestline(&World, Graph, Params);
				auto* Progress = Cast<UCountingQuestObjective>(Objective(World, *Graph, TEXT("Progress")));
				if (!Progress) return false;
				auto* Advance = Progress->FindFunction(TEXT("SetCurrentElements"));
				auto* Count = Advance ? FindFProperty<FIntProperty>(Advance, TEXT("NewAmount")) : nullptr;
				if (!Count) return false;
				FStructOnScope Args(Advance);
				Count->SetPropertyValue_InContainer(Args.GetStructMemory(), Index + 1);
				Progress->ProcessEvent(Advance, Args.GetStructMemory());
				if (!Verify.TestEqual(TEXT("Each root has independent objective progress"), Progress->GetCurrentElements(), Index + 1)) return false;
				const TCHAR* Source1 = Index == 0 ? TEXT("FirstSource.Work") : TEXT("SecondSource.Work");
				const TCHAR* Source2 = Index == 0 ? TEXT("SecondSource.Work") : TEXT("FirstSource.Work");
				if (!CompleteInstance(Objective(World, *Graph, Source1), Solved)
					|| !CompleteInstance(Objective(World, *Graph, Source2), Solved)) return false;
			}
			FSimpleQuestSaveSnapshot Snapshot = USimpleQuestBlueprintLibrary::CaptureQuestState(&World);
			if (bAmbiguousLegacy)
			{
				const auto GetGuid = [&](const TCHAR* Node)
				{
					return Imports[0]->GetCompiledNodes().FindRef(TagFor(*Imports[0], Node).GetTagName())->GetQuestGuid();
				};
				if (Snapshot.ObjectiveStates.IsEmpty() || Snapshot.DeferredActivations.IsEmpty()) return false;
				const auto SavedObjective = Snapshot.ObjectiveStates.CreateConstIterator().Value();
				const auto SavedActivation = Snapshot.DeferredActivations.CreateConstIterator().Value();
				Snapshot.ObjectiveStates = {{GetGuid(TEXT("Progress")), SavedObjective}};
				Snapshot.DeferredActivations = {{GetGuid(TEXT("Receiver")), SavedActivation}};
				Snapshot.DeferredEntryQueues.Reset();
				Snapshot.Version = 1;
				Snapshot.RequiredPlacements.Reset();
				Snapshot.ActiveGraphs = {FSoftObjectPath(Imports[0]), FSoftObjectPath(Imports[1])};
			}
			FMemoryWriter Writer(Bytes);
			const bool bTransferred = Transfer(Writer, Snapshot);
			return bTransferred;
		})) return false;

		return WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
		{
			FSimpleQuestSaveSnapshot Snapshot;
			FMemoryReader Reader(Bytes);
			const bool bTransferred = Transfer(Reader, Snapshot);
			if (!bTransferred) return false;
			if (bAmbiguousLegacy)
			{
				Verify.AddExpectedMessagePlain(TEXT("names multiple questlines"), EAutomationExpectedMessageFlags::Contains, 2);
				if ((Mode == ECase::ImportedRootsLegacyAutomatic)) USimpleQuestBlueprintLibrary::RestoreQuestState(&World, Snapshot);
				else
				{
					USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(&World, Snapshot, false);
					const int32 FirstIndex = (Mode == ECase::ImportedRootsLegacyReverse) ? 1 : 0;
					USimpleQuestBlueprintLibrary::RestoreQuestline(&World, Imports[FirstIndex]);
					if (Mode == ECase::ImportedRootsLegacyMixed) USimpleQuestBlueprintLibrary::RestoreQuestGraphs(&World);
					else USimpleQuestBlueprintLibrary::RestoreQuestline(&World, Imports[1 - FirstIndex]);
				}
			}
			else
			{
				Algo::Reverse(Snapshot.ActiveGraphs);
				USimpleQuestBlueprintLibrary::RestoreQuestState(&World, Snapshot);
			}
			auto* Facts = Instance.GetSubsystem<UWorldStateSubsystem>();
			auto* State = Instance.GetSubsystem<UQuestStateSubsystem>();
			if (!Facts || !State) return false;
			for (int32 Index = 0; Index < Imports.Num(); ++Index)
			{
				auto* Progress = Cast<UCountingQuestObjective>(Objective(World, *Imports[Index], TEXT("Progress")));
				Verify.TestTrue(TEXT("Only progress with a verified owner is restored"), Progress && Progress->GetCurrentElements() == (bAmbiguousLegacy ? 0 : Index + 1));
			}
			if (bAmbiguousLegacy)
			{
				FString Failure;
				Verify.TestFalse(TEXT("A legacy slot without a unique owner cannot become playable"),
					USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(&World, Failure));
				Verify.TestFalse(TEXT("A failed restore reports its reason"), Failure.IsEmpty());
			}
			Facts->AddFact(Solved);
			bool bOrdered = true;
			for (int32 Index = 0; Index < Imports.Num(); ++Index)
			{
				const auto* A = State->GetAllEntries().Find(TagFor(*Imports[Index], TEXT("Receiver.Target")));
				const auto* B = State->GetAllEntries().Find(TagFor(*Imports[Index], TEXT("Receiver.OtherTarget")));
				if (bAmbiguousLegacy)
				{
					bOrdered &= Verify.TestTrue(TEXT("Neither root gets the ambiguous legacy activation"), !A && !B);
					continue;
				}
				bOrdered &= Verify.TestTrue(TEXT("Both arrivals restore in the order captured by their own root"),
					A && B && A->History.Num() == 1 && B->History.Num() == 1
					&& (A->History[0].EntrySequence < B->History[0].EntrySequence) == (Index == 0));
			}
			return bOrdered;
		});
	}
};

struct FDeliveryScenario : FDeferredEntry
{
	using FDeferredEntry::FDeferredEntry;

	bool Check()
	{
		FQuestlineGraphCompiler Compiler;
		if (!CompileReceiver(Compiler)) return false;
		const FGameplayTag A = TagOf(TEXT("Receiver.Target"));
		const FGameplayTag B = TagOf(TEXT("Receiver.OtherTarget"));
		const bool bEndAtRootEntry = Mode == ECase::EndRunCancelsRootEntry;
		const bool bEndAtContainerEntry = Mode == ECase::EndRunCancelsContainerEntry || Mode == ECase::EndRunCancelsContainerEntryFromTarget;
		const bool bEndAtFirstTarget = Mode == ECase::EndRunCancelsContainerEntryFromTarget;
		const bool bCancelFromRefusal = Mode == ECase::RefusalCallbackCanCancel;
		const bool bEndDuringReplay = Mode == ECase::EndRunCancelsReplayBatch;
		const bool bReentry = Mode == ECase::ReentrantDeferredEntry;
		if (bEndAtRootEntry || bEndAtContainerEntry)
		{
			return WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
			{
				const FGameplayTag FirstStep = TagOf(TEXT("FirstSource.Work"));
				const FGameplayTag SecondStep = TagOf(TEXT("SecondSource.Work"));
				const FGameplayTag ReceiverTag = TagOf(TEXT("Receiver"));
				bool bEnded = false;
				TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
				Observer->FirstStart = [&]
				{
					bEnded = true;
					USimpleQuestBlueprintLibrary::EndQuestlineRun(&World, Fixture.Graph);
				};
				auto* Signals = Instance.GetSubsystem<USignalSubsystem>();
				if (bEndAtRootEntry)
				{
					for (FGameplayTag Channel : {FirstStep, SecondStep})
						Signals->SubscribeMessage(Channel, Observer.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
				}
				else
				{
				Signals->SubscribeMessage(bEndAtFirstTarget ? A : ReceiverTag, Observer.Get(),
					&UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
				}
				USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
				if (bEndAtContainerEntry)
				{
					if (!CompleteInstance(ActiveStep(World, TEXT("FirstSource.Work")), Solved)
						|| !CompleteInstance(ActiveStep(World, TEXT("SecondSource.Work")), Solved)) return false;
					Instance.GetSubsystem<UWorldStateSubsystem>()->AddFact(Solved);
				}
				const auto& Entries = Instance.GetSubsystem<UQuestStateSubsystem>()->GetAllEntries();
				bool bValid = Verify.TestTrue(TEXT("The first Started callback ends the root"), bEnded);
				if (bEndAtRootEntry)
				{
					bValid &= Verify.TestTrue(TEXT("The remaining root entry never starts"),
						!Entries.Contains(FirstStep) && !Entries.Contains(SecondStep));
				}
				else
				{
				const auto* Arrivals = Entries.Find(ReceiverTag);
				bValid &= Verify.TestEqual(TEXT("The receiver records only entries accepted before EndRun"),
					Arrivals ? Arrivals->History.Num() : 0, bEndAtFirstTarget ? 1 : 0);
					bValid &= Verify.TestTrue(TEXT("The detached container entries do not resume an ended run"),
					!Entries.Contains(A) && !Entries.Contains(B)
					&& !ActiveStep(World, TEXT("Receiver.Target")) && !ActiveStep(World, TEXT("Receiver.OtherTarget")));
				}
				return bValid && !ActiveStep(World, TEXT("FirstSource.Work")) && !ActiveStep(World, TEXT("SecondSource.Work"));
			});
		}
		if (bCancelFromRefusal)
		{
			return WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
			{
				auto* State = Instance.GetSubsystem<UQuestStateSubsystem>();
				auto* Facts = Instance.GetSubsystem<UWorldStateSubsystem>();
				const FGameplayTag ReceiverTag = TagOf(TEXT("Receiver"));
				USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
				bool bCancelledInRefusal = false;
				const FDelegateHandle Handle = State->OnAnyRegistryChanged.AddLambda([&]
				{
					if (bCancelledInRefusal || State->GetRefusalHistory(ReceiverTag).IsEmpty()) return;
					bCancelledInRefusal = true;
					USimpleQuestBlueprintLibrary::DeactivateQuest(&World, ReceiverTag);
				});
				ON_SCOPE_EXIT { State->OnAnyRegistryChanged.Remove(Handle); };
				if (!CompleteInstance(ActiveStep(World, TEXT("FirstSource.Work")), Solved)) return false;
				Verify.TestTrue(TEXT("A registry observer cancels during the first refusal"), bCancelledInRefusal);
				Verify.TestTrue(TEXT("The cancelled arrival leaves no deferred save state"),
					USimpleQuestBlueprintLibrary::CaptureQuestState(&World).DeferredActivations.IsEmpty());
				Facts->AddFact(Solved);
				Verify.TestNull(TEXT("Meeting the prerequisite cannot resurrect the cancelled arrival"), ActiveStep(World, TEXT("Receiver.Target")));
				return CompleteInstance(ActiveStep(World, TEXT("SecondSource.Work")), Solved)
					&& Verify.TestNotNull(TEXT("A later arrival still reaches its target"), ActiveStep(World, TEXT("Receiver.OtherTarget")));
			});
		}
		if (bEndDuringReplay) return Release(Compiler, true);
		if (bStaleDelivery)
		{
			return WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
			{
				const FGameplayTag ReceiverTag = TagOf(TEXT("Receiver"));
				const bool bCancel = (Mode == ECase::DeferredOwnerCancelledDuringPublish);
				TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
				Observer->FirstStart = [&]
				{
					if (bCancel) USimpleQuestBlueprintLibrary::DeactivateQuest(&World, ReceiverTag);
					else Verify.TestTrue(TEXT("The first listener delivers B during the same publish"),
						CompleteInstance(ActiveStep(World, TEXT("SecondSource.Work")), Solved));
				};
				Instance.GetSubsystem<USignalSubsystem>()->SubscribeMessage(TagOf(TEXT("Prerequisite")), Observer.Get(),
					&UQuestEditingStartObserver::ObserveResolution, FSignalRoutingDefaults::ExactOnly);
				USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
				if (!CompleteInstance(ActiveStep(World, TEXT("FirstSource.Work")), Solved)) return false;
				Verify.TestNull(TEXT("A is still waiting for P"), ActiveStep(World, TEXT("Receiver.Target")));
				if (!CompleteInstance(ActiveStep(World, TEXT("Prerequisite.Work")), Solved)) return false;
				const auto* Record = Instance.GetSubsystem<UQuestStateSubsystem>()->GetAllEntries().Find(ReceiverTag);
				return Verify.TestEqual(TEXT("A callback copied before disarming cannot accept a new arrival"),
					Record ? Record->History.Num() : 0, bCancel ? 0 : 2);
			});
		}
		if (bCaptureAddsHold)
		{
			FSimpleQuestSaveSnapshot Snapshot;
			if (!WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
			{
				const FGameplayTag ReceiverTag = TagOf(TEXT("Receiver"));
				TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
				Observer->FirstStart = [&]
				{
					USimpleQuestBlueprintLibrary::HoldQuestAdvancement(&World, ReceiverTag, TEXT("Replay"));
				};
				Instance.GetSubsystem<USignalSubsystem>()->SubscribeMessage(ReceiverTag, Observer.Get(),
					&UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
				USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
				if (!CompleteInstance(ActiveStep(World, TEXT("Prerequisite.Work")), Solved)) return false;
				const auto Hold = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(&World, TagOf(TEXT("FirstSource")), TEXT("Original"));
				if (!Hold.IsValid() || !CompleteInstance(ActiveStep(World, TEXT("FirstSource.Work")), Solved)) return false;
				Verify.TestNull(TEXT("The initial hold keeps A parked"), ActiveStep(World, TEXT("Receiver.Target")));
				Snapshot = USimpleQuestBlueprintLibrary::CaptureQuestState(&World);
				Verify.TestNotNull(TEXT("A transition triggered during capture advances before the snapshot"), ActiveStep(World, TEXT("Receiver.Target")));
				return true;
			})) return false;
			return WithEntryTestWorld(Verify, [&](UGameInstance&, UWorld& World)
			{
				USimpleQuestBlueprintLibrary::RestoreQuestState(&World, Snapshot);
				return Verify.TestNotNull(TEXT("The first snapshot restores the successor"), ActiveStep(World, TEXT("Receiver.Target")));
			});
		}
		if (bReentry || bCaptureHold)
		{
			return WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
			{
				auto* State = Instance.GetSubsystem<UQuestStateSubsystem>();
				auto* Facts = Instance.GetSubsystem<UWorldStateSubsystem>();
				if (!State || !Facts) return false;
				const FGameplayTag ReceiverTag = TagOf(TEXT("Receiver"));
				USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
				const auto Finish = [&](const TCHAR* Path) { return CompleteInstance(ActiveStep(World, Path), Solved); };
				const auto Arrivals = [&]()
				{
					const auto* Record = State->GetAllEntries().Find(ReceiverTag);
					return Record ? Record->History.Num() : 0;
				};
				if (bReentry)
				{
					TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
					Observer->FirstStart = [&]
					{
						Facts->RemoveFact(Solved);
						Verify.TestTrue(TEXT("A Started observer delivers B while the fact is false"), Finish(TEXT("SecondSource.Work")));
					};
					Instance.GetSubsystem<USignalSubsystem>()->SubscribeMessage(ReceiverTag, Observer.Get(), &UQuestEditingStartObserver::Observe);
					Facts->AddFact(Solved);
					if (!Finish(TEXT("FirstSource.Work"))) return false;
					Verify.TestEqual(TEXT("Only A entered during the first activation"), Arrivals(), 1);
					Verify.TestFalse(TEXT("B still waits for the fact"), State->GetAllEntries().Contains(B));
					Facts->AddFact(Solved);
				}
				else
				{
					if (!Finish(TEXT("Prerequisite.Work"))) return false;
					const auto HoldPrerequisite = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(&World, TagOf(TEXT("Prerequisite")), TEXT("P"), false);
					const auto HoldB = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(&World, TagOf(TEXT("SecondSource")), TEXT("B"), false);
					if (!HoldPrerequisite.IsValid() || !HoldB.IsValid() || !Finish(TEXT("FirstSource.Work")) || !Finish(TEXT("SecondSource.Work"))) return false;
					Verify.TestEqual(TEXT("A is deferred and B is parked before capture"), Arrivals(), 0);
					const auto Snapshot = USimpleQuestBlueprintLibrary::CaptureQuestState(&World);
					Verify.TestTrue(TEXT("Capture leaves no armed receiver behind"), Snapshot.DeferredActivations.IsEmpty());
					USimpleQuestBlueprintLibrary::CaptureQuestState(&World);
				}
				return Verify.TestEqual(TEXT("Each original arrival enters once"), Arrivals(), 2)
					&& Verify.TestTrue(TEXT("Each source reached its own target"), State->GetAllEntries().Contains(A) && State->GetAllEntries().Contains(B));
			});
		}
		return false;
	}
};

struct FCheckpointScenario : FDeferredEntry
{
	using FDeferredEntry::FDeferredEntry;

	bool Check()
	{
		FQuestlineGraphCompiler Compiler;
		if (!CompileReceiver(Compiler)) return false;
		const FGameplayTag A = TagOf(TEXT("Receiver.Target"));
		const FGameplayTag B = TagOf(TEXT("Receiver.OtherTarget"));
		const bool bCaptureDuringBlock = Mode == ECase::CaptureWaitsForBlockAndDeactivate;
		const bool bRenameSavedCompletion = Mode == ECase::DeferredCompletionAfterRename || Mode == ECase::DeferredCompletionAfterRenameInQuestlinePath;
		const bool bCaptureDuringRestore = Mode == ECase::CaptureWaitsForRestore;
		const bool bHeld = Mode == ECase::HeldEntryOrder;
		const bool bLegacyDeferred = Mode == ECase::DeferredEntryLegacy;
		if (bCaptureDuringBlock)
		{
			FSimpleQuestSaveSnapshot Settled;
			if (!WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
			{
				USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
				const FGameplayTag StepTag = TagOf(TEXT("FirstSource.Work"));
				auto* Facts = Instance.GetSubsystem<UWorldStateSubsystem>();
				bool bObservedBlockedLiveStep = false;
				const FDelegateHandle Handle = Facts->OnAnyFactChanged.AddLambda([&]
				{
					if (bObservedBlockedLiveStep || !FQuestLifecycleQuery::IsBlocked(Facts, StepTag)
						|| !ActiveStep(World, TEXT("FirstSource.Work"))) return;
					bObservedBlockedLiveStep = true;
					FSimpleQuestSaveSnapshot Partial;
					Verify.TestEqual(TEXT("An observer cannot save between Block and Deactivate"),
						USimpleQuestBlueprintLibrary::TryCaptureQuestState(&World, Partial), EQuestSnapshotCaptureResult::Busy);
				});
				ON_SCOPE_EXIT { Facts->OnAnyFactChanged.Remove(Handle); };
				USimpleQuestBlueprintLibrary::SetQuestBlocked(&World, StepTag, FQuestEventPayload{}, true);
				Verify.TestTrue(TEXT("The fact observer sees both phases of the command"), bObservedBlockedLiveStep);
				Verify.TestNull(TEXT("The command deactivates the blocked objective"), ActiveStep(World, TEXT("FirstSource.Work")));
				return Verify.TestEqual(TEXT("The completed command can be saved normally"),
					USimpleQuestBlueprintLibrary::TryCaptureQuestState(&World, Settled), EQuestSnapshotCaptureResult::Captured);
			})) return false;
			return WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
			{
				USimpleQuestBlueprintLibrary::RestoreQuestState(&World, Settled);
				Verify.TestTrue(TEXT("The blocked state survives"), FQuestLifecycleQuery::IsBlocked(
					Instance.GetSubsystem<UWorldStateSubsystem>(), TagOf(TEXT("FirstSource.Work"))));
				Verify.TestNull(TEXT("Restore does not resurrect the blocked objective"), ActiveStep(World, TEXT("FirstSource.Work")));
				return Verify.TestNotNull(TEXT("The other objective stays active"), ActiveStep(World, TEXT("SecondSource.Work")));
			});
		}
		if (bSaveDeferredCompletion)
		{
			TArray<uint8> Bytes;
			if (!WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
			{
				FQuestObjectiveActivationParams Params;
				if (bSaveFromFinalProgress) Params.Config.NumElementsRequired = 1;
				USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph, Params);
				auto* Work = Cast<UCountingQuestObjective>(ActiveStep(World, TEXT("FirstSource.Work")));
				if (bSaveFromFinalProgress)
				{
					TStrongObjectPtr<UQuestEditingProgressObserver> Observer(NewObject<UQuestEditingProgressObserver>());
					Observer->OnProgress = [&]
					{
						FSimpleQuestSaveSnapshot Partial;
						Verify.TestEqual(TEXT("The last progress callback cannot save before completion"),
							USimpleQuestBlueprintLibrary::TryCaptureQuestState(&World, Partial), EQuestSnapshotCaptureResult::Busy);
					};
					Instance.GetSubsystem<USignalSubsystem>()->SubscribeMessage(TagOf(TEXT("FirstSource.Work")), Observer.Get(),
						&UQuestEditingProgressObserver::Observe, FSignalRoutingDefaults::ExactOnly);
					auto* Counting = Cast<UQuestEditingObjectiveProbe>(Work);
					if (!Counting || !Counting->CompleteByAddingProgress(Solved)
						|| !Verify.TestEqual(TEXT("The last progress callback ran"), Observer->Reports, 1)) return false;
				}
				else if (!CompleteInstance(Work, Solved)) return false;
				Verify.TestNull(TEXT("The successor waits for the completion prerequisite"), ActiveStep(World, TEXT("Receiver.Target")));
				auto Snapshot = USimpleQuestBlueprintLibrary::CaptureQuestState(&World);
				Verify.TestEqual(TEXT("The snapshot contains the accepted completion"), Snapshot.DeferredCompletions.Num(), 1);
				FMemoryWriter Writer(Bytes, true);
				const bool bTransferred = Transfer(Writer, Snapshot);
				Instance.GetSubsystem<UWorldStateSubsystem>()->AddFact(Solved);
				return Verify.TestFalse(TEXT("Write the accepted completion to bytes"), !bTransferred)
					&& Verify.TestNotNull(TEXT("The prerequisite starts the successor in the original world"), ActiveStep(World, TEXT("Receiver.Target")));
			})) return false;
			TSet<FName> RedirectSources;
			ON_SCOPE_EXIT { FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects(RedirectSources); };
			if (bRenameSavedCompletion)
			{
				DeferredStep->NodeLabel = INVTEXT("RenamedWork");
				if (!Verify.TestTrue(TEXT("Compile the renamed Step without changing its GUID"), Compiler.Compile(Fixture.Graph))) return false;
				for (const auto& [From, To] : Compiler.GetDetectedRenames()) RedirectSources.Add(From);
			}
			return WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
			{
				FSimpleQuestSaveSnapshot Snapshot;
				FMemoryReader Reader(Bytes, true);
				const bool bTransferred = Transfer(Reader, Snapshot);
				if (!Verify.TestFalse(TEXT("Read the saved completion in a fresh world"), !bTransferred)) return false;
				USimpleQuestBlueprintLibrary::RestoreQuestState(&World, Snapshot);
				USimpleQuestBlueprintLibrary::RestoreQuestline(&World, Fixture.Graph);
				Verify.TestNull(TEXT("Restore does not resurrect a completed objective"), ActiveStep(World,
					bRenameSavedCompletion ? TEXT("FirstSource.RenamedWork") : TEXT("FirstSource.Work")));
				Verify.TestNull(TEXT("The successor still waits for its prerequisite"), ActiveStep(World, TEXT("Receiver.Target")));
				Instance.GetSubsystem<UWorldStateSubsystem>()->AddFact(Solved);
				const auto* Record = Instance.GetSubsystem<UQuestStateSubsystem>()->GetAllEntries().Find(A);
				return Verify.TestTrue(TEXT("The restored completion starts its successor once without another interaction"),
					ActiveStep(World, TEXT("Receiver.Target")) && Record && Record->History.Num() == 1);
			});
		}
		if (bCaptureDuringRestore)
		{
			FSimpleQuestSaveSnapshot BeforeRestore, AfterRestore;
			if (!WithEntryTestWorld(Verify, [&](UGameInstance&, UWorld& World)
			{
				USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
				if (!CompleteInstance(ActiveStep(World, TEXT("SecondSource.Work")), Solved)
					|| !CompleteInstance(ActiveStep(World, TEXT("FirstSource.Work")), Solved)) return false;
				return USimpleQuestBlueprintLibrary::TryCaptureQuestState(&World, BeforeRestore) == EQuestSnapshotCaptureResult::Captured;
			})) return false;
			if (!WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
			{
				auto* State = Instance.GetSubsystem<UQuestStateSubsystem>();
				bool bRegistryNotified = false;
				const FDelegateHandle Handle = State->OnAnyRegistryChanged.AddLambda([&]
				{
					if (bRegistryNotified) return;
					bRegistryNotified = true;
					FSimpleQuestSaveSnapshot Partial;
					Verify.TestEqual(TEXT("The registry observer cannot capture a partial restore"),
						USimpleQuestBlueprintLibrary::TryCaptureQuestState(&World, Partial), EQuestSnapshotCaptureResult::Busy);
					Verify.TestEqual(TEXT("An incomplete snapshot is invalid"), Partial.Version, FSimpleQuestSaveSnapshot::InvalidVersion);
				});
				ON_SCOPE_EXIT { State->OnAnyRegistryChanged.Remove(Handle); };
				USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(&World, BeforeRestore);
				Verify.TestTrue(TEXT("Restore notified the observer"), bRegistryNotified);
				Verify.TestEqual(TEXT("Capture stays busy until the graphs are rebuilt"),
					USimpleQuestBlueprintLibrary::TryCaptureQuestState(&World, AfterRestore), EQuestSnapshotCaptureResult::Busy);
				USimpleQuestBlueprintLibrary::RestoreQuestGraphs(&World);
				return Verify.TestEqual(TEXT("Capture succeeds after the restore batch"),
					USimpleQuestBlueprintLibrary::TryCaptureQuestState(&World, AfterRestore), EQuestSnapshotCaptureResult::Captured);
			})) return false;
			return WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
			{
				USimpleQuestBlueprintLibrary::RestoreQuestState(&World, AfterRestore);
				Instance.GetSubsystem<UWorldStateSubsystem>()->AddFact(Solved);
				const auto& Entries = Instance.GetSubsystem<UQuestStateSubsystem>()->GetAllEntries();
				const auto* ArrivalA = Entries.Find(A);
				const auto* ArrivalB = Entries.Find(B);
				return Verify.TestTrue(TEXT("The next save restores B before A and delivers each once"),
					ArrivalA && ArrivalB && ArrivalA->History.Num() == 1 && ArrivalB->History.Num() == 1
					&& ArrivalB->History[0].EntrySequence < ArrivalA->History[0].EntrySequence);
			});
		}
		if (Mode == ECase::CaptureWaitsForRelease) return Release(Compiler, false);
		if (bCancelled)
		{
			return WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
			{
				auto* Facts = Instance.GetSubsystem<UWorldStateSubsystem>();
				auto* State = Instance.GetSubsystem<UQuestStateSubsystem>();
				if (!Facts || !State) return false;

				USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
				const auto Active = [&](FGameplayTag QuestTag)
				{
					return USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, QuestTag);
				};
				Facts->AddFact(Solved);
				if (!Verify.TestTrue(TEXT("B enters the receiver and its target stays live"),
					CompleteInstance(Active(TagOf(TEXT("SecondSource.Work"))), Solved) && Active(B))) return false;

				Facts->RemoveFact(Solved);
				if (!Verify.TestTrue(TEXT("A is blocked while waiting on the receiver's prerequisite"),
					CompleteInstance(Active(TagOf(TEXT("FirstSource.Work"))), Solved) && !Active(A))) return false;

				const FGameplayTag ReceiverTag = TagOf(TEXT("Receiver"));
				USimpleQuestBlueprintLibrary::DeactivateQuest(&World, ReceiverTag);
				Facts->AddFact(Solved);
				if (!Verify.TestTrue(TEXT("Satisfying the prerequisite after cancellation starts neither target"), !Active(A) && !Active(B))) return false;
				if (!Verify.TestTrue(TEXT("The third source produces a fresh signal"),
					CompleteInstance(Active(TagOf(TEXT("ThirdSource.Work"))), Solved))) return false;
				const FQuestEntryRecord* BRecord = State->GetAllEntries().Find(B);
				return Verify.TestFalse(TEXT("The cancelled arrival from A was never delivered"), State->GetAllEntries().Contains(A))
					&& Verify.TestTrue(TEXT("B is delivered once again after the new activation"), Active(B) && BRecord && BRecord->History.Num() == 2);
			});
		}

		if (bHeld)
		{
			return WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
			{
				auto* Facts = Instance.GetSubsystem<UWorldStateSubsystem>();
				auto* State = Instance.GetSubsystem<UQuestStateSubsystem>();
				if (!Facts || !State) return false;
				USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
				const auto Hold = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(&World, TagOf(TEXT("FirstSource")), TEXT("Cutscene"), true);
				if (!Verify.TestTrue(TEXT("A completes under a hold while B reaches the blocked Receiver via Forward"),
					Hold.IsValid() && CompleteInstance(ActiveStep(World, TEXT("FirstSource.Work")), Solved)
					&& CompleteInstance(ActiveStep(World, TEXT("SecondSource.Work")), Solved))) return false;
				USimpleQuestBlueprintLibrary::ReleaseQuestAdvancement(&World, Hold);
				Facts->AddFact(Solved);
				const auto* ArrivalA = State->GetAllEntries().Find(A);
				const auto* ArrivalB = State->GetAllEntries().Find(B);
				return Verify.TestTrue(TEXT("Hold replay preserved A's own route and B's earlier arrival"),
					ArrivalA && ArrivalA->History.Num() == 1 && ArrivalB && ArrivalB->History.Num() == 1
					&& ArrivalB->History[0].EntrySequence < ArrivalA->History[0].EntrySequence);
			});
		}

		TArray<uint8> Bytes;
		const bool bCaptured = WithEntryTestWorld(Verify, [&](UGameInstance&, UWorld& World)
		{
			USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
			auto Finish = [&](const TCHAR* Path)
			{
				return CompleteInstance(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, TagOf(Path)), Solved);
			};
			// Start B first. A sort by authoring order or tag name would reverse the intended delivery.
			if (!Verify.TestTrue(TEXT("Finish B and then A while both targets are blocked"),
				Finish(TEXT("SecondSource.Work")) && (bLegacyDeferred || Finish(TEXT("FirstSource.Work")))
				&& !USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, A)
				&& !USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, B))) return false;
			FSimpleQuestSaveSnapshot Snapshot = USimpleQuestBlueprintLibrary::CaptureQuestState(&World);
			if (!Verify.TestEqual(TEXT("Exactly one receiver is armed"), Snapshot.DeferredActivations.Num(), 1)) return false;
			if (bLegacyDeferred)
			{
				const auto* Node = Fixture.Graph->GetCompiledNodes().FindRef(TagOf(TEXT("Receiver")).GetTagName()).Get();
				if (!Node) return false;
				const auto LegacyContext = Snapshot.DeferredActivations.CreateConstIterator().Value();
				Snapshot.DeferredActivations.Reset();
				Snapshot.DeferredActivations.Add(Node->GetQuestGuid(), LegacyContext);
				Snapshot.DeferredEntryQueues.Reset();
				Snapshot.Version = 1;
				Snapshot.RequiredPlacements.Reset();
			}
			FMemoryWriter Writer(Bytes);
			const bool bTransferred = Transfer(Writer, Snapshot);
			return Verify.TestFalse(TEXT("Write the snapshot to bytes"), !bTransferred);
		});
		if (!bCaptured) return false;
		return WithEntryTestWorld(Verify, [&](UGameInstance& Instance, UWorld& World)
		{
			FSimpleQuestSaveSnapshot Snapshot;
			FMemoryReader Reader(Bytes);
			const bool bTransferred = Transfer(Reader, Snapshot);
			if (!Verify.TestFalse(TEXT("Read the snapshot independently in the fresh world"), !bTransferred)) return false;
			USimpleQuestBlueprintLibrary::RestoreQuestState(&World, Snapshot);
			auto* Facts = Instance.GetSubsystem<UWorldStateSubsystem>();
			auto* State = Instance.GetSubsystem<UQuestStateSubsystem>();
			if (!Verify.TestTrue(TEXT("Restored world still waits for the fact"),
				Facts && State && !Facts->HasFact(Solved) && !State->GetAllEntries().Contains(A) && !State->GetAllEntries().Contains(B)))
				return false;
			Facts->AddFact(Solved);
			const auto* ArrivalB = State->GetAllEntries().Find(B);
			const auto* ArrivalA = State->GetAllEntries().Find(A);
			const bool bOneB = Verify.TestTrue(TEXT("B is delivered to its own target once"), ArrivalB && ArrivalB->History.Num() == 1);
			if (bLegacyDeferred)
				return Verify.TestNull(TEXT("An older save restores only the signal it captured"), ArrivalA) && bOneB;
			const bool bOneA = Verify.TestTrue(TEXT("A is delivered independently once"), ArrivalA && ArrivalA->History.Num() == 1);
			return bOneB && bOneA && Verify.TestTrue(TEXT("Entry signals arrive in the captured order"),
				ArrivalB->History[0].EntrySequence < ArrivalA->History[0].EntrySequence);
		});
	}
};

struct FEditorScenario : FEntryGraph
{
	using FEntryGraph::FEntryGraph;

	bool Check()
	{
		const bool bApply = Mode == ECase::ApplyFree || Mode == ECase::ApplyWired || Mode == ECase::ApplyAmbiguousCreate;
		const bool bAmbiguousCreate = Mode == ECase::ApplyAmbiguousCreate;
		const bool bEntered = Mode == ECase::EnteredRoundTrip;
		const bool bThroughForward = Mode == ECase::LinkedPlacementsThroughForward;
		const bool bLegacyDeactivation = Mode == ECase::DeactivatedLegacy;
		const bool bDeactivated = Mode == ECase::DeactivatedOutput || Mode == ECase::DeactivatedLegacy || Mode == ECase::UnavailableWireDestination;
		const bool bUnavailableDestination = Mode == ECase::UnavailableWireDestination;
		const bool bOutcomeToDeactivate = Mode == ECase::OutcomeToDeactivate;
		if (bEntered)
		{
			auto* Ordinary = AddCountingStep(TEXT("Ordinary"));
			auto** Entered = Entry->Pins.FindByPredicate([](const UEdGraphPin* Pin)
			{
				return Pin && Pin->Direction == EGPD_Output && Pin->PinType.PinCategory == TEXT("QuestActivation")
					&& Pin->PinName == TEXT("Entered");
			});
			if (!Verify.TestTrue(TEXT("Author a separate ordinary Entered route"),
				Entered && Inner->GetSchema()->TryCreateConnection(*Entered, Ordinary->FindPinChecked(TEXT("Activate"))))) return false;
		}

		const bool bDetails = Mode == ECase::DetailsExposure;
		if ((bDetails || bApply || bEntered || bDeactivated) && !Verify.TestTrue(TEXT("Hide the second signal before wiring the single visible pin"),
			SetEntryExposure(*Entry, Second->QuestGuid, false))) return false;
		const bool bMove = Mode == ECase::ExternalSourceMoved;
		const FString ExternalFolder = FPackageName::GetLongPackagePath(PackageName);
		const FSoftObjectPath OriginalSource(ExternalFolder + TEXT("/External.External"));
		const FSoftObjectPath MovedSource(ExternalFolder + TEXT("/Moved.Moved"));
		if (bMove)
		{
			auto* Signal = Entry->IncomingSignals.FindByPredicate([&](const FIncomingSignalPinSpec& Spec)
			{
				return Spec.SourceNodeGuid == First->QuestGuid;
			});
			if (!Verify.TestNotNull(TEXT("The linked reference can be represented as a soft path"), Signal)) return false;
			Signal->ParentAsset = OriginalSource;
			Entry->RefreshOutcomePins();
		}
		OriginalPin = PinFor(*First);
		if (!Connect()) return false;
		const FGuid Original = OriginalPin->PinId;
		const auto CheckWire = [&, this](bool bLive)
		{
			const auto* Input = Target->FindPinChecked(TEXT("Activate"));
			const auto* Output = Input->LinkedTo.Num() == 1 ? Input->LinkedTo[0] : nullptr;
			return Verify.TestTrue(TEXT("The same pin keeps both ends of the original wire and the expected active state"),
				Output && Output->PinId == Original && Output->bOrphanedPin == !bLive && Output->LinkedTo.Contains(Input));
		};
		if (bMove)
		{
			FAssetToolsModule::GetModule().Get().RenameReferencingSoftObjectPaths({Fixture.Package}, {{OriginalSource, MovedSource}});
			Verify.TestTrue(TEXT("Unreal updated the soft reference in the signal"), Entry->IncomingSignals.ContainsByPredicate([&](const auto& Spec)
			{
				return Spec.ParentAsset == MovedSource && Spec.SourceNodeGuid == First->QuestGuid;
			}));
			Entry->RefreshOutcomePins();
			CheckWire(true);
			if (!Verify.TestTrue(TEXT("The updated source still owns the original route"), PinFor(*First)
				&& PinFor(*First)->LinkedTo.Contains(TargetInput))) return false;

			const auto* MovedSignal = Entry->IncomingSignals.FindByPredicate([&](const auto& Spec)
			{
				return Spec.ParentAsset == MovedSource && Spec.SourceNodeGuid == First->QuestGuid;
			});
			if (!Verify.TestNotNull(TEXT("Find the moved signal"), MovedSignal)) return false;
			FIncomingSignalPinSpec ReusedSignal = *MovedSignal;
			ReusedSignal.ParentAsset = OriginalSource;
			ReusedSignal.PersistentPinGuid.Invalidate();
			ReusedSignal.CachedSourceLabel = TEXT("ReimportedSource");
			Entry->IncomingSignals.Add(MoveTemp(ReusedSignal));
			Entry->RefreshOutcomePins();
			const auto* ReusedPin = Entry->FindActiveOutcomePin(Entry->IncomingSignals.Last());
			Verify.TestTrue(TEXT("Reusing the old asset path creates a separate unwired pin"),
				ReusedPin && ReusedPin->PinId != Original && ReusedPin->LinkedTo.IsEmpty());
			return CheckWire(true);
		}

		auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
		const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
		FAssetRegistryModule::AssetCreated(Fixture.Graph);
		ON_SCOPE_EXIT
		{
			Editors->CloseAllEditorsForAsset(Fixture.Graph);
			ResetLoaders(Fixture.Package);
			FAssetRegistryModule::PackageDeleted(Fixture.Package);
			IFileManager::Get().Delete(*Filename);
			IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
		};
		auto SaveAndPlay = [&, this](bool bFirstCanReachTarget)
		{
			if (!Editors->OpenEditorForAsset(Fixture.Graph)) return false;
			auto* Toolkit = Editors->FindEditorForAsset(Fixture.Graph, false);
			const auto Save = FInputBindingManager::Get().FindCommandInContext(TEXT("AssetEditor"), TEXT("SaveAsset"));
			const TGuardValue<bool> Unattended(GIsRunningUnattendedScript, true);
			if (!Verify.TestTrue(TEXT("Save from the quest editor"), Toolkit && Save
				&& static_cast<FQuestlineGraphEditor*>(Toolkit)->GetToolkitCommands()->TryExecuteAction(Save.ToSharedRef()))) return false;
			Editors->CloseAllEditorsForAsset(Fixture.Graph);

			UPackage* ReadPackage = CreatePackage(*NewPackageName());
			FLinkerInstancingContext Instancing;
			Instancing.AddPackageMapping(Fixture.Package->GetFName(), ReadPackage->GetFName());
			UPackage* Loaded = LoadPackage(ReadPackage, *PackageName, LOAD_None, nullptr, &Instancing);
			auto* Reopened = Loaded ? FindObjectFast<UQuestlineGraph>(Loaded, Fixture.Graph->GetFName()) : nullptr;
			if (!Verify.TestTrue(TEXT("Read an independent copy from disk"), Reopened && Reopened != Fixture.Graph)) return false;
			ON_SCOPE_EXIT
			{
				ResetLoaders(ReadPackage);
				FAssetRegistryModule::PackageDeleted(ReadPackage);
				Reopened->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_DoNotDirty | REN_NonTransactional);
			};
			if (bApply)
			{
				TArray<UQuestlineNode_Quest*> Quests;
				Reopened->QuestlineEdGraph->GetNodesOfClass(Quests);
				auto** ImportedReceiver = Quests.FindByPredicate([this](const UQuestlineNode_Quest* Quest)
				{
					return Quest->QuestGuid == Receiver->QuestGuid;
				});
				auto* ImportedEntry = ImportedReceiver ? EntryOf((*ImportedReceiver)->GetInnerGraph()) : nullptr;
				if (!Verify.TestTrue(TEXT("Run Import Outcome Pins after opening the saved graph"),
					ImportedEntry && ExecuteEntryMenu(*ImportedEntry, TEXT("ImportOutcomePins")))) return false;
				// The independent disk copy runs beside the original registered asset.
				Reopened->SetQuestlineID(UniqueID + TEXT("_Readback"));
				FQuestlineGraphCompiler Compiler;
				if (!Verify.TestTrue(TEXT("The reopened graph still compiles after refreshing Entry pins"), Compiler.Compile(Reopened))) return false;
			}

			const bool bFirst = PlaysEntryRoute(Verify, *Reopened, Solved, true, bFirstCanReachTarget);
			const bool bSecond = PlaysEntryRoute(Verify, *Reopened, Solved, false, false);
			return bFirst && bSecond;
		};

		if (Mode == ECase::LinkedPlacements || bThroughForward)
		{
			FCompileFixture Parent(*(PackageName + TEXT("_Parent")));
			Parent.Graph->SetQuestlineID(UniqueID + TEXT("_Parent"));
			auto* Outer = Parent.Graph->QuestlineEdGraph.Get();
			for (const TCHAR* Label : {TEXT("Left"), TEXT("Right")})
			{
				auto* Linked = AddNode<UQuestlineNode_LinkedQuestline>(*Outer);
				Linked->NodeLabel = FText::FromString(Label);
				Linked->LinkedGraph = Fixture.Graph;
				Linked->RebuildOutcomePinsFromLinkedGraph();
				if (!Wire(EntryOf(Outer), TEXT("Entered"), Linked)) return false;
			}
			FQuestlineGraphCompiler Compiler;
			if (!Verify.TestTrue(TEXT("Compile the two placements and standalone asset"),
				Compiler.Compile(Parent.Graph) && Compiler.Compile(Fixture.Graph))) return false;
			const bool bLeft = PlaysEntryRoute(Verify, *Parent.Graph, Solved, true, true, TEXT("Left."), TEXT("Right"));
			const bool bRight = PlaysEntryRoute(Verify, *Parent.Graph, Solved, true, true, TEXT("Right."), TEXT("Left"));
			return SaveAndPlay(true) && bLeft && bRight;
		}

		UQuestlineNode_Step* ActivateOnDeactivation = nullptr;
		if (bDeactivated)
		{
			auto* Property = FindFProperty<FBoolProperty>(UQuestlineNode_Entry::StaticClass(), TEXT("bShowDeactivationPins"));
			if (!Property) return false;
			for (bool bShow : {true, false, true})
			{
				Entry->PreEditChange(Property);
				Property->SetPropertyValue_InContainer(Entry, bShow);
				FPropertyChangedEvent Changed(Property);
				Entry->PostEditChangeProperty(Changed);
				CheckWire(true);
				Verify.TestEqual(TEXT("Only the deactivation exit follows its toggle"), Entry->Pins.ContainsByPredicate([](const UEdGraphPin* Pin)
				{
					return Pin && Pin->PinType.PinCategory == TEXT("QuestDeactivated") && !Pin->bOrphanedPin;
				}), bShow);
			}
			auto** Output = Entry->Pins.FindByPredicate([](const UEdGraphPin* Pin)
			{
				return Pin && Pin->Direction == EGPD_Output && Pin->PinType.PinCategory == TEXT("QuestDeactivated");
			});
			auto* Start = AddNode<UQuestlineNode_Step>(*Inner);
			ActivateOnDeactivation = Start;
			auto* Stop = AddNode<UQuestlineNode_Step>(*Inner);
			Start->NodeLabel = FText::FromString(TEXT("StartOnDeactivation"));
			Stop->NodeLabel = FText::FromString(TEXT("StopOnDeactivation"));
			for (auto* Step : { Start, Stop })
			{
				Step->ObjectiveClass = UCountingQuestObjective::StaticClass();
				if (Step != Start || !bUnavailableDestination) Step->EnsureDeactivationPinsForAutowire();
			}
			if (!Verify.TestTrue(TEXT("Author both destinations of the deactivation output"),
				Output && Inner->GetSchema()->TryCreateConnection(*Output, Start->FindPinChecked(TEXT("Activate")))
				&& Inner->GetSchema()->TryCreateConnection(*Output, Stop->FindPinChecked(TEXT("Deactivate"))))) return false;
		}

		if (bOutcomeToDeactivate)
		{
			auto* Stop = AddNode<UQuestlineNode_Step>(*Inner);
			Stop->ObjectiveClass = UCountingQuestObjective::StaticClass();
			Stop->NodeLabel = FText::FromString(TEXT("StopOnOutcome"));
			Stop->EnsureDeactivationPinsForAutowire();
			if (!Verify.TestTrue(TEXT("B starts the step that A's qualified outcome will stop"),
				PinFor(*Second) && Inner->GetSchema()->TryCreateConnection(PinFor(*Second), Stop->FindPinChecked(TEXT("Activate")))
				&& Inner->GetSchema()->TryCreateConnection(OriginalPin, Stop->FindPinChecked(TEXT("Deactivate"))))) return false;
		}

		if (bApply || bEntered || bDeactivated || bOutcomeToDeactivate)
		{
			PrepareEntryExport(*Root);
			if (bAmbiguousCreate && !Verify.TestTrue(TEXT("Expose both owners before export"),
				SetEntryExposure(*Entry, Second->QuestGuid, true))) return false;

			auto& Module = ISimpleQuestEditorModule::Get();
			TMap<FString, FString> Files;
			TArray<FString> Warnings;
			FString Error;
			if (!Verify.TestTrue(TEXT("Export the authored graph"), Module.ExportQuestline(Fixture.Graph, Format, nullptr, Files, Warnings, Error)))
			{
				Verify.AddError(Error);
				return false;
			}
			if (bAmbiguousCreate)
			{
				const FString PreviousKey = Entry->QuestGuid.ToString(EGuidFormats::Digits);
				const FString NewKey = FGuid::NewGuid().ToString(EGuidFormats::Digits);
				const FString QualifiedEdge = FString::Printf(TEXT("outcome(%s)"), *PinFor(*First)->PinName.ToString());
				int32 ChangedKeys = 0;
				int32 ChangedWires = 0;
				for (auto& [Name, Text] : Files)
				{
					ChangedKeys += Text.ReplaceInline(*PreviousKey, *NewKey, ESearchCase::IgnoreCase);
					ChangedWires += Text.ReplaceInline(*QualifiedEdge, TEXT("outcome(Solved)"), ESearchCase::CaseSensitive);
				}
				if (!Verify.TestTrue(TEXT("Export requests a new Entry with an ambiguous outcome"), ChangedKeys >= 2 && ChangedWires == 1))
					return false;

				FQuestInPlacePlan Plan, Applied;
				if (!Verify.TestTrue(TEXT("Read the replacement from the exported data"),
					Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, Plan, Error))) return false;
				Verify.TestTrue(TEXT("Refuse an ambiguous pin before the replacement is applied"), !Plan.Refusals.IsEmpty());
				Verify.TestTrue(TEXT("Apply reports the refusal even with orphan deletion enabled"),
					Module.ApplyInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, true, Plan, Applied, Error)
					&& !Applied.Refusals.IsEmpty());
				Verify.TestTrue(TEXT("The original Entry stays in the graph"), Inner->Nodes.Contains(Entry));
				return CheckWire(true);
			}

			if (bLegacyDeactivation || bUnavailableDestination)
			{
				int32 ChangedActivationCount = 0;
				for (auto& [Name, Text] : Files)
				{
					// v0.9.2 only exported the output category. The explicit alternative requests a missing input.
					ChangedActivationCount += Text.ReplaceInline(TEXT("on-deactivated-activate(Deactivated)"),
						bLegacyDeactivation ? TEXT("deactivates(Deactivated)") : TEXT("on-deactivated-deactivate(Deactivated)"));
					if (bLegacyDeactivation)
						Text.ReplaceInline(TEXT("on-deactivated-deactivate(Deactivated)"), TEXT("deactivates(Deactivated)"));
				}
				if (!Verify.TestEqual(TEXT("The source changes only the intended activation wire"), ChangedActivationCount, 1)) return false;
				auto* ActivateInput = ActivateOnDeactivation->FindPinChecked(TEXT("Activate"), EGPD_Input);
				if (!Verify.TestEqual(TEXT("One live deactivation output is connected to Activate"), ActivateInput->LinkedTo.Num(), 1)) return false;
				const auto* OriginalOutput = ActivateInput->LinkedTo[0];
				FQuestInPlacePlan Plan, Applied;
				if (!Verify.TestTrue(TEXT("Read the source data before editing"),
					Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, Plan, Error))) return false;
				Verify.TestTrue(TEXT("Apply detects the ambiguous or unavailable destination before editing"), !Plan.Refusals.IsEmpty());
				Verify.TestTrue(TEXT("Apply reports why the requested wire cannot replace the live route"),
					Module.ApplyInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, true, Plan, Applied, Error)
					&& !Applied.Refusals.IsEmpty());
				return Verify.TestTrue(TEXT("The refused file leaves the live Activate wire in place"),
					ActivateInput->LinkedTo.Num() == 1 && ActivateInput->LinkedTo[0] == OriginalOutput);
			}

			if (bEntered || bDeactivated || bOutcomeToDeactivate)
			{
				if (bDeactivated || bOutcomeToDeactivate)
				{
					FQuestInPlacePlan Unchanged;
					Verify.TestTrue(TEXT("Both explicit destinations compare unchanged against the live graph"),
						Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, Unchanged, Error)
						&& Unchanged.Refusals.IsEmpty() && Unchanged.AddedEdges.IsEmpty() && Unchanged.RemovedEdges.IsEmpty());
				}
				Fixture.Graph->SetQuestlineID(UniqueID + TEXT("_Source"));
				FString ImportedPath;
				if (!Verify.TestTrue(TEXT("Import a separate new asset"), Module.ImportQuestline(Files, Format,
					TEXT("/Game/SimpleQuestAutomation/") + UniqueID + TEXT("_Imported"), nullptr, ImportedPath, Warnings, Error)))
				{
					Verify.AddError(Error);
					return false;
				}
				TStrongObjectPtr<UQuestlineGraph> Imported(LoadObject<UQuestlineGraph>(nullptr, *ImportedPath));
				if (!Verify.TestNotNull(TEXT("Open the imported asset"), Imported.Get())) return false;
				ON_SCOPE_EXIT
				{
					auto* Package = Imported->GetPackage();
					const FString File = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
					ResetLoaders(Package);
					FAssetRegistryModule::PackageDeleted(Package);
					IFileManager::Get().Delete(*File);
					IFileManager::Get().DeleteDirectory(*FPaths::GetPath(File));
					Imported->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_DoNotDirty | REN_NonTransactional);
				};
				if (bDeactivated || bOutcomeToDeactivate)
				{
					TArray<UQuestlineNode_Quest*> Containers;
					Imported->QuestlineEdGraph->GetNodesOfClass(Containers);
					auto** FoundReceiver = Containers.FindByPredicate([](const UQuestlineNode_Quest* Quest)
					{
						return Quest->NodeLabel.ToString() == TEXT("Receiver");
					});
					if (!Verify.TestTrue(TEXT("Find the imported receiver"), FoundReceiver && (*FoundReceiver)->GetInnerGraph())) return false;
					TArray<UQuestlineNode_Step*> Steps;
					(*FoundReceiver)->GetInnerGraph()->GetNodesOfClass(Steps);
					const TArray<TPair<FString, FName>> ExpectedRoutes = bOutcomeToDeactivate
						? TArray<TPair<FString, FName>>{{TEXT("Target"), TEXT("Activate")}, {TEXT("StopOnOutcome"), TEXT("Deactivate")}}
						: TArray<TPair<FString, FName>>{{TEXT("StartOnDeactivation"), TEXT("Activate")}, {TEXT("StopOnDeactivation"), TEXT("Deactivate")}};
					const FName OutputCategory = bOutcomeToDeactivate ? TEXT("QuestOutcome") : TEXT("QuestDeactivated");
					for (const auto& [Label, Input] : ExpectedRoutes)
					{
						auto** Step = Steps.FindByPredicate([&Label](const UQuestlineNode_Step* Candidate)
						{
							return Candidate->NodeLabel.ToString() == Label;
						});
						const auto* Pin = Step ? (*Step)->FindPin(Input, EGPD_Input) : nullptr;
						Verify.TestTrue(*FString::Printf(TEXT("%s keeps input %s"), *Label, *Input.ToString()),
							Pin && Pin->LinkedTo.Num() == 1 && Pin->LinkedTo[0]->PinType.PinCategory == OutputCategory);
					}
					if (!bOutcomeToDeactivate) return true;

					return WithEntryTestWorld(Verify, [&](UGameInstance&, UWorld& World)
					{
						const auto Active = [&](const TCHAR* Path)
						{
							const FGameplayTag Tag = FGameplayTag::RequestGameplayTag(
								FName(Imported->GetCompiledIdentityTag().ToString() + TEXT(".") + Path), false);
							return USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, Tag);
						};
						USimpleQuestBlueprintLibrary::StartQuestline(&World, Imported.Get());
						if (!Verify.TestTrue(TEXT("B starts the imported objective"), CompleteInstance(Active(TEXT("SecondSource.Work")), Solved)
							&& Active(TEXT("Receiver.StopOnOutcome")))) return false;
						return Verify.TestTrue(TEXT("A stops the objective and still starts its ordinary target"),
							CompleteInstance(Active(TEXT("FirstSource.Work")), Solved) && !Active(TEXT("Receiver.StopOnOutcome"))
							&& Active(TEXT("Receiver.Target")));
					});
				}

				const bool bA = PlaysEntryRoute(Verify, *Imported, Solved, true, true, FString(), nullptr, true);
				const bool bB = PlaysEntryRoute(Verify, *Imported, Solved, false, false, FString(), nullptr, true);
				return bA && bB;
			}

			Inner->GetSchema()->BreakSinglePinLink(OriginalPin, TargetInput);
			if (!Verify.TestTrue(TEXT("Swap which owner is represented by the only visible pin"),
				SetEntryExposure(*Entry, First->QuestGuid, false) && SetEntryExposure(*Entry, Second->QuestGuid, true))) return false;
			const bool bWired = (Mode == ECase::ApplyWired);
			if (bWired && !Verify.TestTrue(TEXT("Second source already wired to the same target"),
				Inner->GetSchema()->TryCreateConnection(PinFor(*Second), TargetInput))) return false;

			FQuestInPlacePlan Plan, Applied;
			{
				const FScopedTransaction Transaction(FText::FromString(TEXT("Apply exported Entry signals")));
				if (!Verify.TestTrue(TEXT("Apply the original export through the Source Data pipeline"),
					Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, Plan, Error)
					&& Module.ApplyInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, false, Plan, Applied, Error)))
				{
					Verify.AddError(Error);
					return false;
				}
			}
			auto CheckOwner = [&](const UEdGraphPin* Expected)
			{
				const auto& Connections = Target->FindPinChecked(TEXT("Activate"))->LinkedTo;
				return Expected ? Connections.Num() == 1 && Connections[0] == Expected : Connections.IsEmpty();
			};
			Verify.TestTrue(TEXT("Apply replaces the same label with the right owner"), PinFor(*First) && CheckOwner(PinFor(*First)));
			Verify.TestTrue(TEXT("Undo Apply restores the original edit"), GEditor->UndoTransaction() && CheckOwner(bWired ? PinFor(*Second) : nullptr));
			Verify.TestTrue(TEXT("Redo Apply restores the exported signal and connection"), GEditor->RedoTransaction() && PinFor(*First) && CheckOwner(PinFor(*First)));
			Verify.TestTrue(TEXT("Import Outcome Pins can run again without reassigning the wire"), Import());
			const auto* Current = PinFor(*First);
			Verify.TestTrue(TEXT("The imported route remains on the first source when both are visible"), Current && CheckOwner(Current));
			return SaveAndPlay(true);
		}

		if (bDetails)
		{
			if (!Verify.TestTrue(TEXT("Hide the first source, then expose the second in Details"),
				SetEntryExposure(*Entry, First->QuestGuid, false) && SetEntryExposure(*Entry, Second->QuestGuid, true))) return false;
			CheckWire(false);
			Verify.TestTrue(TEXT("Undo both property edits"), GEditor->UndoTransaction() && GEditor->UndoTransaction());
			CheckWire(true);
			Verify.TestTrue(TEXT("Redo both property edits"), GEditor->RedoTransaction() && GEditor->RedoTransaction());
			CheckWire(false);
			SaveAndPlay(false);
			if (!Verify.TestTrue(TEXT("Show the original source again"), SetEntryExposure(*Entry, First->QuestGuid, true))) return false;
		}
		else if (Mode == ECase::ClearUnused)
		{
			if (!Verify.TestTrue(TEXT("Clear unused pins through the Entry menu"), ExecuteEntryMenu(*Entry, TEXT("ClearUnusedIncomingPins")))) return false;
			CheckWire(true);
			Verify.TestTrue(TEXT("Undo Clear Unused"), GEditor->UndoTransaction());
			CheckWire(true);
			Verify.TestTrue(TEXT("Redo Clear Unused"), GEditor->RedoTransaction());
		}
		else
		{
			for (auto* Source : { First, Second })
			{
				Root->GetSchema()->BreakSinglePinLink(Source->FindPinChecked(Solved.GetTagName()), Receiver->FindPinChecked(TEXT("Activate")));
			}
			if (!Verify.TestTrue(TEXT("Import after unplugging both sources"), Import())) return false;
			CheckWire(false);
			Verify.TestTrue(TEXT("Undo Import while the sources are disconnected"), GEditor->UndoTransaction());
			CheckWire(true);
			Verify.TestTrue(TEXT("Redo Import while the sources are disconnected"), GEditor->RedoTransaction());
			CheckWire(false);
			if (!Verify.TestTrue(TEXT("Restore both sources and import them"),
				Wire(First, Solved.GetTagName(), Receiver) && Wire(Second, Solved.GetTagName(), Receiver) && Import())) return false;
			CheckWire(true);
			Verify.TestTrue(TEXT("Undo the second Import"), GEditor->UndoTransaction());
			CheckWire(false);
			Verify.TestTrue(TEXT("Redo the second Import"), GEditor->RedoTransaction());
		}
		CheckWire(true);
		return SaveAndPlay(true);
	}
};

void Register(TConstArrayView<FExample> Examples, TArray<FString>& Names, TArray<FString>& Commands)
{
	for (const auto& Example : Examples)
	{
		Names.Add(Example.Label);
		Commands.Add(Example.Label);
	}
}

template<typename TScenario>
bool Run(FAutomationTestBase& Test, TConstArrayView<FExample> Examples, const FString& Label)
{
	const auto* Example = Examples.FindByPredicate([&](const FExample& Item) { return Label == Item.Label; });
	if (!Test.TestNotNull(TEXT("The scenario has a registered setup"), Example)) return false;
	TScenario Scenario(Test, *Example);
	return Scenario.Build() && Scenario.Check();
}
}

class FQuestEntryEditorContract : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Label);
};

bool FQuestEntryEditorContract::RunVariant(const FString& Label)
{
	return QuestEntryTests::Run<QuestEntryTests::FEditorScenario>(*this, QuestEntryTests::EditorCases, Label);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_ApplyJsonAmbiguousCreate, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.ApplyJsonAmbiguousCreate", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_ApplyJsonAmbiguousCreate::RunTest(const FString&)
{
	return RunVariant(TEXT("ApplyJsonAmbiguousCreate"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_ApplyJsonFree, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.ApplyJsonFree", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_ApplyJsonFree::RunTest(const FString&)
{
	return RunVariant(TEXT("ApplyJsonFree"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_ApplyJsonWired, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.ApplyJsonWired", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_ApplyJsonWired::RunTest(const FString&)
{
	return RunVariant(TEXT("ApplyJsonWired"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_ApplyTsvAmbiguousCreate, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.ApplyTsvAmbiguousCreate", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_ApplyTsvAmbiguousCreate::RunTest(const FString&)
{
	return RunVariant(TEXT("ApplyTsvAmbiguousCreate"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_ApplyTsvFree, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.ApplyTsvFree", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_ApplyTsvFree::RunTest(const FString&)
{
	return RunVariant(TEXT("ApplyTsvFree"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_ApplyTsvWired, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.ApplyTsvWired", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_ApplyTsvWired::RunTest(const FString&)
{
	return RunVariant(TEXT("ApplyTsvWired"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_ClearUnused, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.ClearUnused", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_ClearUnused::RunTest(const FString&)
{
	return RunVariant(TEXT("ClearUnused"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_DeactivatedLegacyJson, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.DeactivatedLegacyJson", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_DeactivatedLegacyJson::RunTest(const FString&)
{
	return RunVariant(TEXT("DeactivatedLegacyJson"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_DeactivatedLegacyTsv, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.DeactivatedLegacyTsv", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_DeactivatedLegacyTsv::RunTest(const FString&)
{
	return RunVariant(TEXT("DeactivatedLegacyTsv"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_DeactivatedOutput, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.DeactivatedOutput", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_DeactivatedOutput::RunTest(const FString&)
{
	return RunVariant(TEXT("DeactivatedOutput"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_DetailsExposure, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.DetailsExposure", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_DetailsExposure::RunTest(const FString&)
{
	return RunVariant(TEXT("DetailsExposure"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_EnteredRoundTrip, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.EnteredRoundTrip", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_EnteredRoundTrip::RunTest(const FString&)
{
	return RunVariant(TEXT("EnteredRoundTrip"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_ExternalSourceMoved, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.ExternalSourceMoved", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_ExternalSourceMoved::RunTest(const FString&)
{
	return RunVariant(TEXT("ExternalSourceMoved"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_ImportReturnedSources, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.ImportReturnedSources", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_ImportReturnedSources::RunTest(const FString&)
{
	return RunVariant(TEXT("ImportReturnedSources"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_LinkedPlacements, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.LinkedPlacements", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_LinkedPlacements::RunTest(const FString&)
{
	return RunVariant(TEXT("LinkedPlacements"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_LinkedPlacementsThroughForward, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.LinkedPlacementsThroughForward", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_LinkedPlacementsThroughForward::RunTest(const FString&)
{
	return RunVariant(TEXT("LinkedPlacementsThroughForward"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_OutcomeToDeactivateJson, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.OutcomeToDeactivateJson", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_OutcomeToDeactivateJson::RunTest(const FString&)
{
	return RunVariant(TEXT("OutcomeToDeactivateJson"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_OutcomeToDeactivateTsv, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.OutcomeToDeactivateTsv", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_OutcomeToDeactivateTsv::RunTest(const FString&)
{
	return RunVariant(TEXT("OutcomeToDeactivateTsv"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryEditorContract_UnavailableWireDestination, FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire.UnavailableWireDestination", QuestGraphEditingTests::Flags)
bool FQuestEntryEditorContract_UnavailableWireDestination::RunTest(const FString&)
{
	return RunVariant(TEXT("UnavailableWireDestination"));
}

class FQuestEntryActivationContract : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Label);
};

bool FQuestEntryActivationContract::RunVariant(const FString& Label)
{
	return QuestEntryTests::Run<QuestEntryTests::FActivationScenario>(*this, QuestEntryTests::ActivationCases, Label);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryActivationContract_DeactivationDoesNotQualifyAsOutcome, FQuestEntryActivationContract, "SimpleQuest.Runtime.Entry.Activation.DeactivationDoesNotQualifyAsOutcome", QuestGraphEditingTests::Flags)
bool FQuestEntryActivationContract_DeactivationDoesNotQualifyAsOutcome::RunTest(const FString&)
{
	return RunVariant(TEXT("DeactivationDoesNotQualifyAsOutcome"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryActivationContract_EnteredGatePrerequisite, FQuestEntryActivationContract, "SimpleQuest.Runtime.Entry.Activation.EnteredGatePrerequisite", QuestGraphEditingTests::Flags)
bool FQuestEntryActivationContract_EnteredGatePrerequisite::RunTest(const FString&)
{
	return RunVariant(TEXT("EnteredGatePrerequisite"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryActivationContract_GiveStartsWithFreshContext, FQuestEntryActivationContract, "SimpleQuest.Runtime.Entry.Activation.GiveStartsWithFreshContext", QuestGraphEditingTests::Flags)
bool FQuestEntryActivationContract_GiveStartsWithFreshContext::RunTest(const FString&)
{
	return RunVariant(TEXT("GiveStartsWithFreshContext"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryActivationContract_HiddenDeactivationInput, FQuestEntryActivationContract, "SimpleQuest.Runtime.Entry.Activation.HiddenDeactivationInput", QuestGraphEditingTests::Flags)
bool FQuestEntryActivationContract_HiddenDeactivationInput::RunTest(const FString&)
{
	return RunVariant(TEXT("HiddenDeactivationInput"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryActivationContract_HoldDeactivationForwardBypass, FQuestEntryActivationContract, "SimpleQuest.Runtime.Entry.Activation.HoldDeactivationForwardBypass", QuestGraphEditingTests::Flags)
bool FQuestEntryActivationContract_HoldDeactivationForwardBypass::RunTest(const FString&)
{
	return RunVariant(TEXT("HoldDeactivationForwardBypass"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryActivationContract_HoldDeactivationForwardParked, FQuestEntryActivationContract, "SimpleQuest.Runtime.Entry.Activation.HoldDeactivationForwardParked", QuestGraphEditingTests::Flags)
bool FQuestEntryActivationContract_HoldDeactivationForwardParked::RunTest(const FString&)
{
	return RunVariant(TEXT("HoldDeactivationForwardParked"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryActivationContract_HoldDeactivationGroupBypass, FQuestEntryActivationContract, "SimpleQuest.Runtime.Entry.Activation.HoldDeactivationGroupBypass", QuestGraphEditingTests::Flags)
bool FQuestEntryActivationContract_HoldDeactivationGroupBypass::RunTest(const FString&)
{
	return RunVariant(TEXT("HoldDeactivationGroupBypass"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryActivationContract_HoldDeactivationGroupParked, FQuestEntryActivationContract, "SimpleQuest.Runtime.Entry.Activation.HoldDeactivationGroupParked", QuestGraphEditingTests::Flags)
bool FQuestEntryActivationContract_HoldDeactivationGroupParked::RunTest(const FString&)
{
	return RunVariant(TEXT("HoldDeactivationGroupParked"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryActivationContract_HoldDeactivationHandoff, FQuestEntryActivationContract, "SimpleQuest.Runtime.Entry.Activation.HoldDeactivationHandoff", QuestGraphEditingTests::Flags)
bool FQuestEntryActivationContract_HoldDeactivationHandoff::RunTest(const FString&)
{
	return RunVariant(TEXT("HoldDeactivationHandoff"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryActivationContract_QualifiedPrerequisite, FQuestEntryActivationContract, "SimpleQuest.Runtime.Entry.Activation.QualifiedPrerequisite", QuestGraphEditingTests::Flags)
bool FQuestEntryActivationContract_QualifiedPrerequisite::RunTest(const FString&)
{
	return RunVariant(TEXT("QualifiedPrerequisite"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryActivationContract_RefusedActivationKeepsProgressContext, FQuestEntryActivationContract, "SimpleQuest.Runtime.Entry.Activation.RefusedActivationKeepsProgressContext", QuestGraphEditingTests::Flags)
bool FQuestEntryActivationContract_RefusedActivationKeepsProgressContext::RunTest(const FString&)
{
	return RunVariant(TEXT("RefusedActivationKeepsProgressContext"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryActivationContract_StepCancelledInStarted, FQuestEntryActivationContract, "SimpleQuest.Runtime.Entry.Activation.StepCancelledInStarted", QuestGraphEditingTests::Flags)
bool FQuestEntryActivationContract_StepCancelledInStarted::RunTest(const FString&)
{
	return RunVariant(TEXT("StepCancelledInStarted"));
}

class FQuestEntryDeliveryContract : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Label);
};

bool FQuestEntryDeliveryContract::RunVariant(const FString& Label)
{
	return QuestEntryTests::Run<QuestEntryTests::FDeliveryScenario>(*this, QuestEntryTests::DeliveryCases, Label);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryDeliveryContract_CaptureReplaysHeldEntryOnce, FQuestEntryDeliveryContract, "SimpleQuest.Runtime.Entry.Delivery.CaptureReplaysHeldEntryOnce", QuestGraphEditingTests::Flags)
bool FQuestEntryDeliveryContract_CaptureReplaysHeldEntryOnce::RunTest(const FString&)
{
	return RunVariant(TEXT("CaptureReplaysHeldEntryOnce"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryDeliveryContract_CaptureWhileStartedAddsHold, FQuestEntryDeliveryContract, "SimpleQuest.Runtime.Entry.Delivery.CaptureWhileStartedAddsHold", QuestGraphEditingTests::Flags)
bool FQuestEntryDeliveryContract_CaptureWhileStartedAddsHold::RunTest(const FString&)
{
	return RunVariant(TEXT("CaptureWhileStartedAddsHold"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryDeliveryContract_DeferredOwnerCancelledDuringPublish, FQuestEntryDeliveryContract, "SimpleQuest.Runtime.Entry.Delivery.DeferredOwnerCancelledDuringPublish", QuestGraphEditingTests::Flags)
bool FQuestEntryDeliveryContract_DeferredOwnerCancelledDuringPublish::RunTest(const FString&)
{
	return RunVariant(TEXT("DeferredOwnerCancelledDuringPublish"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryDeliveryContract_DeferredOwnerRemovedDuringPublish, FQuestEntryDeliveryContract, "SimpleQuest.Runtime.Entry.Delivery.DeferredOwnerRemovedDuringPublish", QuestGraphEditingTests::Flags)
bool FQuestEntryDeliveryContract_DeferredOwnerRemovedDuringPublish::RunTest(const FString&)
{
	return RunVariant(TEXT("DeferredOwnerRemovedDuringPublish"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryDeliveryContract_EndRunCancelsContainerEntry, FQuestEntryDeliveryContract, "SimpleQuest.Runtime.Entry.Delivery.EndRunCancelsContainerEntry", QuestGraphEditingTests::Flags)
bool FQuestEntryDeliveryContract_EndRunCancelsContainerEntry::RunTest(const FString&)
{
	return RunVariant(TEXT("EndRunCancelsContainerEntry"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryDeliveryContract_EndRunCancelsContainerEntryFromTarget, FQuestEntryDeliveryContract, "SimpleQuest.Runtime.Entry.Delivery.EndRunCancelsContainerEntryFromTarget", QuestGraphEditingTests::Flags)
bool FQuestEntryDeliveryContract_EndRunCancelsContainerEntryFromTarget::RunTest(const FString&)
{
	return RunVariant(TEXT("EndRunCancelsContainerEntryFromTarget"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryDeliveryContract_EndRunCancelsReplayBatch, FQuestEntryDeliveryContract, "SimpleQuest.Runtime.Entry.Delivery.EndRunCancelsReplayBatch", QuestGraphEditingTests::Flags)
bool FQuestEntryDeliveryContract_EndRunCancelsReplayBatch::RunTest(const FString&)
{
	return RunVariant(TEXT("EndRunCancelsReplayBatch"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryDeliveryContract_EndRunCancelsRootEntry, FQuestEntryDeliveryContract, "SimpleQuest.Runtime.Entry.Delivery.EndRunCancelsRootEntry", QuestGraphEditingTests::Flags)
bool FQuestEntryDeliveryContract_EndRunCancelsRootEntry::RunTest(const FString&)
{
	return RunVariant(TEXT("EndRunCancelsRootEntry"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryDeliveryContract_ReentrantDeferredEntry, FQuestEntryDeliveryContract, "SimpleQuest.Runtime.Entry.Delivery.ReentrantDeferredEntry", QuestGraphEditingTests::Flags)
bool FQuestEntryDeliveryContract_ReentrantDeferredEntry::RunTest(const FString&)
{
	return RunVariant(TEXT("ReentrantDeferredEntry"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryDeliveryContract_RefusalCallbackCanCancel, FQuestEntryDeliveryContract, "SimpleQuest.Runtime.Entry.Delivery.RefusalCallbackCanCancel", QuestGraphEditingTests::Flags)
bool FQuestEntryDeliveryContract_RefusalCallbackCanCancel::RunTest(const FString&)
{
	return RunVariant(TEXT("RefusalCallbackCanCancel"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestExternalEntryPlacements, "SimpleQuest.GraphEditor.ExternalEntryPlacements",
	QuestGraphEditingTests::Flags)
bool FQuestExternalEntryPlacements::RunTest(const FString&)
{
	using namespace QuestGraphEditingTests;
	FCompileFixture Parent(*NewPackageName()), Child(*NewPackageName());
	Parent.Graph->SetQuestlineID(TEXT("Parent_") + FGuid::NewGuid().ToString(EGuidFormats::Digits));
	Child.Graph->SetQuestlineID(TEXT("Child_") + FGuid::NewGuid().ToString(EGuidFormats::Digits));
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Root = Parent.Graph->QuestlineEdGraph.Get();
	auto* Inner = Child.Graph->QuestlineEdGraph.Get();
	auto FindEntry = [](UEdGraph& Canvas)
	{
		TArray<UQuestlineNode_Entry*> Entries;
		Canvas.GetNodesOfClass(Entries);
		return Entries.Num() == 1 ? Entries[0] : nullptr;
	};
	auto Wire = [](UEdGraphNode& From, FName Output, UEdGraphNode& To, FName Input = TEXT("Activate"))
	{
		return From.GetSchema()->TryCreateConnection(From.FindPinChecked(Output, EGPD_Output), To.FindPinChecked(Input, EGPD_Input));
	};
	auto AddSource = [&](const TCHAR* Label)
	{
		auto* Source = AddNode<UQuestlineNode_Quest>(*Root);
		Source->NodeLabel = FText::FromString(Label);
		auto* SourceCanvas = Source->GetInnerGraph();
		auto* Work = AddNode<UQuestlineNode_Step>(*SourceCanvas);
		Work->NodeLabel = FText::FromString(TEXT("Work"));
		Work->ObjectiveClass = UCountingQuestObjective::StaticClass();
		auto* Exit = AddNode<UQuestlineNode_Exit>(*SourceCanvas);
		Exit->OutcomeTag = Solved;
		Source->RebuildOutcomePinsFromInnerGraph();
		return Wire(*FindEntry(*Root), TEXT("Entered"), *Source) && Wire(*FindEntry(*SourceCanvas), TEXT("Entered"), *Work)
			&& Wire(*Work, TEXT("Any Outcome"), *Exit, TEXT("Outcome")) ? Source : nullptr;
	};
	auto* First = AddSource(TEXT("FirstSource"));
	auto* Second = AddSource(TEXT("SecondSource"));
	if (!TestTrue(TEXT("Independent external sources expose the same named outcome"), First && Second)) return false;
	for (const TCHAR* Label : {TEXT("Left"), TEXT("Right")})
	{
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(*Root);
		Placement->NodeLabel = FText::FromString(Label);
		Placement->LinkedGraph = Child.Graph;
		Placement->RebuildOutcomePinsFromLinkedGraph();
		if (!TestTrue(TEXT("Both sources can enter either placement"),
			Wire(*First, Solved.GetTagName(), *Placement) && Wire(*Second, Solved.GetTagName(), *Placement))) return false;
	}

	FAssetRegistryModule::AssetCreated(Parent.Graph);
	ON_SCOPE_EXIT { FAssetRegistryModule::AssetDeleted(Parent.Graph); };
	auto* Entry = FindEntry(*Inner);
	if (!TestTrue(TEXT("Import the actual external connections"), Entry && ExecuteEntryMenu(*Entry, TEXT("ImportOutcomePins"))))
		return false;
	const FSoftObjectPath ParentPath(Parent.Graph);
	const auto* Signal = Entry->IncomingSignals.FindByPredicate([First, &ParentPath, Solved](const FIncomingSignalPinSpec& Candidate)
	{
		return Candidate.IsSource(ParentPath, First->QuestGuid, Solved);
	});
	if (!TestNotNull(TEXT("The imported signal belongs to the specified external asset and source"), Signal)) return false;
	auto* Target = AddNode<UQuestlineNode_Step>(*Inner);
	Target->NodeLabel = FText::FromString(TEXT("Target"));
	Target->ObjectiveClass = UCountingQuestObjective::StaticClass();
	auto* Outcome = Entry->FindActiveOutcomePin(*Signal);
	if (!TestTrue(TEXT("Target listens only for the qualified signal"),
		Outcome && Inner->GetSchema()->TryCreateConnection(Outcome, Target->FindPinChecked(TEXT("Activate"))))) return false;

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile the parent with both external Entry placements"), Compiler.Compile(Parent.Graph))) return false;
	for (const TCHAR* TargetPath : {TEXT("Left.Target"), TEXT("Right.Target")})
	{
		PlaysEntryRoute(*this, *Parent.Graph, Solved, true, true, FString(), nullptr, false, TargetPath);
		PlaysEntryRoute(*this, *Parent.Graph, Solved, false, false, FString(), nullptr, false, TargetPath);
	}
	return true;
}

class FQuestEntryCheckpointContract : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Label);
};

bool FQuestEntryCheckpointContract::RunVariant(const FString& Label)
{
	return QuestEntryTests::Run<QuestEntryTests::FCheckpointScenario>(*this, QuestEntryTests::CheckpointCases, Label);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryCheckpointContract_CancelledEntry, FQuestEntryCheckpointContract, "SimpleQuest.Save.Entry.Checkpoint.CancelledEntry", QuestGraphEditingTests::Flags)
bool FQuestEntryCheckpointContract_CancelledEntry::RunTest(const FString&)
{
	return RunVariant(TEXT("CancelledEntry"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryCheckpointContract_CaptureWaitsForBlockAndDeactivate, FQuestEntryCheckpointContract, "SimpleQuest.Save.Entry.Checkpoint.CaptureWaitsForBlockAndDeactivate", QuestGraphEditingTests::Flags)
bool FQuestEntryCheckpointContract_CaptureWaitsForBlockAndDeactivate::RunTest(const FString&)
{
	return RunVariant(TEXT("CaptureWaitsForBlockAndDeactivate"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryCheckpointContract_CaptureWaitsForRelease, FQuestEntryCheckpointContract, "SimpleQuest.Save.Entry.Checkpoint.CaptureWaitsForRelease", QuestGraphEditingTests::Flags)
bool FQuestEntryCheckpointContract_CaptureWaitsForRelease::RunTest(const FString&)
{
	return RunVariant(TEXT("CaptureWaitsForRelease"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryCheckpointContract_CaptureWaitsForRestore, FQuestEntryCheckpointContract, "SimpleQuest.Save.Entry.Checkpoint.CaptureWaitsForRestore", QuestGraphEditingTests::Flags)
bool FQuestEntryCheckpointContract_CaptureWaitsForRestore::RunTest(const FString&)
{
	return RunVariant(TEXT("CaptureWaitsForRestore"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryCheckpointContract_DeferredCompletionAfterFinalProgress, FQuestEntryCheckpointContract, "SimpleQuest.Save.Entry.Checkpoint.DeferredCompletionAfterFinalProgress", QuestGraphEditingTests::Flags)
bool FQuestEntryCheckpointContract_DeferredCompletionAfterFinalProgress::RunTest(const FString&)
{
	return RunVariant(TEXT("DeferredCompletionAfterFinalProgress"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryCheckpointContract_DeferredCompletionAfterRename, FQuestEntryCheckpointContract, "SimpleQuest.Save.Entry.Checkpoint.DeferredCompletionAfterRename", QuestGraphEditingTests::Flags)
bool FQuestEntryCheckpointContract_DeferredCompletionAfterRename::RunTest(const FString&)
{
	return RunVariant(TEXT("DeferredCompletionAfterRename"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryCheckpointContract_DeferredCompletionAfterRenameInQuestlinePath, FQuestEntryCheckpointContract, "SimpleQuest.Save.Entry.Checkpoint.DeferredCompletionAfterRenameInQuestlinePath", QuestGraphEditingTests::Flags)
bool FQuestEntryCheckpointContract_DeferredCompletionAfterRenameInQuestlinePath::RunTest(const FString&)
{
	return RunVariant(TEXT("DeferredCompletionAfterRenameInQuestlinePath"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryCheckpointContract_DeferredCompletionSave, FQuestEntryCheckpointContract, "SimpleQuest.Save.Entry.Checkpoint.DeferredCompletionSave", QuestGraphEditingTests::Flags)
bool FQuestEntryCheckpointContract_DeferredCompletionSave::RunTest(const FString&)
{
	return RunVariant(TEXT("DeferredCompletionSave"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryCheckpointContract_DeferredEntryLegacy, FQuestEntryCheckpointContract, "SimpleQuest.Save.Entry.Checkpoint.DeferredEntryLegacy", QuestGraphEditingTests::Flags)
bool FQuestEntryCheckpointContract_DeferredEntryLegacy::RunTest(const FString&)
{
	return RunVariant(TEXT("DeferredEntryLegacy"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryCheckpointContract_DeferredEntryRoundTrip, FQuestEntryCheckpointContract, "SimpleQuest.Save.Entry.Checkpoint.DeferredEntryRoundTrip", QuestGraphEditingTests::Flags)
bool FQuestEntryCheckpointContract_DeferredEntryRoundTrip::RunTest(const FString&)
{
	return RunVariant(TEXT("DeferredEntryRoundTrip"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryCheckpointContract_HeldEntryOrder, FQuestEntryCheckpointContract, "SimpleQuest.Save.Entry.Checkpoint.HeldEntryOrder", QuestGraphEditingTests::Flags)
bool FQuestEntryCheckpointContract_HeldEntryOrder::RunTest(const FString&)
{
	return RunVariant(TEXT("HeldEntryOrder"));
}

class FQuestEntryImportedRootsContract : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Label);
};

bool FQuestEntryImportedRootsContract::RunVariant(const FString& Label)
{
	return QuestEntryTests::Run<QuestEntryTests::FImportedRootsScenario>(*this, QuestEntryTests::ImportedRootsCases, Label);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryImportedRootsContract_ImportedRootsLegacyAutomatic, FQuestEntryImportedRootsContract, "SimpleQuest.Save.Entry.ImportedRoots.ImportedRootsLegacyAutomatic", QuestGraphEditingTests::Flags)
bool FQuestEntryImportedRootsContract_ImportedRootsLegacyAutomatic::RunTest(const FString&)
{
	return RunVariant(TEXT("ImportedRootsLegacyAutomatic"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryImportedRootsContract_ImportedRootsLegacyForward, FQuestEntryImportedRootsContract, "SimpleQuest.Save.Entry.ImportedRoots.ImportedRootsLegacyForward", QuestGraphEditingTests::Flags)
bool FQuestEntryImportedRootsContract_ImportedRootsLegacyForward::RunTest(const FString&)
{
	return RunVariant(TEXT("ImportedRootsLegacyForward"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryImportedRootsContract_ImportedRootsLegacyMixed, FQuestEntryImportedRootsContract, "SimpleQuest.Save.Entry.ImportedRoots.ImportedRootsLegacyMixed", QuestGraphEditingTests::Flags)
bool FQuestEntryImportedRootsContract_ImportedRootsLegacyMixed::RunTest(const FString&)
{
	return RunVariant(TEXT("ImportedRootsLegacyMixed"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryImportedRootsContract_ImportedRootsLegacyReverse, FQuestEntryImportedRootsContract, "SimpleQuest.Save.Entry.ImportedRoots.ImportedRootsLegacyReverse", QuestGraphEditingTests::Flags)
bool FQuestEntryImportedRootsContract_ImportedRootsLegacyReverse::RunTest(const FString&)
{
	return RunVariant(TEXT("ImportedRootsLegacyReverse"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestEntryImportedRootsContract_ImportedRootsOwnTheirSaveState, FQuestEntryImportedRootsContract, "SimpleQuest.Save.Entry.ImportedRoots.ImportedRootsOwnTheirSaveState", QuestGraphEditingTests::Flags)
bool FQuestEntryImportedRootsContract_ImportedRootsOwnTheirSaveState::RunTest(const FString&)
{
	return RunVariant(TEXT("ImportedRootsOwnTheirSaveState"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestImportRetainsCopiedRoute, "SimpleQuest.GraphEditor.ImportRetainsCopiedRoute",
	QuestGraphEditingTests::Flags)
bool FQuestImportRetainsCopiedRoute::RunTest(const FString&)
{
	using namespace QuestGraphEditingTests;
	const FString PackageName = NewPackageName();
	FCompileFixture Fixture(*PackageName), Target(*NewPackageName());
	for (UQuestlineGraph* Asset : { Fixture.Graph, Target.Graph })
	{
		Asset->SetQuestlineID(TEXT("SQ_Import_") + FGuid::NewGuid().ToString(EGuidFormats::Digits));
		TArray<UQuestlineNode_Step*> RootSteps;
		Asset->QuestlineEdGraph->GetNodesOfClass(RootSteps);
		RootSteps[0]->QuestGuid = FGuid::NewGuid();
		RootSteps[0]->NodeLabel = FText::FromString(TEXT("Source"));
	}
	auto GetEntry = [](UEdGraph* Graph)
	{
		TArray<UQuestlineNode_Entry*> Entries;
		Graph->GetNodesOfClass(Entries);
		return Entries.Num() == 1 ? Entries[0] : nullptr;
	};
	auto Wire = [](UEdGraphNode& From, FName Out, UEdGraphNode& To)
	{
		return From.GetGraph()->GetSchema()->TryCreateConnection(From.FindPinChecked(Out), To.FindPinChecked(TEXT("Activate")));
	};

	auto* Root = Fixture.Graph->QuestlineEdGraph.Get();
	TArray<UQuestlineNode_Step*> Steps;
	Root->GetNodesOfClass(Steps);
	auto* Source = Steps[0];
	auto* Quest = AddNode<UQuestlineNode_Quest>(*Root);
	Quest->NodeLabel = FText::FromString(TEXT("Branch"));
	auto* OriginalEntry = GetEntry(Quest->GetInnerGraph());
	auto* Destination = AddNode<UQuestlineNode_Step>(*Quest->GetInnerGraph());
	Destination->ObjectiveClass = UCountingQuestObjective::StaticClass();
	Destination->NodeLabel = FText::FromString(TEXT("Target"));
	if (!TestTrue(TEXT("Original source can activate its quest"), Wire(*GetEntry(Root), TEXT("Entered"), *Source)
		&& Wire(*Source, TEXT("Any Outcome"), *Quest))) return false;
	OriginalEntry->ImportOutcomePinsFromParent();
	UEdGraphPin* OriginalPin = OriginalEntry->FindPin(TEXT("Any (Source)"), EGPD_Output);
	if (!TestTrue(TEXT("Import and wire the original Entry"), OriginalPin && Wire(*OriginalEntry, OriginalPin->PinName, *Destination))) return false;

	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	Editors->OpenEditorForAsset(Fixture.Graph);
	Editors->OpenEditorForAsset(Target.Graph);
	ON_SCOPE_EXIT { Editors->CloseAllEditorsForAsset(Fixture.Graph); Editors->CloseAllEditorsForAsset(Target.Graph); };
	FString Clipboard;
	FPlatformApplicationMisc::ClipboardPaste(Clipboard);
	ON_SCOPE_EXIT { FPlatformApplicationMisc::ClipboardCopy(*Clipboard); };
	auto View = SGraphEditor::FindGraphEditorForGraph(Root);
	auto TargetView = SGraphEditor::FindGraphEditorForGraph(Target.Graph->QuestlineEdGraph);
	if (!TestTrue(TEXT("Both quest editors provide live views"), View && TargetView)) return false;

	auto CheckCopy = [&](SGraphEditor& Editor, bool bUndoRedo)
	{
		UQuestlineNode_Step* CopiedSource = nullptr;
		UQuestlineNode_Quest* CopiedQuest = nullptr;
		for (UObject* Object : Editor.GetSelectedNodes())
		{
			if (auto* Step = Cast<UQuestlineNode_Step>(Object)) CopiedSource = Step;
			if (auto* Q = Cast<UQuestlineNode_Quest>(Object)) CopiedQuest = Q;
		}
		if (!TestTrue(TEXT("The pair was copied and the source was relabeled"),
			CopiedSource && CopiedSource != Source && CopiedSource->NodeLabel.ToString() == TEXT("Source_1")
			&& CopiedQuest && CopiedQuest != Quest)) return false;

		auto* Entry = GetEntry(CopiedQuest->GetInnerGraph());
		auto* Before = Entry ? Entry->FindPin(TEXT("Any (Source)"), EGPD_Output) : nullptr;
		if (!TestTrue(TEXT("The copied Entry initially has a live wire"), Before && Before->LinkedTo.Num() == 1)) return false;
		TestTrue(TEXT("The copied Entry listens to its copied source"), Entry->IncomingSignals.Num() == 1
			&& Entry->IncomingSignals[0].SourceNodeGuid == CopiedSource->QuestGuid);
		const FGuid PinId = Before->PinId;
		const FGuid DestinationId = Before->LinkedTo[0]->PinId;

		auto CheckWire = [&](FName Name)
		{
			const UEdGraphPin* Pin = Entry->FindPin(Name, EGPD_Output);
			TestTrue(TEXT("The same active pin retains the same wire on both ends"),
				Pin && !Pin->bOrphanedPin && Pin->PinId == PinId && Pin->LinkedTo.Num() == 1
				&& Pin->LinkedTo[0]->PinId == DestinationId && Pin->LinkedTo[0]->LinkedTo.Contains(Pin));
		};

		Entry->ImportOutcomePinsFromParent();
		CheckWire(TEXT("Any (Source_1)"));
		if (bUndoRedo)
		{
			TestTrue(TEXT("One undo restores the old label and wiring"), GEditor->UndoTransaction());
			CheckWire(TEXT("Any (Source)"));
			TestTrue(TEXT("One redo restores the new label and wiring"), GEditor->RedoTransaction());
			CheckWire(TEXT("Any (Source_1)"));
		}
		Entry->ImportOutcomePinsFromParent();
		CheckWire(TEXT("Any (Source_1)"));
		TestFalse(TEXT("The old output was not left orphaned"), Entry->HasStalePins());
		return TestTrue(TEXT("The copied source can start at the top-level Entry"),
			Wire(*GetEntry(Editor.GetCurrentGraph()), TEXT("Entered"), *CopiedSource));
	};

	FocusView(*View);
	View->ClearSelectionSet();
	View->SetNodeSelection(Source, true);
	View->SetNodeSelection(Quest, true);
	if (!TestTrue(TEXT("Ctrl+D handled"), Press(*View, EKeys::D, true)) || !CheckCopy(*View, true)) return false;
	FocusView(*TargetView);
	if (!TestTrue(TEXT("Paste into another graph with the same source label"), Press(*TargetView, EKeys::V, true))
		|| !CheckCopy(*TargetView, false)) return false;

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile the original and duplicated routes"), Compiler.Compile(Fixture.Graph))
		|| !TestTrue(TEXT("Compile the routes pasted into another asset"), Compiler.Compile(Target.Graph))) return false;
	const FName PastedQuestTag(*(FString(TEXT("SimpleQuest.Questline.")) + Target.Graph->GetQuestlineID() + TEXT(".Branch")));
	const UQuest* PastedQuest = Cast<UQuest>(Target.Graph->GetCompiledNodes().FindRef(PastedQuestTag).Get());
	const FQuestEntryRouteList* PastedRoutes = PastedQuest ? PastedQuest->GetEntryStepTagsByPath().Find(NAME_None) : nullptr;
	TestTrue(TEXT("The pasted quest keeps one source-qualified destination"), PastedRoutes && PastedRoutes->Destinations.Num() == 1);

	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	UPackage* ReadPackage = CreatePackage(*NewPackageName());
	ON_SCOPE_EXIT
	{
		ResetLoaders(ReadPackage);
		ResetLoaders(Fixture.Package);
		FAssetRegistryModule::PackageDeleted(Fixture.Package);
		FAssetRegistryModule::PackageDeleted(ReadPackage);
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	if (!TestTrue(TEXT("Write the compiled copy to disk"), UPackage::SavePackage(Fixture.Package, Fixture.Graph, *Filename, Args))) return false;
	Editors->CloseAllEditorsForAsset(Fixture.Graph);
	View.Reset();

	FLinkerInstancingContext Remap;
	Remap.AddPackageMapping(Fixture.Package->GetFName(), ReadPackage->GetFName());
	UPackage* Loaded = LoadPackage(ReadPackage, *PackageName, LOAD_None, nullptr, &Remap);
	auto* Reopened = Loaded ? FindObjectFast<UQuestlineGraph>(Loaded, Fixture.Graph->GetFName()) : nullptr;
	if (!TestTrue(TEXT("Reload the saved copy independently of the editor"), Reopened && Reopened != Fixture.Graph)) return false;
	ON_SCOPE_EXIT { Reopened->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_DoNotDirty | REN_NonTransactional); };

	const QuestTestFixtures::FQuestWorld Game;
	UWorld* World = Game.World;
	if (!TestNotNull(TEXT("Runtime has a world"), World)) return false;

	const FString Prefix = TEXT("SimpleQuest.Questline.") + Reopened->GetQuestlineID() + TEXT(".");
	auto Active = [&](const TCHAR* Leaf)
	{
		const FGameplayTag Tag = FGameplayTag::RequestGameplayTag(FName(*(Prefix + Leaf)), false);
		return Tag.IsValid() ? USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(World, Tag) : nullptr;
	};
	USimpleQuestBlueprintLibrary::StartQuestline(World, Reopened);
	auto* CopyObjective = Cast<UCountingQuestObjective>(Active(TEXT("Source_1")));
	auto* OriginalObjective = Cast<UCountingQuestObjective>(Active(TEXT("Source")));
	if (!TestTrue(TEXT("Both sources activate before either destination"), CopyObjective && OriginalObjective
		&& !Active(TEXT("Branch.Target")) && !Active(TEXT("Branch_1.Target")))) return false;
	const FGameplayTag Outcome = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"), false);
	if (!TestTrue(TEXT("The Blueprint completion action and test outcome are available"),
		Outcome.IsValid() && QuestTestFixtures::CompleteInstance(CopyObjective, Outcome))) return false;
	TestTrue(TEXT("Completing the copied source starts only the copied destination"),
		Active(TEXT("Branch_1.Target")) && !Active(TEXT("Branch.Target")));
	if (!QuestTestFixtures::CompleteInstance(OriginalObjective, Outcome)) return false;
	TestTrue(TEXT("Completing the original source starts its own destination"),
		Active(TEXT("Branch.Target")) != nullptr);
	return true;
}

#endif
