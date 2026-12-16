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

namespace QuestGraphEditingTests
{
	using QuestTestFixtures::FCompileFixture;
	using QuestTestFixtures::FGraphFixture;
	constexpr auto Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	FString NewPackageName()
	{
		return TEXT("/Temp/Automation/SimpleQuest/") + FGuid::NewGuid().ToString() + TEXT("/QL_CompileFixture");
	}

	template <typename T>
	T* AddNode(UEdGraph& Graph)
	{
		FGraphNodeCreator<T> Creator(Graph);
		T* Node = Creator.CreateNode();
		Creator.Finalize();
		return Node;
	}

	TArray<UEdGraphNode_Comment*> Comments(UEdGraph* Graph)
	{
		TArray<UEdGraphNode_Comment*> Result;
		Graph->GetNodesOfClass(Result);
		return Result;
	}

	bool HasLink(const UEdGraph* Graph, const FGuid& From, const FGuid& To)
	{
		TArray<UQuestlineNode_Step*> Steps;
		Graph->GetNodesOfClass(Steps);
		for (const auto* Step : Steps)
		{
			if (Step->NodeGuid != From) continue;
			if (const auto* Pin = Step->FindPin(TEXT("Any Outcome")))
			{
				for (const UEdGraphPin* Linked : Pin->LinkedTo)
					if (Linked->PinName == TEXT("Activate") && Linked->GetOwningNode()->NodeGuid == To) return true;
			}
		}
		return false;
	}

	// Dispatch the action from the menu opened by the graph itself. An independently generated
	// menu could contain the right action even if the editor showed the user a different one.
	void FocusView(SGraphEditor& View)
	{
		UObject* Owner = View.GetCurrentGraph()->GetOuter();
		GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->FindEditorForAsset(Owner, true);
		FSlateApplication::Get().Tick();
		FSlateApplication::Get().SetKeyboardFocus(View.GetGraphPanel()->AsShared());
	}

	bool VisitMenu(SGraphEditor& View, UEdGraphNode* Node, UEdGraphPin* Pin,
		TFunctionRef<bool(const FMultiBox&)> Visit)
	{
		auto* Panel = View.GetGraphPanel();
		Panel->SummonContextMenu(Panel->GetCachedGeometry().LocalToAbsolute(FVector2f(72, 72)), FVector2f(72, 72), Node, Pin, {});
		ON_SCOPE_EXIT { Panel->DismissContextMenu(); };

		TArray<TSharedRef<SWindow>> Windows;
		FSlateApplication::Get().GetAllVisibleWindowsOrdered(Windows);
		TArray<TSharedRef<SWidget>> Widgets(Windows);
		while (!Widgets.IsEmpty())
		{
			const TSharedRef<SWidget> Widget = Widgets.Pop(EAllowShrinking::No);
			if (!Widget->GetVisibility().IsVisible()) continue;
			if (Widget->GetType() == TEXT("SMultiBoxWidget"))
			{
				const auto Box = StaticCastSharedRef<SMultiBoxWidget>(Widget)->GetMultiBox();
				const auto* Menu = Cast<UToolMenu>(Box->GetToolMenu());
				const auto* Context = Menu ? Menu->FindContext<UGraphNodeContextMenuContext>() : nullptr;
				if (Context && Context->Graph == View.GetCurrentGraph() && Context->Node == Node && Context->Pin == Pin)
					return Visit(*Box);
			}
			FChildren* Children = Widget->GetChildren();
			for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
				Widgets.Add(Children->GetChildAt(Index));
		}
		return false;
	}

	bool ExecuteSelectionMenu(SGraphEditor& View, UEdGraphNode* Node)
	{
		return VisitMenu(View, Node, nullptr, [](const FMultiBox& Box)
		{
			for (const auto& Block : Box.GetBlocks())
				if (Block->GetExtensionHook() == TEXT("MultiCommentDesc")) return Block->GetDirectActions().Execute();
			return false;
		});
	}

	bool Press(SGraphEditor& View, FKey Key, bool bControl = false)
	{
		auto& Slate = FSlateApplication::Get();
		Slate.SetKeyboardFocus(View.GetGraphPanel()->AsShared());
		const FModifierKeysState Mods(false, false, bControl, false, false, false, false, false, false);
		const FKeyEvent Event(Key, Mods, 0, false, 0, 0);
		const bool bHandled = Slate.ProcessKeyDownEvent(Event);
		Slate.ProcessKeyUpEvent(Event);
		return bHandled;
	}

	struct FMenuSnapshot
	{
		TMap<FName, bool> Items;
		TSharedPtr<const FUICommandList> Commands;

		bool Read(SGraphEditor& View, UEdGraphNode* Node, UEdGraphPin* Pin = nullptr)
		{
			return VisitMenu(View, Node, Pin, [this](const FMultiBox& Box)
			{
				const auto* Menu = CastChecked<UToolMenu>(Box.GetToolMenu());
				Menu->Context.GetActionForCommand(FGraphEditorCommands::Get().BreakNodeLinks, Commands);
				for (const auto& Block : Box.GetBlocks())
				{
					if (const auto Info = Block->GetAction())
					{
						const auto List = Block->GetActionList();
						Items.Add(Info->GetCommandName(), List && List->CanExecuteAction(Info.ToSharedRef()));
					}
					else if (!Block->GetExtensionHook().IsNone())
						Items.Add(Block->GetExtensionHook(), Block->GetDirectActions().CanExecute());
				}
				return true;
			});
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestGraphSelectionContext, "SimpleQuest.GraphEditor.SelectionIsPerGraph", QuestGraphEditingTests::Flags)
bool FQuestGraphSelectionContext::RunTest(const FString& Parameters)
{
	using namespace QuestGraphEditingTests;
	FGraphFixture First(*NewPackageName()), Second(*NewPackageName());
	UEdGraph* A = First.Graph->QuestlineEdGraph;
	UEdGraph* B = Second.Graph->QuestlineEdGraph;
	const TSharedRef<SGraphEditor> ViewA = SNew(SGraphEditor).GraphToEdit(A);
	const TSharedRef<SGraphEditor> ViewB = SNew(SGraphEditor).GraphToEdit(B);
	const UEdGraphSchema* Schema = A->GetSchema();

	TestEqual(TEXT("Empty selection"), Schema->GetNodeSelectionCount(A), 0);
	ViewA->SetNodeSelection(A->Nodes[0], true);
	ViewB->SetNodeSelection(B->Nodes[0], true);
	ViewB->SetNodeSelection(B->Nodes[1], true);
	TestEqual(TEXT("A retains its one selected node"), Schema->GetNodeSelectionCount(A), 1);
	TestEqual(TEXT("B has two selected nodes"), Schema->GetNodeSelectionCount(B), 2);
	ViewA->ClearSelectionSet();
	TestEqual(TEXT("Clearing A clears its selection"), Schema->GetNodeSelectionCount(A), 0);
	TestEqual(TEXT("Clearing A leaves B selected"), Schema->GetNodeSelectionCount(B), 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestGraphCommentEditing, "SimpleQuest.GraphEditor.CommentFromSelection", QuestGraphEditingTests::Flags)
bool FQuestGraphCommentEditing::RunTest(const FString& Parameters)
{
	using namespace QuestGraphEditingTests;
	const FString PackageName = NewPackageName();
	FGraphFixture Fixture(*PackageName);
	UEdGraph* Graph = Fixture.Graph->QuestlineEdGraph;
	TArray<UQuestlineNode_Step*> Steps;
	Graph->GetNodesOfClass(Steps);
	if (!TestEqual(TEXT("Two quest steps"), Steps.Num(), 2)) return false;
	Steps[0]->NodePosX = 128;
	Steps[1]->NodePosX = 800;
	Steps[1]->NodePosY = 384;
	const FGuid FirstId = Steps[0]->NodeGuid, SecondId = Steps[1]->NodeGuid;
	if (!TestTrue(TEXT("Fixture steps connect"), Graph->GetSchema()->TryCreateConnection(
		Steps[0]->FindPinChecked(TEXT("Any Outcome")), Steps[1]->FindPinChecked(TEXT("Activate"))))) return false;

	UAssetEditorSubsystem* Assets = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	if (!TestTrue(TEXT("Open the questline asset editor"), Assets->OpenEditorForAsset(Fixture.Graph))) return false;
	ON_SCOPE_EXIT { Assets->CloseAllEditorsForAsset(Fixture.Graph); };
	TSharedPtr<SGraphEditor> View = SGraphEditor::FindGraphEditorForGraph(Graph);
	if (!TestTrue(TEXT("The asset opened its graph"), View.IsValid())) return false;
	auto SelectSteps = [&]()
	{
		FocusView(*View);
		View->GetGraphPanel()->Update();
		View->SlatePrepass(1.0f);
		View->ClearSelectionSet();
		for (auto* Step : Steps) View->SetNodeSelection(Step, true);
	};
	SelectSteps();
	FSlateRect Bounds;
	if (!TestTrue(TEXT("Selection has bounds"), View->GetBoundsForSelectedNodes(Bounds, 0.0f))) return false;
	auto CheckFrame = [&](const UEdGraphNode_Comment* Comment)
	{
		TestTrue(TEXT("Frame encloses both steps"), Comment->NodePosX <= Bounds.Left && Comment->NodePosY <= Bounds.Top
			&& Comment->NodePosX + Comment->NodeWidth >= Bounds.Right && Comment->NodePosY + Comment->NodeHeight >= Bounds.Bottom);
	};

	if (!TestTrue(TEXT("Native Create Comment from Selection is available and executes"), ExecuteSelectionMenu(*View, Steps[0]))) return false;
	auto Frames = Comments(Graph);
	if (!TestEqual(TEXT("Menu created one frame"), Frames.Num(), 1)) return false;
	CheckFrame(Frames[0]);
	const FGuid MenuFrameId = Frames[0]->NodeGuid;
	TestTrue(TEXT("Undo frame"), GEditor->UndoTransaction());
	TestEqual(TEXT("Undo removed the frame"), Comments(Graph).Num(), 0);
	TestTrue(TEXT("Undo preserved the quest link"), HasLink(Graph, FirstId, SecondId));
	TestTrue(TEXT("Redo frame"), GEditor->RedoTransaction());
	Frames = Comments(Graph);
	if (!TestEqual(TEXT("Redo restored one frame"), Frames.Num(), 1)) return false;
	TestEqual(TEXT("Redo restored the same frame"), Frames[0]->NodeGuid, MenuFrameId);
	SelectSteps();

	auto& Slate = FSlateApplication::Get();
	Slate.SetKeyboardFocus(View->GetGraphPanel()->AsShared());
	const FKeyEvent Key(EKeys::C, FModifierKeysState(), 0, false, 0, 0);
	const bool bHandled = Slate.ProcessKeyDownEvent(Key);
	Slate.ProcessKeyUpEvent(Key);
	if (!TestTrue(TEXT("C reached the graph editor"), bHandled)) return false;
	Frames = Comments(Graph);
	if (!TestEqual(TEXT("C added exactly one more frame"), Frames.Num(), 2)) return false;
	for (const auto* Frame : Frames) CheckFrame(Frame);

	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	UPackage* ReadPackage = CreatePackage(*NewPackageName());
	ON_SCOPE_EXIT
	{
		ResetLoaders(ReadPackage);
		ResetLoaders(Fixture.Package);
		IFileManager::Get().Delete(*Filename);
		FAssetRegistryModule::PackageDeleted(Fixture.Package);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename), false, false);
	};
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	if (!TestTrue(TEXT("Save the edited asset"), UPackage::SavePackage(Fixture.Package, Fixture.Graph, *Filename, Args))) return false;
	Assets->CloseAllEditorsForAsset(Fixture.Graph);
	View.Reset();

