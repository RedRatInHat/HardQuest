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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestImportKeepsExistingOutcome, "SimpleQuest.GraphEditor.ImportKeepsExistingOutcome",
	QuestGraphEditingTests::Flags)
bool FQuestImportKeepsExistingOutcome::RunTest(const FString&)
{
	using namespace QuestGraphEditingTests;
	FCompileFixture Fixture(*NewPackageName());
	auto* Root = Fixture.Graph->QuestlineEdGraph.Get();
	const FGameplayTag Outcome = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"), false);
	if (!TestTrue(TEXT("The test outcome is registered"), Outcome.IsValid())) return false;

	auto AddSource = [&](const TCHAR* Label)
	{
		auto* Source = AddNode<UQuestlineNode_Quest>(*Root);
		Source->NodeLabel = FText::FromString(Label);
		auto* Exit = AddNode<UQuestlineNode_Exit>(*Source->GetInnerGraph());
		Exit->OutcomeTag = Outcome;
		Source->RebuildOutcomePinsFromInnerGraph();
		return Source->FindPin(Outcome.GetTagName(), EGPD_Output);
	};
	auto* Left = AddSource(TEXT("FirstSource"));
	auto* Right = AddSource(TEXT("SecondSource"));
	auto* Receiver = AddNode<UQuestlineNode_Quest>(*Root);
	auto* Activate = Receiver->FindPinChecked(TEXT("Activate"));
	auto* Inner = Receiver->GetInnerGraph();
	TArray<UQuestlineNode_Entry*> Entries;
	Inner->GetNodesOfClass(Entries);
	if (!TestTrue(TEXT("First source is connected"), Left && Right && Entries.Num() == 1
		&& Root->GetSchema()->TryCreateConnection(Left, Activate))) return false;

	auto* Entry = Entries[0];
	Entry->ImportOutcomePinsFromParent();
	auto* Pin = Entry->FindPin(TEXT("Solved"), EGPD_Output);
	auto* Step = AddNode<UQuestlineNode_Step>(*Inner);
	Step->ObjectiveClass = UCountingQuestObjective::StaticClass();
	auto* Target = Step->FindPinChecked(TEXT("Activate"));
	if (!TestTrue(TEXT("The single imported outcome is wired"), Pin && Inner->GetSchema()->TryCreateConnection(Pin, Target))) return false;
	const FGuid SourcePinId = Pin->PinId;
	Pin->bOrphanedPin = true; // A legacy pin still has its undisputed, saved label and wire.

	if (!TestTrue(TEXT("Second source reaches the same quest"), Root->GetSchema()->TryCreateConnection(Right, Activate))) return false;
	Entry->ImportOutcomePinsFromParent();
	const auto* Existing = Entry->FindPin(TEXT("Solved (FirstSource)"), EGPD_Output);
	const auto* Added = Entry->FindPin(TEXT("Solved (SecondSource)"), EGPD_Output);
	TestTrue(TEXT("The known original output is recovered with its wire"), Existing && !Existing->bOrphanedPin
		&& Existing->PinId == SourcePinId && Existing->LinkedTo.Contains(Target) && Target->LinkedTo.Contains(Existing));
	TestTrue(TEXT("The other source gets its own unconnected pin"), Added && Added->LinkedTo.IsEmpty());

	auto* LegacyPin = Entry->CreatePin(EGPD_Output, TEXT("QuestOutcome"), TEXT("Solved (Unknown)"));
	auto* LegacyStep = AddNode<UQuestlineNode_Step>(*Inner);
	LegacyStep->ObjectiveClass = UCountingQuestObjective::StaticClass();
	LegacyPin->MakeLinkTo(LegacyStep->FindPinChecked(TEXT("Activate")));
	LegacyPin->bOrphanedPin = true;
	Entry->ImportOutcomePinsFromParent();
	TestTrue(TEXT("A stale wire with an unknown owner remains available to recover manually"),
		LegacyPin->bOrphanedPin && LegacyPin->LinkedTo.Num() == 1);

	FQuestlineGraphCompiler Compiler;
	TestTrue(TEXT("Compile the known routes"), Compiler.Compile(Fixture.Graph));
	TestTrue(TEXT("The diagnostic identifies the ambiguous Entry output"), Compiler.GetMessages().ContainsByPredicate(
		[](const TSharedRef<FTokenizedMessage>& Message)
		{
			const FString Text = Message->ToText().ToString();
			return Message->GetSeverity() == EMessageSeverity::Warning && Text.Contains(TEXT("Entry output"))
				&& Text.Contains(TEXT("Solved (Unknown)"));
		}));
	return true;
}

