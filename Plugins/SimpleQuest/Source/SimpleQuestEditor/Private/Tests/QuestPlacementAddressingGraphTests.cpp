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
#include "Tests/QuestEntryPlayTestSupport.h"

class FQuestCancelledAtRegistration : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestCancelledAtRegistration::RunVariant(const FString& Scenario)
{
	using namespace QuestGraphEditingTests;
	FCompileFixture Fixture(*NewPackageName());
	Fixture.Graph->SetQuestlineID(TEXT("CancelRegistration_") + FGuid::NewGuid().ToString(EGuidFormats::Digits));
	auto* Root = Fixture.Graph->QuestlineEdGraph.Get();
	TArray<UQuestlineNode_Entry*> Entries;
	Root->GetNodesOfClass(Entries);
	if (Entries.Num() != 1) return false;
	auto* Step = AddNode<UQuestlineNode_Step>(*Root);
	Step->NodeLabel = FText::FromString(TEXT("Work"));
	Step->ObjectiveClass = UCountingQuestObjective::StaticClass();
	if (!Root->GetSchema()->TryCreateConnection(Entries[0]->FindPin(TEXT("Entered"), EGPD_Output), Step->FindPin(TEXT("Activate"), EGPD_Input)))
		return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;
	const auto RootTag = Fixture.Graph->GetIdentityTag();
	const auto WorkTag = FGameplayTag::RequestGameplayTag(FName(RootTag.ToString() + TEXT(".Work")));
	return WithEntryTestWorld(*this, [&](UGameInstance& Instance, UWorld& World)
	{
		auto* State = Instance.GetSubsystem<UQuestStateSubsystem>();
		bool bCancelled = false;
		auto Handle = State->OnAnyRegistryChanged.AddLambda([&]
		{
			const auto* Work = State->GetAllKnownQuests().Find(WorkTag);
			if (bCancelled || !Work || !Work->bHasNodeInstance) return;
			bCancelled = true;
			if (Scenario == TEXT("Reset")) USimpleQuestBlueprintLibrary::ResetQuestState(&World);
			else USimpleQuestBlueprintLibrary::EndQuestlineRun(&World, Fixture.Graph);
		});
		ON_SCOPE_EXIT { State->OnAnyRegistryChanged.Remove(Handle); };

		TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
		bool bRootStarted = false;
		Observer->FirstStart = [&] { bRootStarted = true; };
		auto* Signals = Instance.GetSubsystem<USignalSubsystem>();
		Signals->SubscribeMessage(RootTag, Observer.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
		USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
		bool bValid = TestTrue(TEXT("The callback cancelled the request during initial registration"), bCancelled);
		bValid &= TestFalse(TEXT("The cancelled request never published Started"), bRootStarted);
		bValid &= TestFalse(TEXT("The cancelled request never recorded Entry"), State->GetAllEntries().Contains(WorkTag));
		bValid &= TestNull(TEXT("The cancelled request never created an objective"),
			USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, WorkTag));

		USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
		bValid &= TestTrue(TEXT("A later explicit start remains possible"), bRootStarted
			&& USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, WorkTag) != nullptr);
		return bValid;
	});
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCancelledAtRegistration_End, FQuestCancelledAtRegistration, "SimpleQuest.GraphEditor.CancelDuringRegistration.End", QuestGraphEditingTests::Flags)
bool FQuestCancelledAtRegistration_End::RunTest(const FString&)
{
	return RunVariant(TEXT("End"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCancelledAtRegistration_Reset, FQuestCancelledAtRegistration, "SimpleQuest.GraphEditor.CancelDuringRegistration.Reset", QuestGraphEditingTests::Flags)
bool FQuestCancelledAtRegistration_Reset::RunTest(const FString&)
{
	return RunVariant(TEXT("Reset"));
}

#endif