	// Load from disk under a fresh package name so looking up the already-open UObject cannot pass.
	FLinkerInstancingContext Instancing;
	Instancing.AddPackageMapping(Fixture.Package->GetFName(), ReadPackage->GetFName());
	UPackage* Loaded = LoadPackage(ReadPackage, *PackageName, LOAD_None, nullptr, &Instancing);
	UQuestlineGraph* Reopened = Loaded ? FindObjectFast<UQuestlineGraph>(Loaded, Fixture.Graph->GetFName()) : nullptr;
	if (!TestTrue(TEXT("Reopened an independent asset from disk"), Reopened && Reopened != Fixture.Graph)) return false;
	ON_SCOPE_EXIT
	{
		Assets->CloseAllEditorsForAsset(Reopened);
		// The graph fixture retires the original graph. Its separately loaded copy must be retired too.
		Reopened->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_DoNotDirty | REN_NonTransactional);
	};
	if (!TestTrue(TEXT("Open the saved graph in the editor"), Assets->OpenEditorForAsset(Reopened))) return false;
	Frames = Comments(Reopened->QuestlineEdGraph);
	TestEqual(TEXT("Both frames persisted"), Frames.Num(), 2);
	for (const auto* Frame : Frames) CheckFrame(Frame);
	TestTrue(TEXT("Quest link persisted"), HasLink(Reopened->QuestlineEdGraph, FirstId, SecondId));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestGraphNativeCommands, "SimpleQuest.GraphEditor.NativeEditingContract",
	QuestGraphEditingTests::Flags)