class FQuestApplyChecksReconstructedEdges : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestApplyChecksReconstructedEdges::RunVariant(const FString& Scenario)
{
	using namespace QuestGraphEditingTests;
	const bool bLinked = Scenario.StartsWith(TEXT("Linked"));
	const TCHAR* Format = Scenario.EndsWith(TEXT("Tsv")) ? TEXT("TSV") : TEXT("JSON");
	FCompileFixture Caller(*NewPackageName()), FirstLibrary(*NewPackageName()), SecondLibrary(*NewPackageName());
	auto& Root = *Caller.Graph->QuestlineEdGraph;
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const auto AddOutcome = [&](UEdGraph& Level)
	{
		AddNode<UQuestlineNode_Exit>(Level)->OutcomeTag = Solved;
	};
	auto* Target = AddNode<UQuestlineNode_Step>(Root);
	UQuestlineNode_LinkedQuestline* Linked = nullptr;
	UEdGraphPin* Exported = nullptr;
	UEdGraphPin* Replaced = nullptr;
	UEdGraphPin* Input = nullptr;
	if (bLinked)
	{
		AddOutcome(*FirstLibrary.Graph->QuestlineEdGraph);
		Linked = AddNode<UQuestlineNode_LinkedQuestline>(Root);
		Linked->LinkedGraph = FirstLibrary.Graph;
		Linked->RebuildOutcomePinsFromLinkedGraph();
		Exported = Linked->FindPinChecked(Solved.GetTagName());
		Input = Target->FindPinChecked(TEXT("Activate"));
	}
	else
	{
		const auto AddWrapperOutput = [&]()
		{
			auto* Wrapper = AddNode<UQuestlineNode_Quest>(Root);
			AddOutcome(*Wrapper->GetInnerGraph());
			Wrapper->RebuildOutcomePinsFromInnerGraph();
			return Wrapper->FindPinChecked(Solved.GetTagName());
		};
		Exported = AddWrapperOutput();
		Replaced = AddWrapperOutput();
		Target->EnsureDeactivationPinsForAutowire();
		Input = Target->FindPinChecked(TEXT("Deactivate"));
	}
	if (!Root.GetSchema()->TryCreateConnection(Exported, Input)) return false;
	PrepareEntryExport(Root);

	TMap<FString, FString> Files;
	TArray<FString> Warnings;
	FString Error;
	auto& Module = ISimpleQuestEditorModule::Get();
	if (!TestTrue(TEXT("Export the originally valid wire"), Module.ExportQuestline(Caller.Graph, Format, nullptr, Files, Warnings, Error))) return false;
	UEdGraphPin* Preserved = Exported;
	if (bLinked)
	{
		int32 Replacements = 0;
		for (auto& Pair : Files) Replacements += Pair.Value.ReplaceInline(*FirstLibrary.Graph->GetPathName(), *SecondLibrary.Graph->GetPathName());
		if (!TestEqual(TEXT("Source changes only the linked asset path"), Replacements, 1)) return false;
	}
	else
	{
		Exported->BreakLinkTo(Input);
		if (!Root.GetSchema()->TryCreateConnection(Replaced, Input)) return false;
		Target->bShowDeactivationPins = false;
		FPropertyChangedEvent Change(FindFProperty<FProperty>(Target->GetClass(), TEXT("bShowDeactivationPins")));
		Target->PostEditChangeProperty(Change);
		Input = Target->FindPinChecked(TEXT("Deactivate"));
		Preserved = Replaced;
		if (!TestTrue(TEXT("The hidden input still holds its authored wire"), Input->bOrphanedPin && Input->LinkedTo.Contains(Preserved))) return false;
	}
	const FGuid PinId = Input->PinId;
	FQuestInPlacePlan Plan, Applied;
	if (!TestTrue(TEXT("Plan and attempt Apply through the Source Data entry point"),
		Module.PlanInPlaceImport(Files, Format, Caller.Graph, nullptr, false, Plan, Error)
		&& Module.ApplyInPlaceImport(Files, Format, Caller.Graph, nullptr, false, false, Plan, Applied, Error))) return false;
	TestFalse(TEXT("The staged graph refuses a changed effective wire set"), Applied.Refusals.IsEmpty());
	TestTrue(TEXT("The working graph keeps the exact input and its single source"), Input->PinId == PinId
		&& Input->bOrphanedPin == !bLinked && Input->LinkedTo.Num() == 1 && Input->LinkedTo.Contains(Preserved));
	return bLinked ? TestTrue(TEXT("The linked asset path was preserved"), Linked->LinkedGraph.Get() == FirstLibrary.Graph)
		: TestFalse(TEXT("The hidden pin stays hidden"), Target->bShowDeactivationPins);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestApplyChecksReconstructedEdges_HiddenJson, FQuestApplyChecksReconstructedEdges, "SimpleQuest.GraphEditor.ApplyChecksReconstructedEdges.HiddenJson", QuestGraphEditingTests::Flags)
bool FQuestApplyChecksReconstructedEdges_HiddenJson::RunTest(const FString&)
{
	return RunVariant(TEXT("HiddenJson"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestApplyChecksReconstructedEdges_HiddenTsv, FQuestApplyChecksReconstructedEdges, "SimpleQuest.GraphEditor.ApplyChecksReconstructedEdges.HiddenTsv", QuestGraphEditingTests::Flags)
bool FQuestApplyChecksReconstructedEdges_HiddenTsv::RunTest(const FString&)
{
	return RunVariant(TEXT("HiddenTsv"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestApplyChecksReconstructedEdges_LinkedJson, FQuestApplyChecksReconstructedEdges, "SimpleQuest.GraphEditor.ApplyChecksReconstructedEdges.LinkedJson", QuestGraphEditingTests::Flags)
bool FQuestApplyChecksReconstructedEdges_LinkedJson::RunTest(const FString&)
{
	return RunVariant(TEXT("LinkedJson"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestApplyChecksReconstructedEdges_LinkedTsv, FQuestApplyChecksReconstructedEdges, "SimpleQuest.GraphEditor.ApplyChecksReconstructedEdges.LinkedTsv", QuestGraphEditingTests::Flags)
bool FQuestApplyChecksReconstructedEdges_LinkedTsv::RunTest(const FString&)
{
	return RunVariant(TEXT("LinkedTsv"));
}

#endif