bool FQuestGraphNativeCommands::RunTest(const FString& Parameters)
{
	using namespace QuestGraphEditingTests;
	FGraphFixture Quest(*NewPackageName());
	UEdGraph* QuestGraph = Quest.Graph->QuestlineEdGraph;
	TArray<UQuestlineNode_Step*> Steps;
	QuestGraph->GetNodesOfClass(Steps);
	UEdGraphPin* QuestOutput = Steps[0]->FindPinChecked(TEXT("Any Outcome"));
	UEdGraphPin* QuestInput = Steps[1]->FindPinChecked(TEXT("Activate"));
	if (!TestTrue(TEXT("Quest edge established"), QuestGraph->GetSchema()->TryCreateConnection(QuestOutput, QuestInput))) return false;

	UPackage* Package = CreatePackage(*(TEXT("/Temp/Automation/SimpleQuest/") + FGuid::NewGuid().ToString() + TEXT("/BP_EditingFixture")));
	UBlueprint* BP = FKismetEditorUtilities::CreateBlueprint(AActor::StaticClass(), Package, TEXT("BP_EditingFixture"), BPTYPE_Normal);
	if (!BP || !TestFalse(TEXT("Real Blueprint event graph exists"), BP->UbergraphPages.IsEmpty())) return false;
	UEdGraph* K2 = BP->UbergraphPages[0];
	auto Branch = [K2]()
	{
		FGraphNodeCreator<UK2Node_IfThenElse> Creator(*K2);
		UK2Node_IfThenElse* Node = Creator.CreateNode();
		Creator.Finalize();
		return Node;
	};
	auto* BranchA = Branch();
	auto* BranchB = Branch();
	BranchB->NodePosX = 576;
	UEdGraphPin* K2Output = BranchA->GetThenPin();
	if (!TestTrue(TEXT("Blueprint edge established"), K2->GetSchema()->TryCreateConnection(K2Output, BranchB->GetExecPin()))) return false;

	UAssetEditorSubsystem* Assets = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	ON_SCOPE_EXIT
	{
		Assets->CloseAllEditorsForAsset(BP);
		Assets->CloseAllEditorsForAsset(Quest.Graph);
		Package->SetDirtyFlag(false);
	};
	Assets->OpenEditorForAsset(BP);
	FKismetEditorUtilities::BringKismetToFocusAttentionOnObject(K2);
	auto Native = SGraphEditor::FindGraphEditorForGraph(K2);
	Assets->OpenEditorForAsset(Quest.Graph);
	auto Story = SGraphEditor::FindGraphEditorForGraph(QuestGraph);
	if (!TestTrue(TEXT("Both asset editors created their graph views"), Native && Story)) return false;

	auto Select = [](SGraphEditor& View, UEdGraphNode* A, UEdGraphNode* B)
	{
		FocusView(View);
		View.GetGraphPanel()->Update();
		View.SlatePrepass(1.f);
		View.ClearSelectionSet();
		View.SetNodeSelection(A, true);
		View.SetNodeSelection(B, true);
	};
	FMenuSnapshot Reference, Actual;
	Select(*Native, BranchA, BranchB);
	if (!TestTrue(TEXT("Visible Blueprint node menu"), Reference.Read(*Native, BranchA))) return false;
	Select(*Story, Steps[0], Steps[1]);
	if (!TestTrue(TEXT("Visible quest node menu"), Actual.Read(*Story, Steps[0]))) return false;
	const auto& Generic = FGenericCommands::Get();
	const auto& GraphCommands = FGraphEditorCommands::Get();
	const TArray<TSharedPtr<FUICommandInfo>> SharedCommands = {Generic.Delete, Generic.Cut, Generic.Copy, Generic.Duplicate,
		GraphCommands.ReconstructNodes, GraphCommands.BreakNodeLinks};
	for (const auto& Command : SharedCommands)
	{
		const FName Name = Command->GetCommandName();
		const bool* Stock = Reference.Items.Find(Name);
		const bool* Plugin = Actual.Items.Find(Name);
		TestNotNull(*FString::Printf(TEXT("Reference exposes %s"), *Name.ToString()), Stock);
		TestNotNull(*FString::Printf(TEXT("Story exposes %s"), *Name.ToString()), Plugin);
		if (Stock && Plugin) TestEqual(*Name.ToString(), *Plugin, *Stock);
	}
	for (const FName Name : {FName(TEXT("Alignment")), Generic.Rename->GetCommandName(), FName(TEXT("MultiCommentDesc"))})
	{
		TestTrue(*FString::Printf(TEXT("Stock menu includes %s"), *Name.ToString()), Reference.Items.Contains(Name));
		TestTrue(*FString::Printf(TEXT("Story menu includes %s"), *Name.ToString()), Actual.Items.Contains(Name));
	}
	if (TestTrue(TEXT("Actual menu command lists"), Reference.Commands && Actual.Commands))
	{
		const TArray<TSharedPtr<FUICommandInfo>> Layout = {GraphCommands.AlignNodesTop, GraphCommands.AlignNodesMiddle,
			GraphCommands.AlignNodesBottom, GraphCommands.AlignNodesLeft, GraphCommands.AlignNodesCenter,
			GraphCommands.AlignNodesRight, GraphCommands.DistributeNodesHorizontally, GraphCommands.DistributeNodesVertically,
			GraphCommands.StackNodesHorizontally, GraphCommands.StackNodesVertically, GraphCommands.StraightenConnections};
		for (const auto& Command : Layout)
		{
			const bool bReference = Reference.Commands->CanExecuteAction(Command.ToSharedRef());
			TestTrue(*FString::Printf(TEXT("Quest maps %s"), *Command->GetCommandName().ToString()),
				Actual.Commands->GetActionForCommand(Command) != nullptr);
			TestEqual(*Command->GetCommandName().ToString(), Actual.Commands->CanExecuteAction(Command.ToSharedRef()), bReference);
		}
		auto CheckAlignment = [&](SGraphEditor& View, const FUICommandList& Commands, UEdGraphNode* A, UEdGraphNode* B)
		{
			Select(View, A, B);
			A->NodePosY = 64;
			B->NodePosY = 384;
			if (!TestTrue(TEXT("The graph executes native Align Top"), Commands.TryExecuteAction(GraphCommands.AlignNodesTop.ToSharedRef()))) return;
			TestEqual(TEXT("Align Top puts both nodes at one height"), A->NodePosY, B->NodePosY);
			TestTrue(TEXT("Undo restores the initial heights"), GEditor->UndoTransaction() && A->NodePosY == 64 && B->NodePosY == 384);
			TestTrue(TEXT("Redo restores the aligned heights"), GEditor->RedoTransaction() && A->NodePosY == B->NodePosY);
		};
		CheckAlignment(*Native, *Reference.Commands, BranchA, BranchB);
		CheckAlignment(*Story, *Actual.Commands, Steps[0], Steps[1]);
	}
	FMenuSnapshot StockPin, StoryPin;
	FocusView(*Native);
	const bool bStockPin = TestTrue(TEXT("Blueprint pin menu"), StockPin.Read(*Native, BranchA, K2Output));
	FocusView(*Story);
	if (TestTrue(TEXT("Story pin menu"), StoryPin.Read(*Story, Steps[0], QuestOutput)) && bStockPin)
	{
		for (const FName Name : {GraphCommands.BreakThisLink->GetCommandName(), GraphCommands.SelectAllOutputNodes->GetCommandName()})
		{
			TestTrue(*FString::Printf(TEXT("Stock pin includes %s"), *Name.ToString()), StockPin.Items.Contains(Name));
			TestTrue(*FString::Printf(TEXT("Story pin includes %s"), *Name.ToString()), StoryPin.Items.Contains(Name));
		}
	}
	FocusView(*Native);
	TestTrue(TEXT("Ctrl+A selects all in stock graph"), Press(*Native, EKeys::A, true));
	TestEqual(TEXT("Native selection count"), Native->GetSelectedNodes().Num(), K2->Nodes.Num());
	FocusView(*Story);
	TestTrue(TEXT("Ctrl+A selects all in story graph"), Press(*Story, EKeys::A, true));
	TestEqual(TEXT("Story selection count"), Story->GetSelectedNodes().Num(), QuestGraph->Nodes.Num());
	auto CheckSurface = [this](SGraphEditor& View, UEdGraphPin* Output, UEdGraphPin* Input)
	{
		FocusView(View);
		SGraphPanel* Panel = View.GetGraphPanel();
		UEdGraph* Graph = View.GetCurrentGraph();
		const FVector2f Where(144, 96);
		const auto Search = Panel->SummonContextMenu(Panel->GetCachedGeometry().LocalToAbsolute(Where), Where, nullptr, nullptr, {});
		TestTrue(TEXT("Background opens searchable node palette"), Search.IsValid() && Search->SupportsKeyboardFocus());
		Panel->DismissContextMenu();
		Panel->Update();
		const auto Node = Panel->GetNodeWidgetFromGuid(Output->GetOwningNode()->NodeGuid);
		const auto Pin = Node ? Node->FindWidgetForPin(Output) : nullptr;
		if (!TestTrue(TEXT("Live output pin widget"), Pin.IsValid())) return;
		UEdGraphNode* Source = Output->GetOwningNode();
		const FVector2f OriginalPosition(Source->NodePosX, Source->NodePosY);
		const FVector2f MovedPosition = OriginalPosition + FVector2f(64, 32);
		const auto MoveNode = [&]
		{
			const FScopedTransaction Move(INVTEXT("Move a graph node"));
			SGraphNode::FNodeSet MovedNodes;
			Node->MoveTo(MovedPosition, MovedNodes);
		};
		MoveNode();
		const auto At = [Source](const FVector2f& Position)
		{
			return Source->NodePosX == Position.X && Source->NodePosY == Position.Y;
		};
		if (!TestTrue(TEXT("Moving through the native graph widget changes the model"), At(MovedPosition))) return;
		const FPointerEvent AltClick(0, Where, Where, {EKeys::LeftMouseButton}, EKeys::LeftMouseButton, 0.f,
			FModifierKeysState(false, false, false, false, true, false, false, false, false));
		Pin->OnPinMouseDown(Pin->GetCachedGeometry(), AltClick);
		const auto Connected = [&] { return Output->LinkedTo.Contains(Input) && Input->LinkedTo.Contains(Output); };
		const auto Disconnected = [&] { return !Output->LinkedTo.Contains(Input) && !Input->LinkedTo.Contains(Output); };
		TestTrue(TEXT("Alt+click disconnects both ends"), Disconnected());
		TestFalse(TEXT("The schema refuses an invalid wire without adding an undo step"), Graph->GetSchema()->TryCreateConnection(Output, Output));
		const int32 Before = Graph->Nodes.Num();
		TestTrue(TEXT("The first Undo restores the wire only"), GEditor->UndoTransaction() && Connected() && At(MovedPosition));
		TestTrue(TEXT("The second Undo restores the position only"), GEditor->UndoTransaction() && Connected() && At(OriginalPosition));
		TestTrue(TEXT("The first Redo repeats the move only"), GEditor->RedoTransaction() && Connected() && At(MovedPosition));
		TestTrue(TEXT("The second Redo detaches both ends without moving the node"), GEditor->RedoTransaction()
			&& Disconnected() && At(MovedPosition) && Graph->Nodes.Num() == Before);
		if (!TestTrue(TEXT("Restore the original wire and position for reroute"), GEditor->UndoTransaction()
			&& GEditor->UndoTransaction() && Connected() && At(OriginalPosition))) return;
		{
			const FScopedTransaction Group(INVTEXT("Move the node and disconnect it as one edit"));
			MoveNode();
			Graph->GetSchema()->BreakSinglePinLink(Output, Input);
		}
		TestTrue(TEXT("The grouped edit moves the node and detaches both ends"), At(MovedPosition) && Disconnected());
		TestTrue(TEXT("One native Undo restores the entire grouped edit"), GEditor->UndoTransaction() && At(OriginalPosition)
			&& Connected() && Graph->Nodes.Num() == Before);
		TestTrue(TEXT("One native Redo repeats the entire grouped edit"), GEditor->RedoTransaction() && At(MovedPosition)
			&& Disconnected() && Graph->Nodes.Num() == Before);
		if (!TestTrue(TEXT("Restore the original node and wire after the grouped edit"), GEditor->UndoTransaction()
			&& At(OriginalPosition) && Connected())) return;
		Graph->GetSchema()->OnPinConnectionDoubleCicked(Output, Input, Where);
		const auto ViaReroute = [&]
		{
			return Graph->Nodes.Num() == Before + 1 && Disconnected()
				&& Output->LinkedTo.Num() == 1 && Input->LinkedTo.Num() == 1
				&& Output->LinkedTo[0]->GetOwningNode() == Input->LinkedTo[0]->GetOwningNode();
		};
		TestTrue(TEXT("Double-click splits the wire through one reroute"), ViaReroute());
		TestTrue(TEXT("Undo rerouting restores the original wire"), GEditor->UndoTransaction() && Connected() && Graph->Nodes.Num() == Before);
		TestTrue(TEXT("Redo reconstructs both parts of the reroute"), GEditor->RedoTransaction() && ViaReroute());
		TestTrue(TEXT("Restore the original wire after the comparison"), GEditor->UndoTransaction() && Connected());
		View.ClearSelectionSet();
		View.SetNodeSelection(Source, true);
		FMenuSnapshot Menu;
		if (!TestTrue(TEXT("The node menu can disconnect the wire"), Menu.Read(View, Source) && Menu.Commands
			&& Menu.Commands->TryExecuteAction(FGraphEditorCommands::Get().BreakNodeLinks.ToSharedRef()))) return;
		TestTrue(TEXT("The menu command detaches both ends"), Disconnected());
		TestTrue(TEXT("Undo the menu command restores both ends"), GEditor->UndoTransaction() && Connected());
		TestTrue(TEXT("Redo the menu command detaches both ends"), GEditor->RedoTransaction() && Disconnected());
		TestTrue(TEXT("Restore the link for the rest of the comparison"), GEditor->UndoTransaction() && Connected());
	};
	CheckSurface(*Native, K2Output, BranchB->GetExecPin());
	CheckSurface(*Story, QuestOutput, QuestInput);

	FString PreviousClipboard;
	FPlatformApplicationMisc::ClipboardPaste(PreviousClipboard);
	ON_SCOPE_EXIT { FPlatformApplicationMisc::ClipboardCopy(*PreviousClipboard); };
	auto CheckClipboard = [this, &Select, &Generic](SGraphEditor& View, UEdGraphNode* A, UEdGraphNode* B)
	{
		UEdGraph* Graph = View.GetCurrentGraph();
		Select(View, A, B);
		const int32 Before = Graph->Nodes.Num();
		FMenuSnapshot Menu;
		if (!TestTrue(TEXT("Clipboard commands use the open menu"), Menu.Read(View, A) && Menu.Commands)) return;
		if (!TestTrue(TEXT("Menu targets both selected source nodes"),
			View.GetSelectedNodes().Contains(A) && View.GetSelectedNodes().Contains(B) && View.GetSelectedNodes().Num() == 2)) return;
		const FString FirstName = TEXT("Name=\"") + A->GetName() + TEXT("\"");
		const FString SecondName = TEXT("Name=\"") + B->GetName() + TEXT("\"");
		// Windows can briefly deny access to the shared clipboard. Retry only while the graph is unchanged.
		for (int32 Attempt = 0; Attempt < 6 && Graph->Nodes.Num() == Before; ++Attempt)
		{
			if (Attempt > 0) FPlatformProcess::SleepNoStats(0.03f);
			if (!TestTrue(TEXT("Copy selected nodes"), Menu.Commands->TryExecuteAction(Generic.Copy.ToSharedRef()))) return;
			FString Contents;
			FPlatformApplicationMisc::ClipboardPaste(Contents);
			if (Contents.Contains(FirstName) && Contents.Contains(SecondName)) Press(View, EKeys::V, true);
		}
		if (!TestEqual(TEXT("Paste adds two nodes"), Graph->Nodes.Num(), Before + 2)) return;
		const auto Copies = View.GetSelectedNodes();
		if (!TestTrue(TEXT("Paste selects only the two new nodes"), Copies.Num() == 2 && !Copies.Contains(A) && !Copies.Contains(B))) return;
		bool bInternalEdge = false;
		for (UObject* Object : Copies)
		{
			auto* Copy = CastChecked<UEdGraphNode>(Object);
			TestTrue(TEXT("Pasted nodes have fresh ids"), Copy->NodeGuid != A->NodeGuid && Copy->NodeGuid != B->NodeGuid);
			for (const auto* Pin : Copy->Pins)
				for (const auto* Peer : Pin->LinkedTo) bInternalEdge |= Copies.Contains(Peer->GetOwningNode());
		}
		TestTrue(TEXT("Internal link survives clipboard round trip"), bInternalEdge);
		Press(View, EKeys::Delete);
		TestEqual(TEXT("Delete affects the pasted pair only"), Graph->Nodes.Num(), Before);
		TestTrue(TEXT("Undo Delete restores those exact pasted nodes"),
			GEditor->UndoTransaction() && Graph->Nodes.Num() == Before + 2 && Algo::AllOf(Copies, [Graph](UObject* Node)
				{ return Graph->Nodes.Contains(Cast<UEdGraphNode>(Node)); }));
		TestTrue(TEXT("Redo Delete removes the restored pair"), GEditor->RedoTransaction() && Graph->Nodes.Num() == Before);
		Select(View, A, B);
		Press(View, EKeys::D, true);
		TestEqual(TEXT("Duplicate creates a pair"), Graph->Nodes.Num(), Before + 2);
		const auto Duplicates = View.GetSelectedNodes();
		TestTrue(TEXT("Undo duplicate"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo recovers the original graph"), Graph->Nodes.Num(), Before);
		const bool bRedone = GEditor->RedoTransaction();
		TestTrue(TEXT("Redo restores both duplicated identities"), bRedone && Graph->Nodes.Num() == Before + 2
			&& Duplicates.Num() == 2 && Algo::AllOf(Duplicates, [Graph](UObject* Node)
				{ return Graph->Nodes.Contains(Cast<UEdGraphNode>(Node)); }));
		TestTrue(TEXT("Undo leaves the original graph for read-only checks"), GEditor->UndoTransaction() && Graph->Nodes.Num() == Before);
	};
	CheckClipboard(*Native, BranchA, BranchB);
	CheckClipboard(*Story, Steps[0], Steps[1]);

	const auto CheckReadOnly = [&, this](SGraphEditor& View, UEdGraphNode* A, UEdGraphNode* B,
		UEdGraphPin* Output, UEdGraphPin* Input)
	{
		Select(View, A, B);
		FMenuSnapshot OpenMenu;
		TArray<bool> Enabled;
		if (!TestTrue(TEXT("The existing node menu has editing commands"), OpenMenu.Read(View, A) && OpenMenu.Commands))
			return Enabled;

		UEdGraph* Graph = View.GetCurrentGraph();
		const int32 Before = Graph->Nodes.Num();
		const FIntPoint BeforePosition(B->NodePosX, B->NodePosY);
		Graph->bEditable = false;
		ON_SCOPE_EXIT { Graph->bEditable = true; };
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
		View.GetGraphPanel()->UpdateAllAttributes();
#endif
		for (const auto& Command : {Generic.Copy, Generic.Cut, Generic.Delete, Generic.Duplicate, GraphCommands.BreakNodeLinks})
		{
			const bool bCopy = Command == Generic.Copy;
			Enabled.Add(OpenMenu.Commands->CanExecuteAction(Command.ToSharedRef()));
			if (!bCopy) OpenMenu.Commands->TryExecuteAction(Command.ToSharedRef());
		}

		Press(View, EKeys::Delete);
		Press(View, EKeys::D, true);
		TestEqual(TEXT("A menu opened before the graph became read-only cannot change its nodes"), Graph->Nodes.Num(), Before);
		TestTrue(TEXT("Read-only preserves the original edge"), Output->LinkedTo.Contains(Input));
		TestTrue(TEXT("Read-only preserves layout and selection"), FIntPoint(B->NodePosX, B->NodePosY) == BeforePosition
			&& View.GetSelectedNodes().Contains(A) && View.GetSelectedNodes().Contains(B));
		return Enabled;
	};
	const auto ReferenceReadOnly = CheckReadOnly(*Native, BranchA, BranchB, K2Output, BranchB->GetExecPin());
	const auto StoryReadOnly = CheckReadOnly(*Story, Steps[0], Steps[1], QuestOutput, QuestInput);
	TestTrue(TEXT("Live read-only changes match the stock Blueprint for Copy, Cut, Delete, Duplicate and Break Links"),
		ReferenceReadOnly.Num() == 5 && StoryReadOnly == ReferenceReadOnly);
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
	Story->GetGraphPanel()->UpdateAllAttributes();
	Native->GetGraphPanel()->UpdateAllAttributes();
#endif

	// A custom toolkit may bind the same chord as the quest panel. Feed the real UE panel.
	{
		FGraphFixture Custom(*NewPackageName());
		auto* Graph = Custom.Graph->QuestlineEdGraph.Get();
		TArray<UQuestlineNode_Step*> CustomSteps;
		Graph->GetNodesOfClass(CustomSteps);
		const auto Count = Graph->Nodes.Num();
		int32 Calls = 0;
		SGraphEditor::FGraphEditorEvents Events;
		Events.OnSpawnNodeByShortcutAtLocation.BindLambda([&Calls](FInputChord Chord, const FVector2f&)
		{
			if (Chord.Key != EKeys::W) return FReply::Unhandled();
			++Calls;
			return FReply::Handled();
		});
		auto Panel = SNew(SQuestlineGraphPanel, Graph, TSharedPtr<FUICommandList>{}).GraphEvents(Events);
		auto* Canvas = Panel->GetGraphEditor()->GetGraphPanel();
		Canvas->Update();
		Canvas->OnBeginMakingConnection(CustomSteps[0]->FindPinChecked(TEXT("Any Outcome")));
		Canvas->OnKeyDown(Canvas->GetCachedGeometry(), FKeyEvent(EKeys::W, FModifierKeysState(), 0, false, 0, 0));
		Canvas->OnStopMakingConnection(true);
		TestEqual(TEXT("The supplied editor handles the chord once"), Calls, 1);
		TestEqual(TEXT("A consumed shortcut does not spawn a second node"), Graph->Nodes.Num(), Count);

		// Menu selection happens after the drag operation has ended. Only UE's FromPin survives.
		UQuestlineGraphSchema::ClearActiveDragFromPin();
		UEdGraphPin* Source = CustomSteps[0]->FindPinChecked(TEXT("Any Outcome"));
		FGraphContextMenuBuilder Menu(Graph);
		Menu.FromPin = Source;
		Graph->GetSchema()->GetGraphContextActions(Menu);
		bool bObserved = false;
		const FDelegateHandle Observer = Graph->AddOnGraphChangedHandler(FOnGraphChanged::FDelegate::CreateLambda(
			[&](const FEdGraphEditAction& Change)
			{
				if (Change.Action & GRAPHACTION_AddNode)
					bObserved |= UQuestlineGraphSchema::GetActiveDragFromPin() == Source;
			}));
		auto Action = Menu.GetAction(0).Actions[0];
		auto* Added = Action->PerformAction(Graph, Source, FVector2f(512, 128), false);
		Graph->RemoveOnGraphChangedHandler(Observer);
		TestNotNull(TEXT("A real schema action produced a node"), Added);
		TestTrue(TEXT("A post-drop graph listener sees the source during insertion"), bObserved);
		TestNull(TEXT("The next action cannot inherit the pin"), UQuestlineGraphSchema::GetActiveDragFromPin());
	}
	FocusView(*Story);
	{
		const auto Window = SNew(SWindow);
		FSlateWindowElementList Elements(Window);
		const FSlateRect Clip(0, 0, 200, 200);
		TUniquePtr<FConnectionDrawingPolicy> Policy(QuestGraph->GetSchema()->CreateConnectionDrawingPolicy(
			0, 1, 1.f, Clip, Elements, QuestGraph));
		if (!Policy) return false;
		Policy->DrawPreviewConnector(Story->GetCachedGeometry(), FVector2f(1, 1), FVector2f(150, 150), QuestOutput);
		TestTrue(TEXT("A drawing preview supplies the legacy source pin"), UQuestlineGraphSchema::GetActiveDragFromPin() == QuestOutput);
		UQuestlineGraphSchema::ClearActiveDragFromPin();
	}
	UQuestlineGraphSchema::SetActiveDragFromPin(QuestOutput);
	TestTrue(TEXT("The caller can read its drag"), UQuestlineGraphSchema::GetActiveDragFromPin() == QuestOutput);
	FocusView(*Native);
	TestNull(TEXT("Changing tabs retires the legacy drag"), UQuestlineGraphSchema::GetActiveDragFromPin());
	UQuestlineGraphSchema::ClearActiveDragFromPin();

	// A held creation shortcut is handled by the focused panel only while its own preview is live.
	const int32 StockCount = K2->Nodes.Num(), StoryCount = QuestGraph->Nodes.Num();
	FocusView(*Story);
	QuestOutput = Steps[0]->FindPinChecked(TEXT("Any Outcome"));
	Story->GetGraphPanel()->Update();
	const FKeyEvent SpawnKey(EKeys::W, FModifierKeysState(), 0, false, 0, 0);
	auto SendWireShortcut = [&] { Story->GetGraphPanel()->OnKeyDown(Story->GetGraphPanel()->GetCachedGeometry(), SpawnKey); };
	Story->GetGraphPanel()->OnBeginMakingConnection(QuestOutput);
	Story->GetGraphPanel()->OnStopMakingConnection(true);
	SendWireShortcut();
	TestEqual(TEXT("Cancelled wire shortcut creates nothing"), QuestGraph->Nodes.Num(), StoryCount);
	Story->GetGraphPanel()->OnBeginMakingConnection(QuestOutput);
	SendWireShortcut();
	Story->GetGraphPanel()->OnStopMakingConnection(true);
	TestEqual(TEXT("Live wire shortcut spawns one quest step"), QuestGraph->Nodes.Num(), StoryCount + 1);
	if (QuestGraph->Nodes.Num() == StoryCount + 1)
	{
		UEdGraphNode* Added = QuestGraph->Nodes.Last();
		TestTrue(TEXT("New step wired to the initiating pin"), QuestOutput->LinkedTo.ContainsByPredicate(
			[Added](const UEdGraphPin* Pin) { return Pin && Pin->GetOwningNode() == Added; }));
	}
	TestEqual(TEXT("Other open graph had no spawn"), K2->Nodes.Num(), StockCount);
	FocusView(*Story);
	Story->ClearSelectionSet();
	Story->SetNodeSelection(Steps[0], true);
	Press(*Story, EKeys::C, true);
	if (Reference.Commands)
		TestFalse(TEXT("A quest step cannot be pasted into a Blueprint"), Reference.Commands->CanExecuteAction(Generic.Paste.ToSharedRef()));
	// Simulate a changed node definition. Refresh must call the node lifecycle and preserve existing authoring.
	Steps[0]->bShowDeactivationPins = true;
	if (auto* Old = Steps[0]->FindPin(TEXT("Deactivate"))) Steps[0]->RemovePin(Old);
	const FGuid PinId = Steps[0]->FindPinChecked(TEXT("Any Outcome"))->PinId;
	FMenuSnapshot Single;
	if (!TestTrue(TEXT("Refresh menu targets the original step"), Single.Read(*Story, Steps[0]) && Single.Commands
		&& Story->GetSelectedNodes().Num() == 1 && Story->GetSelectedNodes().Contains(Steps[0]))) return false;
	if (TestTrue(TEXT("Refresh from the real graph menu"), Single.Commands->TryExecuteAction(GraphCommands.ReconstructNodes.ToSharedRef())))
	{
		TestNotNull(TEXT("Refresh reconciles the pin layout"), Steps[0]->FindPin(TEXT("Deactivate")));
		const auto* Updated = Steps[0]->FindPinChecked(TEXT("Any Outcome"));
		TestEqual(TEXT("Refresh preserves stable pin id"), Updated->PinId, PinId);
		TestFalse(TEXT("Refresh preserves a live connection"), Updated->LinkedTo.IsEmpty());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestGraphMixedEditing, "SimpleQuest.GraphEditor.ExtensionSelectionAndReadOnly",
	QuestGraphEditingTests::Flags)
bool FQuestGraphMixedEditing::RunTest(const FString& Parameters)
{
	using namespace QuestGraphEditingTests;
	FGraphFixture First(*NewPackageName()), Second(*NewPackageName());
	UEdGraph* Graph = First.Graph->QuestlineEdGraph;
	UEdGraph* GraphB = Second.Graph->QuestlineEdGraph;
	TArray<UQuestlineNode_Step*> Steps;
	Graph->GetNodesOfClass(Steps);
	FGraphNodeCreator<UQuestEditingTestNode> Creator(*Graph);
	auto* Unique = Creator.CreateNode();
	Creator.Finalize();
	const auto Id = Unique->NodeGuid;
	auto* Source = Steps[0]->FindPinChecked(TEXT("Any Outcome"));
	auto* Dest = Unique->FindPinChecked(TEXT("Activate"));
	if (!TestTrue(TEXT("Mixed selection has edge"), Graph->GetSchema()->TryCreateConnection(Source, Dest))) return false;
	UAssetEditorSubsystem* Assets = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	Assets->OpenEditorForAsset(Second.Graph);
	Assets->OpenEditorForAsset(First.Graph);
	ON_SCOPE_EXIT { Assets->CloseAllEditorsForAsset(First.Graph); Assets->CloseAllEditorsForAsset(Second.Graph); };
	auto View = SGraphEditor::FindGraphEditorForGraph(Graph);
	auto Other = SGraphEditor::FindGraphEditorForGraph(GraphB);
	if (!TestTrue(TEXT("Two separate real views"), View && Other)) return false;
	Other->SetNodeSelection(GraphB->Nodes[0], true);
	const int32 OtherCount = GraphB->Nodes.Num();
	FocusView(*View);
	View->GetGraphPanel()->Update();
	View->SetNodeSelection(Steps[0], true);
	View->SetNodeSelection(Unique, true);
	FMenuSnapshot Menu;
	if (!TestTrue(TEXT("Menu on unregistered extension node"), Menu.Read(*View, Unique))) return false;
	TestTrue(TEXT("Extension inherits Copy"), Menu.Items.Contains(FGenericCommands::Get().Copy->GetCommandName()));
	FString Clipboard;
	FPlatformApplicationMisc::ClipboardPaste(Clipboard);
	ON_SCOPE_EXIT { FPlatformApplicationMisc::ClipboardCopy(*Clipboard); };
	Press(*View, EKeys::X, true);
	TestTrue(TEXT("Cut keeps non-duplicatable node"), Graph->Nodes.Contains(Unique));
	TestFalse(TEXT("Cut removes the transferable node"), Graph->Nodes.Contains(Steps[0]));
	FString Copied;
	FPlatformApplicationMisc::ClipboardPaste(Copied);
	TestFalse(TEXT("Clipboard has no non-transferable node"), Copied.Contains(Unique->GetClass()->GetPathName()));
	TestTrue(TEXT("Cut is undoable"), GEditor->UndoTransaction());
	TestTrue(TEXT("Undo restores the original edge"), Source->LinkedTo.Contains(Dest));
	TestEqual(TEXT("Identity preserved"), Unique->NodeGuid, Id);
	TestTrue(TEXT("Redo cut"), GEditor->RedoTransaction());
	TestTrue(TEXT("Protected identity also survives redo"), Graph->Nodes.Contains(Unique));
	Graph->bEditable = false;
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
	View->GetGraphPanel()->UpdateAllAttributes();
#endif
	const int32 Before = Graph->Nodes.Num();
	View->ClearSelectionSet();
	View->SetNodeSelection(Steps[1], true);
	TestFalse(TEXT("Graph respects asset edit permission"), View->GetGraphPanel()->IsGraphEditable());
	Press(*View, EKeys::Delete);
	TestEqual(TEXT("Read-only Delete leaves nodes intact"), Graph->Nodes.Num(), Before);
	auto* ReadOnlyLink = Steps[1]->FindPinChecked(TEXT("Any Outcome"));
	Steps[1]->NodePosX = 0;
	Steps[1]->NodePosY = 32;
	Unique->NodePosX = 500;
	Unique->NodePosY = 384;
	Graph->bEditable = true;
	const bool bWired = Graph->GetSchema()->TryCreateConnection(ReadOnlyLink, Unique->FindPinChecked(TEXT("Activate")));
	Graph->bEditable = false;
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
	View->GetGraphPanel()->UpdateAllAttributes();
#endif
	if (TestTrue(TEXT("Read-only alignment fixture has a wire"), bWired))
	{
		View->SetNodeSelection(Unique, true);
		Press(*View, EKeys::Q);
		TestEqual(TEXT("Q keeps source position in read-only mode"), Steps[1]->NodePosY, 32);
		TestEqual(TEXT("Q keeps destination position in read-only mode"), Unique->NodePosY, 384);
	}
	TestEqual(TEXT("Other graph selection unchanged"), Other->GetSelectedNodes().Num(), 1);
	TestEqual(TEXT("Other graph contents unchanged"), GraphB->Nodes.Num(), OtherCount);
	Graph->bEditable = true;
	TArray<UQuestlineNode_Step*> OtherSteps;
	GraphB->GetNodesOfClass(OtherSteps);
	auto* Here = Steps[1]->FindPinChecked(TEXT("Any Outcome"));
	auto* There = OtherSteps[0]->FindPinChecked(TEXT("Activate"));
	const auto* Schema = Graph->GetSchema();
	if (!TestEqual(TEXT("Cannot offer a wire across different assets"),
		Schema->CanCreateConnection(Here, There).Response, CONNECT_RESPONSE_DISALLOW)) return false;
	TestFalse(TEXT("A dropped wire cannot change the other asset"), Schema->TryCreateConnection(Here, There));
	TestFalse(TEXT("Target pin in other asset retains its state"), There->LinkedTo.Contains(Here));
	if (There->LinkedTo.Contains(Here)) Here->BreakLinkTo(There);
	// The same target already reachable by double-click must be reachable by the native navigation command.
	FGraphNodeCreator<UQuestlineNode_Quest> InnerCreator(*Graph);
	auto* Nested = InnerCreator.CreateNode();
	InnerCreator.Finalize();
	if (!TestNotNull(TEXT("Nested quest has its own graph"), Nested->GetInnerGraph())) return false;
	FocusView(*View);
	View->GetGraphPanel()->Update();
	View->ClearSelectionSet();
	View->SetNodeSelection(Nested, true);
	FMenuSnapshot Navigation;
	if (!TestTrue(TEXT("Nested quest navigation menu"), Navigation.Read(*View, Nested))) return false;
	const auto Go = FGraphEditorCommands::Get().GoToDefinition.ToSharedRef();
	TestTrue(TEXT("Nested graph advertises Go To Definition"), Navigation.Items.Contains(Go->GetCommandName()));
	if (Navigation.Commands && Navigation.Commands->CanExecuteAction(Go))
	{
		Navigation.Commands->TryExecuteAction(Go);
		View.Reset();
		auto Inside = SGraphEditor::FindGraphEditorForGraph(Nested->GetInnerGraph());
		if (TestTrue(TEXT("Native navigation opened the nested graph"), Inside.IsValid()))
		{
			Press(*Inside, EKeys::LeftBracket, true);
			auto Root = SGraphEditor::FindGraphEditorForGraph(Graph);
			if (!TestTrue(TEXT("Back returned to the root graph"), Root.IsValid())) return false;
			Inside.Reset();
			Graph->RemoveNode(Nested);
			FocusView(*Root);
			Press(*Root, EKeys::RightBracket, true);
			TestFalse(TEXT("Forward skips the removed quest"), SGraphEditor::FindGraphEditorForGraph(Nested->GetInnerGraph()).IsValid());
		}
	}
	else AddError(TEXT("Native command cannot reach the nested graph"));
	return true;
}

// REQ-NARRATIVE-GRAPH-EDITING. Closing the viewport must not discard the graph or its navigation history.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestGraphReopenViewport, "SimpleQuest.GraphEditor.ReopenViewport",
	QuestGraphEditingTests::Flags)
bool FQuestGraphReopenViewport::RunTest(const FString&)
{
	using namespace QuestGraphEditingTests;
	FGraphFixture Fixture(*NewPackageName());
	auto* Root = Fixture.Graph->QuestlineEdGraph.Get();
	auto* Inner = AddNode<UQuestlineNode_Quest>(*Root)->GetInnerGraph();
	auto* Assets = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	if (!TestTrue(TEXT("Open the asset editor"), Assets->OpenEditorForAsset(Fixture.Graph))) return false;
	ON_SCOPE_EXIT { Assets->CloseAllEditorsForAsset(Fixture.Graph); };
	auto* Instance = Assets->FindEditorForAsset(Fixture.Graph, false);
	if (!TestTrue(TEXT("The questline toolkit owns the viewport"),
		Instance && Instance->GetEditorName() == TEXT("QuestlineGraphEditor"))) return false;
	auto* Toolkit = static_cast<FQuestlineGraphEditor*>(Instance);
	auto Tabs = Toolkit->GetAssociatedTabManager();
	const FTabId TabId(FName(TEXT("QuestlineGraphEditor_GraphViewport")));
	if (!TestTrue(TEXT("Show the graph viewport"), Tabs && Tabs->TryInvokeTab(TabId).IsValid())) return false;
	auto ViewInTab = [&](UEdGraph* Expected) -> TSharedPtr<SGraphEditor>
	{
		auto Tab = Tabs->FindExistingLiveTab(TabId);
		if (!Tab) return nullptr;
		TArray<TSharedRef<SWidget>> Widgets{Tab->GetContent()};
		while (!Widgets.IsEmpty())
		{
			const auto Widget = Widgets.Pop();
			if (Widget->GetType() == TEXT("SGraphEditor"))
			{
				auto View = StaticCastSharedRef<SGraphEditor>(Widget);
				if (View->GetCurrentGraph() == Expected) return View;
			}
			FChildren* Children = Widget->GetChildren();
			for (int32 Index = 0; Index < Children->Num(); ++Index)
				Widgets.Add(Children->GetChildAt(Index));
		}
		return nullptr;
	};
	auto Reopen = [&]
	{
		auto Tab = Tabs->FindExistingLiveTab(TabId);
		if (!Tab) return false;
		Tab->RequestCloseTab();
		Tab.Reset();
		if (Tabs->FindExistingLiveTab(TabId)) return false;
		return Tabs->TryInvokeTab(TabId).IsValid();
	};
	Toolkit->NavigateTo(Inner);
	auto NestedView = ViewInTab(Inner);
	if (!TestTrue(TEXT("The initial nested graph is in the live tab"), NestedView.IsValid())) return false;
	Press(*NestedView, EKeys::LeftBracket, true);
	NestedView.Reset();
	if (!TestTrue(TEXT("Back opens the root with the nested graph in Forward history"), ViewInTab(Root).IsValid())) return false;
	if (!TestTrue(TEXT("Close and reopen the root viewport"), Reopen())) return false;
	auto RootView = ViewInTab(Root);
	if (!TestTrue(TEXT("The reopened tab contains the root graph"), RootView.IsValid())) return false;
	Press(*RootView, EKeys::RightBracket, true);
	RootView.Reset();
	if (!TestTrue(TEXT("Forward still finds the nested graph after tab reopen"), ViewInTab(Inner).IsValid())) return false;
	if (!TestTrue(TEXT("Close and reopen the nested viewport"), Reopen())) return false;
	NestedView = ViewInTab(Inner);
	if (!TestTrue(TEXT("The reopened tab restores the current nested graph"), NestedView.IsValid())) return false;
	Press(*NestedView, EKeys::LeftBracket, true);
	return TestTrue(TEXT("Back still returns to the root graph"), ViewInTab(Root).IsValid());
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPasteSignals, "SimpleQuest.GraphEditor.PasteRemapsLocalSignals", QuestGraphEditingTests::Flags)
bool FQuestPasteSignals::RunTest(const FString& Parameters)
{
	using namespace QuestGraphEditingTests;
	FGraphFixture Fixture(*NewPackageName()), Target(*NewPackageName());
	auto* Graph = Fixture.Graph->QuestlineEdGraph.Get();
	auto* Outer = AddNode<UQuestlineNode_Quest>(*Graph);
	auto* Source = AddNode<UQuestlineNode_Step>(*Outer->GetInnerGraph());
	auto* Inner = AddNode<UQuestlineNode_Quest>(*Outer->GetInnerGraph());
	TArray<UQuestlineNode_Entry*> Entries;
	Inner->GetInnerGraph()->GetNodesOfClass(Entries);
	if (!TestEqual(TEXT("Nested graph has one entry"), Entries.Num(), 1)) return false;
	FIncomingSignalPinSpec& Local = Entries[0]->IncomingSignals.AddDefaulted_GetRef();
	Local.SourceNodeGuid = Source->QuestGuid;
	Local.CachedSourceLabel = TEXT("Source");
	Local.bExposed = true;
	FIncomingSignalPinSpec& External = Entries[0]->IncomingSignals.AddDefaulted_GetRef();
	External.SourceNodeGuid = Source->QuestGuid;
	External.ParentAsset = FSoftObjectPath(Fixture.Graph);
	External.CachedSourceLabel = TEXT("External");
	Inner->GetInnerGraph()->GetSchema()->ReconstructNode(*Entries[0]);
	auto* Destination = AddNode<UQuestlineNode_Step>(*Inner->GetInnerGraph());
	auto* SourcePin = Entries[0]->FindPin(TEXT("Any (Source)"));
	if (!TestNotNull(TEXT("Refresh exposes the source-qualified entry pin"), SourcePin)) return false;
	if (!TestTrue(TEXT("Source-qualified entry leads to a destination"),
		Inner->GetInnerGraph()->GetSchema()->TryCreateConnection(SourcePin, Destination->FindPinChecked(TEXT("Activate"))))) return false;

	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	Editors->OpenEditorForAsset(Fixture.Graph);
	Editors->OpenEditorForAsset(Target.Graph);
	ON_SCOPE_EXIT { Editors->CloseAllEditorsForAsset(Fixture.Graph); Editors->CloseAllEditorsForAsset(Target.Graph); };
	FString Clipboard;
	FPlatformApplicationMisc::ClipboardPaste(Clipboard);
	ON_SCOPE_EXIT { FPlatformApplicationMisc::ClipboardCopy(*Clipboard); };
	auto View = SGraphEditor::FindGraphEditorForGraph(Graph);
	auto TargetView = SGraphEditor::FindGraphEditorForGraph(Target.Graph->QuestlineEdGraph);
	if (!TestTrue(TEXT("Both assets open real graph views"), View && TargetView)) return false;
	FocusView(*View);
	View->SetNodeSelection(Outer, true);
	if (!TestTrue(TEXT("Duplicate command handled"), Press(*View, EKeys::D, true))) return false;

	auto CheckSelection = [&](SGraphEditor& Editor)
	{
		const auto& Selected = Editor.GetSelectedNodes();
		if (!TestEqual(TEXT("Only the copied quest is selected"), Selected.Num(), 1)) return;
		auto* Copy = Cast<UQuestlineNode_Quest>(*Selected.CreateConstIterator());
		if (!TestTrue(TEXT("Copied outer quest exists"), Copy && Copy != Outer && Copy->GetInnerGraph())) return;
		TArray<UQuestlineNode_Step*> Steps;
		TArray<UQuestlineNode_Quest*> Quests;
		Copy->GetInnerGraph()->GetNodesOfClass(Steps);
		Copy->GetInnerGraph()->GetNodesOfClass(Quests);
		if (Steps.Num() != 1 || Quests.Num() != 1) { AddError(TEXT("Nested copy is incomplete")); return; }
		TArray<UQuestlineNode_Entry*> CopiedEntries;
		Quests[0]->GetInnerGraph()->GetNodesOfClass(CopiedEntries);
		if (CopiedEntries.Num() != 1 || CopiedEntries[0]->IncomingSignals.Num() != 2)
		{ AddError(TEXT("Copied entry lost a source")); return; }
		TestNotEqual(TEXT("Copied step has its own identity"), Steps[0]->QuestGuid, Source->QuestGuid);
		TestEqual(TEXT("Copied entry listens to copied source"), CopiedEntries[0]->IncomingSignals[0].SourceNodeGuid, Steps[0]->QuestGuid);
		TestEqual(TEXT("External source keeps its original identity"), CopiedEntries[0]->IncomingSignals[1].SourceNodeGuid, Source->QuestGuid);
		const auto* Pin = CopiedEntries[0]->FindPin(TEXT("Any (Source)"));
		TestTrue(TEXT("Copied entry keeps its outgoing wire"), Pin && Pin->LinkedTo.Num() == 1);
	};
	CheckSelection(*View);
	TestTrue(TEXT("Undo duplicate"), GEditor->UndoTransaction());
	TestTrue(TEXT("Redo duplicate"), GEditor->RedoTransaction());
	FocusView(*TargetView);
	if (TestTrue(TEXT("Paste into a different asset"), Press(*TargetView, EKeys::V, true))) CheckSelection(*TargetView);
	TestEqual(TEXT("Original signal still uses original source"), Entries[0]->IncomingSignals[0].SourceNodeGuid, Source->QuestGuid);
	return true;
}

// REQ-NARRATIVE-GRAPH-EDITING. Re-importing the copied Entry must preserve its real gameplay route.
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

// REQ-NARRATIVE-GRAPH-EDITING. Giving two sources the same outcome changes the original pin's display name.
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

	void PrepareEntryExport(UEdGraph& Level)
	{
		for (UEdGraphNode* Node : Level.Nodes)
		{
			auto* QuestNode = Cast<UQuestlineNodeBase>(Node);
			if (QuestNode && !QuestNode->QuestGuid.IsValid()) QuestNode->QuestGuid = FGuid::NewGuid();
			if (auto* Content = Cast<UQuestlineNode_ContentBase>(Node))
			{
				Content->DisplayData = nullptr;
				Content->NodeLabel = FText::ChangeKey(TEXT("SimpleQuestTests"), Content->QuestGuid.ToString(), Content->NodeLabel);
			}
			if (auto* Container = Cast<UQuestlineNode_Quest>(Node)) PrepareEntryExport(*Container->GetInnerGraph());
		}
	}

	using QuestTestFixtures::CompleteInstance;

	bool WithEntryTestWorld(FAutomationTestBase& Test, TFunctionRef<bool(UGameInstance&, UWorld&)> Run)
	{
		const QuestTestFixtures::FQuestWorld Game;
		UWorld* World = Game.World;
		if (!Test.TestNotNull(TEXT("A fresh standalone world"), World)) return false;
		return Run(*Game.Instance, *World);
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

// REQ-NARRATIVE-GRAPH-EDITING. Visibility changes must preserve ownership and gameplay routing of Entry wires.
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

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestEntryEditorContract, "SimpleQuest.GraphEditor.EntryKeepsSourceWire", QuestGraphEditingTests::Flags)
void FQuestEntryEditorContract::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	QuestEntryTests::Register(QuestEntryTests::EditorCases, Names, Commands);
}
bool FQuestEntryEditorContract::RunTest(const FString& Label)
{
	return QuestEntryTests::Run<QuestEntryTests::FEditorScenario>(*this, QuestEntryTests::EditorCases, Label);
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestEntryActivationContract, "SimpleQuest.Runtime.Entry.Activation", QuestGraphEditingTests::Flags)
void FQuestEntryActivationContract::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	QuestEntryTests::Register(QuestEntryTests::ActivationCases, Names, Commands);
}
bool FQuestEntryActivationContract::RunTest(const FString& Label)
{
	return QuestEntryTests::Run<QuestEntryTests::FActivationScenario>(*this, QuestEntryTests::ActivationCases, Label);
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestEntryDeliveryContract, "SimpleQuest.Runtime.Entry.Delivery", QuestGraphEditingTests::Flags)
void FQuestEntryDeliveryContract::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	QuestEntryTests::Register(QuestEntryTests::DeliveryCases, Names, Commands);
}
bool FQuestEntryDeliveryContract::RunTest(const FString& Label)
{
	return QuestEntryTests::Run<QuestEntryTests::FDeliveryScenario>(*this, QuestEntryTests::DeliveryCases, Label);
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestEntryCheckpointContract, "SimpleQuest.Save.Entry.Checkpoint", QuestGraphEditingTests::Flags)
void FQuestEntryCheckpointContract::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	QuestEntryTests::Register(QuestEntryTests::CheckpointCases, Names, Commands);
}
bool FQuestEntryCheckpointContract::RunTest(const FString& Label)
{
	return QuestEntryTests::Run<QuestEntryTests::FCheckpointScenario>(*this, QuestEntryTests::CheckpointCases, Label);
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestEntryImportedRootsContract, "SimpleQuest.Save.Entry.ImportedRoots", QuestGraphEditingTests::Flags)
void FQuestEntryImportedRootsContract::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	QuestEntryTests::Register(QuestEntryTests::ImportedRootsCases, Names, Commands);
}
bool FQuestEntryImportedRootsContract::RunTest(const FString& Label)
{
	return QuestEntryTests::Run<QuestEntryTests::FImportedRootsScenario>(*this, QuestEntryTests::ImportedRootsCases, Label);
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestRunStopsDuringFanOut, "SimpleQuest.GraphEditor.EndRunStopsFanOut", QuestGraphEditingTests::Flags)
void FQuestRunStopsDuringFanOut::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("Completion"), TEXT("Forward"), TEXT("DuringObjectiveDeactivation"),
		TEXT("ResetDuringObjectiveDeactivation"), TEXT("RestartDuringObjectiveDeactivation"), TEXT("EndedEvent"), TEXT("ResetFromEndedEvent"),
		TEXT("InterruptWithEnd"), TEXT("EndWithEnd"), TEXT("InterruptWithRestart"), TEXT("EndWithRestart"),
		TEXT("DeactivatedFanOut"), TEXT("DeactivatedFanOutControl"), TEXT("DeactivatedFanOutFromRoot")};
}

bool FQuestRunStopsDuringFanOut::RunTest(const FString& Scenario)
{
	using namespace QuestGraphEditingTests;
	FCompileFixture Fixture(*NewPackageName());
	Fixture.Graph->SetQuestlineID(TEXT("StopFanOut_") + FGuid::NewGuid().ToString(EGuidFormats::Digits));
	auto* Root = Fixture.Graph->QuestlineEdGraph.Get();
	TArray<UQuestlineNode_Entry*> Entries;
	Root->GetNodesOfClass(Entries);
	if (Entries.Num() != 1) return false;
	const auto AddStep = [&](const TCHAR* Label)
	{
		auto* Step = AddNode<UQuestlineNode_Step>(*Root);
		Step->NodeLabel = FText::FromString(Label);
		Step->ObjectiveClass = UCountingQuestObjective::StaticClass();
		return Step;
	};
	const auto Wire = [&](UEdGraphNode* From, FName Output, UEdGraphNode* To, FName Input)
	{
		return Root->GetSchema()->TryCreateConnection(From->FindPin(Output, EGPD_Output), To->FindPin(Input, EGPD_Input));
	};
	const bool bInterrupt = Scenario == TEXT("InterruptWithEnd") || Scenario == TEXT("EndWithEnd")
		|| Scenario == TEXT("InterruptWithRestart") || Scenario == TEXT("EndWithRestart");
	const bool bDeactivateFanOut = Scenario.StartsWith(TEXT("DeactivatedFanOut"));
	const bool bRootDeactivation = Scenario == TEXT("DeactivatedFanOutFromRoot");
	const bool bControl = Scenario == TEXT("DeactivatedFanOutControl");
	const bool bRestart = Scenario == TEXT("RestartDuringObjectiveDeactivation") || Scenario.EndsWith(TEXT("WithRestart"));
	const bool bReset = bRestart || Scenario == TEXT("ResetDuringObjectiveDeactivation") || Scenario == TEXT("ResetFromEndedEvent");
	const bool bFromEndedEvent = Scenario == TEXT("EndedEvent") || Scenario == TEXT("ResetFromEndedEvent");
	const bool bEndDuringObjectiveDeactivation = bRestart || Scenario == TEXT("ResetDuringObjectiveDeactivation")
		|| Scenario == TEXT("DuringObjectiveDeactivation");
	auto* Source = AddStep(TEXT("FanSource"));
	if (bEndDuringObjectiveDeactivation || bInterrupt) Source->ObjectiveClass = UQuestEditingObjectiveProbe::StaticClass();
	auto* First = AddStep(TEXT("FanA"));
	auto* Second = AddStep(TEXT("FanB"));
	if (!Wire(Entries[0], TEXT("Entered"), Source, TEXT("Activate"))) return false;
	UEdGraphNode* Emitter = Source;
	FName ExitPin = TEXT("Any Outcome");
	if (bDeactivateFanOut)
	{
		if (bRootDeactivation)
		{
			Entries[0]->bShowDeactivationPins = true;
			Entries[0]->CreatePin(EGPD_Output, TEXT("QuestDeactivated"), TEXT("Deactivated"));
			Emitter = Entries[0];
		}
		else Source->EnsureDeactivationPinsForAutowire();
		ExitPin = TEXT("Deactivated");
	}
	if (Scenario == TEXT("Forward"))
	{
		auto* Relay = AddNode<UQuestlineNode_AddFact>(*Root);
		if (!Wire(Source, ExitPin, Relay, TEXT("Enter"))) return false;
		Emitter = Relay;
		ExitPin = TEXT("Forward");
	}
	if (!Wire(Emitter, ExitPin, First, TEXT("Activate")) || !Wire(Emitter, ExitPin, Second, TEXT("Activate"))) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;
	return WithEntryTestWorld(*this, [&](UGameInstance& Instance, UWorld& World)
	{
		TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
		// This request belongs to the game, never to the interrupted objective.
		auto* Manager = Instance.GetSubsystem<UQuestManagerSubsystem>();
		if (!Manager) return false;
		const auto Restart = bRestart ? Manager->PrepareRestart(Fixture.Graph) : FQuestCommandTicket{};
		if (bRestart && !TestTrue(TEXT("Game accepted the restart request"), Restart.IsValid())) return false;
		bool bEnded = false;
		const auto EndRun = [&]
		{
			bEnded = true;
			if (bReset)
			{
				if (bRestart) TestTrue(TEXT("The game restart was applied"), Manager->SubmitReply(Restart));
				else USimpleQuestBlueprintLibrary::ResetQuestState(&World);
			}
			else USimpleQuestBlueprintLibrary::EndQuestlineRun(&World, Fixture.Graph);
		};
		const auto Tag = [&](const TCHAR* Name)
		{
			return FGameplayTag::RequestGameplayTag(FName(Fixture.Graph->GetCompiledIdentityTag().ToString() + TEXT(".") + Name));
		};
		const auto A = Tag(TEXT("FanA"));
		const auto B = Tag(TEXT("FanB"));
		const auto SourceTag = Tag(TEXT("FanSource"));
		auto* Signals = Instance.GetSubsystem<USignalSubsystem>();
		if (bFromEndedEvent)
		{
			Observer->FirstStart = EndRun;
			Signals->SubscribeMessage(SourceTag, Observer.Get(), &UQuestEditingStartObserver::ObserveEnded, FSignalRoutingDefaults::ExactOnly);
		}
		else if (!bEndDuringObjectiveDeactivation && !bInterrupt)
		{
			if (!bControl) Observer->FirstStart = EndRun;
			for (const auto& Channel : {A, B})
				Signals->SubscribeMessage(Channel, Observer.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
		}
		USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
		auto* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, SourceTag);
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Probe(Cast<UQuestEditingObjectiveProbe>(Objective));
		if (bEndDuringObjectiveDeactivation || bInterrupt)
		{
			if (!TestNotNull(TEXT("An active objective with a deactivation hook"), Probe.Get())) return false;
			if (bInterrupt) Probe->OnInterruptedDeactivation = EndRun;
			else Probe->OnCompletedDeactivation = EndRun;
		}
		const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
		if (Scenario.StartsWith(TEXT("EndWith"))) USimpleQuestBlueprintLibrary::EndQuestlineRun(&World, Fixture.Graph);
		else if (bInterrupt || bDeactivateFanOut)
			USimpleQuestBlueprintLibrary::DeactivateQuest(&World, bRootDeactivation ? Fixture.Graph->GetIdentityTag() : SourceTag);
		else if (!CompleteInstance(Objective, Solved)) return false;
		const auto* State = Instance.GetSubsystem<UQuestStateSubsystem>();
		const auto& Recorded = State->GetAllEntries();
		if (bControl) return TestTrue(TEXT("Both deactivation routes start without cancellation"),
			Observer->Starts == 2 && Recorded.Contains(A) && Recorded.Contains(B));
		bool bValid = TestTrue(TEXT("The external callback ends the root"), bEnded);
		auto* ActiveSource = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, SourceTag);
		if (bRestart)
		{
			bValid &= TestTrue(TEXT("A replacement run retains its own active objective"),
				ActiveSource && ActiveSource != Objective && !ActiveSource->HasCompleted());
		}
		else bValid &= TestNull(TEXT("The ended run has no active source objective"), ActiveSource);
		if (bDeactivateFanOut)
		{
			bValid &= TestTrue(TEXT("Exactly the first successor left a Started event and at most its own Entry"),
				Observer->Starts == 1 && !(Recorded.Contains(A) && Recorded.Contains(B)));
			bValid &= TestTrue(TEXT("Both target objectives are absent after End"),
				!USimpleQuestBlueprintLibrary::IsQuestLive(&World, A) && !USimpleQuestBlueprintLibrary::IsQuestLive(&World, B));
		}
		else bValid &= TestTrue(TEXT("No later successor restarts the ended run"), !Recorded.Contains(A) && !Recorded.Contains(B));
		if (bInterrupt) bValid &= TestEqual(TEXT("The old objective is interrupted only once"), Probe->Interruptions, 1);
		if (bFromEndedEvent)
			bValid &= TestEqual(TEXT("End keeps a prior resolution and Reset clears it"), State->GetResolutionCount(SourceTag), bReset ? 0 : 1);
		return bValid;
	});
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestCancelledAtRegistration, "SimpleQuest.GraphEditor.CancelDuringRegistration",
	QuestGraphEditingTests::Flags)

void FQuestCancelledAtRegistration::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("End"), TEXT("Reset")};
}

bool FQuestCancelledAtRegistration::RunTest(const FString& Scenario)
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

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestApplyChecksReconstructedEdges, "SimpleQuest.GraphEditor.ApplyChecksReconstructedEdges",
	QuestGraphEditingTests::Flags)
void FQuestApplyChecksReconstructedEdges::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("LinkedJson"), TEXT("LinkedTsv"), TEXT("HiddenJson"), TEXT("HiddenTsv")};
}

bool FQuestApplyChecksReconstructedEdges::RunTest(const FString& Scenario)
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRefreshLinkedPins, "SimpleQuest.GraphEditor.RefreshLinkedOutcomes", QuestGraphEditingTests::Flags)
bool FQuestRefreshLinkedPins::RunTest(const FString& Parameters)
{
	using namespace QuestGraphEditingTests;
	FGraphFixture Caller(*NewPackageName()), Library(*NewPackageName());
	auto* Graph = Caller.Graph->QuestlineEdGraph.Get();
	auto* Linked = AddNode<UQuestlineNode_LinkedQuestline>(*Graph);
	Linked->LinkedGraph = Library.Graph;
	FGameplayTag Outcome, OtherOutcome;
	const FScopedFixtureGameplayTags Outcomes(TEXT("SimpleQuest"), TEXT("SimpleQuest"),
		{{Outcome, TEXT("SimpleQuest.Outcome.RefreshConnected")}, {OtherOutcome, TEXT("SimpleQuest.Outcome.RefreshFree")}});
	if (!TestTrue(TEXT("Fixture outcomes available"), Outcome.IsValid() && OtherOutcome.IsValid())) return false;
	auto* FirstExit = AddNode<UQuestlineNode_Exit>(*Library.Graph->QuestlineEdGraph);
	auto* SecondExit = AddNode<UQuestlineNode_Exit>(*Library.Graph->QuestlineEdGraph);
	FirstExit->OutcomeTag = Outcome;
	SecondExit->OutcomeTag = OtherOutcome;
	Linked->RebuildOutcomePinsFromLinkedGraph();
	auto* Connected = Linked->FindPin(Outcome.GetTagName());
	auto* Free = Linked->FindPin(OtherOutcome.GetTagName());
	if (!TestTrue(TEXT("Both linked outcomes are exposed"), Connected && Free)) return false;
	const FGuid ConnectedId = Connected->PinId;
	const FGuid FreeId = Free->PinId;
	auto* Destination = AddNode<UQuestlineNode_Step>(*Graph)->FindPinChecked(TEXT("Activate"));
	if (!TestTrue(TEXT("Linked exit is wired"), Graph->GetSchema()->TryCreateConnection(Connected, Destination))) return false;
	for (int32 Refresh = 0; Refresh < 2; ++Refresh)
	{
		Graph->GetSchema()->ReconstructNode(*Linked);
		Connected = Linked->FindPin(Outcome.GetTagName());
		Free = Linked->FindPin(OtherOutcome.GetTagName());
		TestTrue(TEXT("Connected exit keeps identity and edge before compile"),
			Connected && Connected->PinId == ConnectedId && !Connected->bOrphanedPin && Connected->LinkedTo.Contains(Destination));
		TestTrue(TEXT("Unconnected exit stays active before compile"), Free && Free->PinId == FreeId && !Free->bOrphanedPin);
	}
	Library.Graph->QuestlineEdGraph->RemoveNode(FirstExit);
	Graph->GetSchema()->ReconstructNode(*Linked);
	Connected = Linked->FindPin(Outcome.GetTagName());
	TestTrue(TEXT("A genuinely removed linked exit becomes stale"), Connected && Connected->bOrphanedPin);
	return true;
}

// REQ-NARRATIVE-GRAPH-EDITING. Explicit external Entry signals use the parent asset's compiled context.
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestConditionUndo, "SimpleQuest.GraphEditor.ConditionPinUndo", QuestGraphEditingTests::Flags)
bool FQuestConditionUndo::RunTest(const FString& Parameters)
{
	using namespace QuestGraphEditingTests;
	FGraphFixture Fixture(*NewPackageName());
	auto* Graph = Fixture.Graph->QuestlineEdGraph.Get();
	auto* Marker = Graph->Nodes.Last().Get();
	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	Editors->OpenEditorForAsset(Fixture.Graph);
	ON_SCOPE_EXIT { Editors->CloseAllEditorsForAsset(Fixture.Graph); };
	auto View = SGraphEditor::FindGraphEditorForGraph(Graph);
	if (!TestTrue(TEXT("Quest graph view exists"), View.IsValid())) return false;
	auto Check = [this, Graph, Marker, &View](auto* Gate)
	{
		const int32 X = Marker->NodePosX;
		{
			const FScopedTransaction Move(INVTEXT("Move test marker"));
			Marker->Modify();
			Marker->NodePosX += 160;
		}
		Gate->AddConditionPin();
		TestNotNull(TEXT("Third condition added"), Gate->FindPin(TEXT("Condition_2")));
		TestTrue(TEXT("Undo add condition"), GEditor->UndoTransaction());
		TestNull(TEXT("Undo removes third condition"), Gate->FindPin(TEXT("Condition_2")));
		TestEqual(TEXT("Undo leaves preceding user action in place"), Marker->NodePosX, X + 160);
		if (!TestTrue(TEXT("Redo add condition"), GEditor->RedoTransaction())) return;
		if (!TestNotNull(TEXT("Redo restores the third condition"), Gate->FindPin(TEXT("Condition_2")))) return;
		const auto* Schema = Graph->GetSchema();
		TArray<UEdGraphNode*> Sources;
		for (int32 Index = 0; Index < 3; ++Index)
		{
			auto* Source = AddNode<UQuestlineNode_PrerequisiteAnd>(*Graph);
			Sources.Add(Source);
			if (!TestTrue(TEXT("Each condition accepts a separate source"), Schema->TryCreateConnection(Source->FindPinChecked(TEXT("PrereqOut")),
				Gate->FindPinChecked(*FString::Printf(TEXT("Condition_%d"), Index))))) return;
		}
		FocusView(*View);
		View->GetGraphPanel()->Update();
		if (!TestTrue(TEXT("Remove the middle condition from the real pin menu"),
			VisitMenu(*View, Gate, Gate->FindPin(TEXT("Condition_1")), [](const FMultiBox& Menu)
			{
				for (const auto& Block : Menu.GetBlocks())
					if (Block->GetExtensionHook() == TEXT("RemoveConditionPin")) return Block->GetDirectActions().Execute();
				return false;
			}))) return;
		TestNull(TEXT("Only two conditions remain after removal"), Gate->FindPin(TEXT("Condition_2")));
		auto CheckSource = [this, Gate](const TCHAR* PinName, const UEdGraphNode* Source)
		{
			const auto* Pin = Gate->FindPin(PinName);
			TestTrue(PinName, Pin && Pin->LinkedTo.Num() == 1 && Pin->LinkedTo[0]->GetOwningNode() == Source);
		};
		CheckSource(TEXT("Condition_1"), Sources[2]);
		TestTrue(TEXT("Undo remove condition"), GEditor->UndoTransaction());
		TestNotNull(TEXT("Undo restores three conditions"), Gate->FindPin(TEXT("Condition_2")));
		CheckSource(TEXT("Condition_0"), Sources[0]);
		CheckSource(TEXT("Condition_1"), Sources[1]);
		CheckSource(TEXT("Condition_2"), Sources[2]);
		TestTrue(TEXT("Redo remove condition"), GEditor->RedoTransaction());
		TestNull(TEXT("Redo removes third pin"), Gate->FindPin(TEXT("Condition_2")));
		CheckSource(TEXT("Condition_1"), Sources[2]);
	};
	Check(AddNode<UQuestlineNode_PrerequisiteAnd>(*Graph));
	Check(AddNode<UQuestlineNode_PrerequisiteOr>(*Graph));
	return true;
}

#endif
