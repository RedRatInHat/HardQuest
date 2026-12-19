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

namespace QuestCompilePublicationTests
{
	bool IsStepActive(UQuestlineGraph& Graph, const TCHAR* Expected, const TCHAR* Other)
	{
		const FQuestWorld Game;
		if (!Game.World) return false;
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, &Graph);
		return Game.IsActive(Graph, Expected) && !Game.IsActive(Graph, Other);
	}

	bool CheckReplay(FAutomationTestBase& Test, UQuestlineGraph& Graph, const TCHAR* Label, bool bCanReplay)
	{
		const FQuestWorld Game;
		if (!Test.TestNotNull(TEXT("Start a game world"), Game.World)) return false;
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, &Graph);
		const bool bStarted = Test.TestTrue(TEXT("The published step starts in a new world"), Game.IsActive(Graph, Label));
		USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, &Graph);
		const bool bEnded = Test.TestFalse(TEXT("End Questline releases the active Objective"), Game.IsActive(Graph, Label));
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, &Graph);
		return Test.TestEqual(TEXT("Restart follows the last successful compile"), Game.IsActive(Graph, Label), bCanReplay)
			&& bStarted && bEnded;
	}

	bool SaveThroughEditor(UAssetEditorSubsystem& Editors, UQuestlineGraph& Graph)
	{
		IAssetEditorInstance* Instance = Editors.FindEditorForAsset(&Graph, false);
		const auto Save = FInputBindingManager::Get().FindCommandInContext(TEXT("AssetEditor"), TEXT("SaveAsset"));
		TGuardValue<bool> ScriptSave(GIsRunningUnattendedScript, true);
		return Instance && Save && static_cast<FQuestlineGraphEditor*>(Instance)->GetToolkitCommands()->TryExecuteAction(Save.ToSharedRef());
	}
}


namespace QuestCompilePublicationTests
{
	FGuid AddXP(UQuestlineGraph& Graph, FGameplayTag Outcome, int32 Amount)
	{
		auto* Reward = NewObject<UXPReward>(&Graph);
		Reward->RewardGuid = FGuid::NewGuid();
		FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(Reward, Amount);
		Graph.QuestlineRewards.FindOrAdd(Outcome).Rewards.Add(Reward);
		return Reward->RewardGuid;
	}

	bool Complete(const FQuestWorld& Game, const UQuestlineGraph& Graph, const TCHAR* Label, FGameplayTag Solved, AActor* Instigator = nullptr)
	{
		auto* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, StepTag(Graph, Label));
		return CompleteInstance(Objective, Solved, Instigator);
	}

	void ObserveXP(const FQuestWorld& Game, UQuestCompileRewardObserver& Observer, FGuid Reward)
	{
		Observer.ExpectedReward = Reward;
		Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(
			FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Reward.Experience")),
			&Observer, &UQuestCompileRewardObserver::OnReward);
	}

	void AppendModifier(UQuestRewardBase& Reward, UQuestRewardModifier& Modifier)
	{
		const auto* Property = FindFProperty<FArrayProperty>(Reward.GetClass(), TEXT("Modifiers"));
		FScriptArrayHelper Array(Property, Property->ContainerPtrToValuePtr<void>(&Reward));
		CastFieldChecked<FObjectProperty>(Property->Inner)->SetObjectPropertyValue(Array.GetRawPtr(Array.AddValue()), &Modifier);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompileKeepsCanonicalOwner, "SimpleQuest.Compile.KeepsCanonicalTagOwner",
	QuestCompilePublicationTests::Flags)
bool FQuestCompileKeepsCanonicalOwner::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FString ID = UniqueName();
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Game/SimpleQuestAutomation/") + ID + TEXT("/QL_TagOwner")));
	Fixture.Graph->SetQuestlineID(ID);
	TArray<UQuestlineNode_Step*> Steps;
	Fixture.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	auto* Owner = Steps[0];
	auto* Other = Steps[1];
	Owner->QuestGuid = FGuid::NewGuid();
	Other->QuestGuid = FGuid::NewGuid();
	Owner->NodeLabel = FText::FromString(TEXT("Find Cat"));
	const FText OtherName = Other->NodeLabel;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;
	const FGameplayTag Original = StepTag(*Fixture.Graph, TEXT("Find_Cat"));
	const FName OldName = Original.GetTagName();
	const UQuestNodeBase* Published = Fixture.Graph->GetCompiledNodes().FindRef(OldName);
	if (!TestNotNull(TEXT("The exported tag belongs to the first Step"), Published)) return false;
	ON_SCOPE_EXIT { FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects({OldName}); };

	TArray<uint8> UnloadedReference;
	{
		FMemoryWriter Writer(UnloadedReference, true);
		FObjectAndNameAsStringProxyArchive Archive(Writer, false);
		FGameplayTag Copy = Original;
		FGameplayTag::StaticStruct()->SerializeItem(Archive, &Copy, nullptr);
	}
	Owner->NodeLabel = FText::FromString(TEXT("Search"));
	FText Reason;
	TestFalse(TEXT("A canonicalised label cannot take the other Step's last compiled name"),
		Other->IsLabelAvailable(TEXT("find cat"), Reason));
	Other->NodeLabel = FText::FromString(TEXT("Find Cat"));
	AddExpectedMessagePlain(FString::Printf(TEXT("Cannot publish '%s': its canonical tag"), *OldName.ToString()),
		EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("Compiler independently refuses a batch with the old tag assigned to the wrong node"), Compiler.Compile(Fixture.Graph));
	TestTrue(TEXT("A rejected compile preserves the published owner"), Fixture.Graph->GetCompiledNodes().FindRef(OldName).Get() == Published);
	TestTrue(TEXT("The rejected compile reports no renames"), Compiler.GetDetectedRenames().IsEmpty());

	Other->NodeLabel = OtherName;
	if (!TestTrue(TEXT("The legitimate rename can still be compiled"), Compiler.Compile(Fixture.Graph))) return false;
	const FGameplayTag Renamed = StepTag(*Fixture.Graph, TEXT("Search"));
	const auto* NewOwner = Fixture.Graph->GetCompiledNodes().FindRef(Renamed.GetTagName()).Get();
	TestTrue(TEXT("The new canonical tag belongs to the same authored Step"), NewOwner && NewOwner->GetAuthoredNodeGuid() == Owner->QuestGuid);
	TestFalse(TEXT("The historical name stays reserved after publishing the rename"), Other->IsLabelAvailable(TEXT("Find Cat"), Reason));
	FGameplayTag Reloaded;
	FMemoryReader Reader(UnloadedReference, true);
	FObjectAndNameAsStringProxyArchive Archive(Reader, false);
	FGameplayTag::StaticStruct()->SerializeItem(Archive, &Reloaded, nullptr);
	return TestEqual(TEXT("A persisted reference resolves to the original owner's new tag"), Reloaded, Renamed);
}

// REQ-NARRATIVE-AUTHORING. The saved draft and the last runnable version must survive an invalid Objective.
IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestCompilePreservesPublication, "SimpleQuest.Compile.FailedSavePreservesPublication",
	QuestCompilePublicationTests::Flags)
void FQuestCompilePreservesPublication::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = { TEXT("ReplayEnabledDraftDisabled"), TEXT("ReplayDisabledDraftEnabled") };
	Commands = { TEXT("InitiallyEnabled"), TEXT("InitiallyDisabled") };
}

bool FQuestCompilePreservesPublication::RunTest(const FString& Parameters)
{
	using namespace QuestCompilePublicationTests;
	const FString PackageName = TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/QL_CompileFixture");
	QuestTestFixtures::FCompileFixture Fixture(*PackageName);
	Fixture.Graph->SetQuestlineID(UniqueName());
	const bool bInitiallyEnabled = Parameters == TEXT("InitiallyEnabled");
	SetReplay(*Fixture.Graph, bInitiallyEnabled);

	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	UPackage* ReadPackage = CreatePackage(*(TEXT("/Temp/") + UniqueName()));
	ON_SCOPE_EXIT
	{
		Editors->CloseAllEditorsForAsset(Fixture.Graph);
		ResetLoaders(ReadPackage);
		ResetLoaders(Fixture.Package);
		FAssetRegistryModule::PackageDeleted(Fixture.Package);
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};

	TArray<UQuestlineNode_Entry*> Entries;
	TArray<UQuestlineNode_Step*> Steps;
	auto* EdGraph = Fixture.Graph->QuestlineEdGraph.Get();
	EdGraph->GetNodesOfClass(Entries);
	EdGraph->GetNodesOfClass(Steps);
	if (!TestTrue(TEXT("Fixture has one Entry and two steps"), Entries.Num() == 1 && Steps.Num() == 2)) return false;
	UEdGraphPin* Entered = Entries[0]->FindPinChecked(TEXT("Entered"));
	UEdGraphPin* FirstIn = Steps[0]->FindPinChecked(TEXT("Activate"));
	UEdGraphPin* SecondIn = Steps[1]->FindPinChecked(TEXT("Activate"));
	if (!TestTrue(TEXT("Wire Entry to First"), EdGraph->GetSchema()->TryCreateConnection(Entered, FirstIn))) return false;
	FAssetRegistryModule::AssetCreated(Fixture.Graph);
	if (!TestTrue(TEXT("Open the actual quest editor"), Editors->OpenEditorForAsset(Fixture.Graph))) return false;
	if (!TestTrue(TEXT("Save the working graph"), SaveThroughEditor(*Editors, *Fixture.Graph)
		&& IFileManager::Get().FileExists(*Filename))) return false;

	const FName First = StepTag(*Fixture.Graph, TEXT("First")).GetTagName();
	const uint32 SuccessfulHash = Fixture.Graph->GetCompiledSourceHash();
	const UQuestNodeBase* PublishedFirst = Fixture.Graph->GetCompiledNodes().FindRef(First).Get();
	if (!TestTrue(TEXT("Initial save publishes the First route"), PublishedFirst && SuccessfulHash
		&& Fixture.Graph->GetEntryNodeTags() == TArray<FName>{ First })) return false;

	const TCHAR* Missing = TEXT("/Game/SimpleQuestAutomation/MissingObjective.MissingObjective_C");
	SetReplay(*Fixture.Graph, !bInitiallyEnabled);
	Steps[1]->Modify();
	Steps[1]->ObjectiveClass = TSoftClassPtr<UQuestObjective>(FSoftObjectPath(Missing));
	AddExpectedError(TEXT("cannot use Objective Class"), EAutomationExpectedErrorFlags::Contains, 0);
	TestTrue(TEXT("Save preserves the broken draft"), SaveThroughEditor(*Editors, *Fixture.Graph));
	TestEqual(TEXT("Save retains the compiled entry route"), Fixture.Graph->GetEntryNodeTags(), TArray<FName>{ First });
	TestTrue(TEXT("The previous compiled First still belongs to the asset"),
		Fixture.Graph->GetCompiledNodes().FindRef(First).Get() == PublishedFirst && PublishedFirst->GetOuter() == Fixture.Graph);
	TestEqual(TEXT("Only a successful compile changes the published hash"), Fixture.Graph->GetCompiledSourceHash(), SuccessfulHash);

	Editors->CloseAllEditorsForAsset(Fixture.Graph);
	{
		FLinkerInstancingContext Instancing;
		Instancing.AddPackageMapping(Fixture.Package->GetFName(), ReadPackage->GetFName());
		UPackage* Loaded = LoadPackage(ReadPackage, *PackageName, LOAD_None, nullptr, &Instancing);
		auto* Reopened = Loaded ? FindObjectFast<UQuestlineGraph>(Loaded, Fixture.Graph->GetFName()) : nullptr;
		if (!TestTrue(TEXT("Load an independent asset from disk"), Reopened && Reopened != Fixture.Graph)) return false;
		ON_SCOPE_EXIT
		{
			Editors->CloseAllEditorsForAsset(Reopened);
			FAssetRegistryModule::PackageDeleted(ReadPackage);
			Reopened->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_DoNotDirty | REN_NonTransactional);
		};

		TArray<UQuestlineNode_Step*> ReopenedSteps;
		Reopened->QuestlineEdGraph->GetNodesOfClass(ReopenedSteps);
		TestTrue(TEXT("The unresolved Objective was saved with the draft"), ReopenedSteps.Num() == 2
			&& ReopenedSteps[1]->ObjectiveClass.ToSoftObjectPath().ToString() == Missing);
		TestEqual(TEXT("The saved asset keeps the successful compile hash"), Reopened->GetCompiledSourceHash(), SuccessfulHash);
		TestTrue(TEXT("The saved diagnostic names the step and the missing Objective"), Reopened->LastCompileErrors.ContainsByPredicate(
			[Missing](const FString& Error) { return Error.Contains(TEXT("Second")) && Error.Contains(Missing); }));
		CheckReplay(*this, *Reopened, TEXT("First"), bInitiallyEnabled);
	}

	Steps[1]->ObjectiveClass = UCountingQuestObjective::StaticClass();
	Entered->BreakLinkTo(FirstIn);
	if (!TestTrue(TEXT("Change the entry route to Second"), EdGraph->GetSchema()->TryCreateConnection(Entered, SecondIn))) return false;
	FQuestlineGraphCompiler Compiler;
	TestTrue(TEXT("Repair publishes the new route"), Compiler.Compile(Fixture.Graph)
		&& IsStepActive(*Fixture.Graph, TEXT("Second"), TEXT("First")));
	TestTrue(TEXT("Successful compile clears the last error"), Fixture.Graph->LastCompileErrors.IsEmpty());
	CheckReplay(*this, *Fixture.Graph, TEXT("Second"), !bInitiallyEnabled);
	return true;
}

#if PLATFORM_WINDOWS
IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestPublishRetriesDiskFailures, "SimpleQuest.Compile.PublicationRetriesDiskFailures",
	QuestCompilePublicationTests::Flags)

void FQuestPublishRetriesDiskFailures::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("Package"), TEXT("RedirectIni"), TEXT("RedirectIniThenApply")};
}

bool FQuestPublishRetriesDiskFailures::RunTest(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	const FString PackageName = TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/QL_SaveProbe");
	auto Fixture = MakeShared<QuestTestFixtures::FCompileFixture>(*PackageName);
	auto* Graph = Fixture->Graph;
	Graph->SetQuestlineID(UniqueName());
	auto* Step = StartFirst(*Graph);
	if (!Step) return false;
	Step->QuestGuid = FGuid::NewGuid();

	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	FAssetRegistryModule::AssetCreated(Graph);
	if (!TestTrue(TEXT("Save the working package"), Editors->OpenEditorForAsset(Graph)
		&& SaveThroughEditor(*Editors, *Graph) && FPaths::FileExists(Filename))) return false;

	const FName Old = StepTag(*Graph, TEXT("First")).GetTagName();
	const FName New(*(Graph->GetCompiledIdentityTag().ToString() + TEXT(".AfterRetry")));
	const auto HasRedirect = [Old, New]
	{
		return GetDefault<UGameplayTagsSettings>()->GameplayTagRedirects.ContainsByPredicate([Old, New](const FGameplayTagRedirect& Redirect)
		{
			return Redirect.OldTagName == Old && Redirect.NewTagName == New;
		});
	};
	const FString Generated = QuestPublication::ConfigDir() / TEXT("SimpleQuest/SimpleQuestCompiledTags.ini");
	const FString RedirectIni = QuestPublication::ConfigDir() / TEXT("DefaultGameplayTags.ini");
	const bool bPackage = Scenario == TEXT("Package");
	TUniquePtr<IFileHandle> Lock(FPlatformFileManager::Get().GetPlatformFile().OpenRead(*(bPackage ? Filename : RedirectIni), false));
	if (!TestTrue(TEXT("Hold the target file without write sharing"), Lock.IsValid())) return false;

	if (bPackage)
	{
		AddExpectedError(TEXT("Error moving file"), EAutomationExpectedErrorFlags::Contains, 0);
		AddExpectedError(TEXT("Failed to move"), EAutomationExpectedErrorFlags::Contains, 0);
		AddExpectedError(TEXT("Error saving"), EAutomationExpectedErrorFlags::Contains, 0);
	}
	else
	{
		AddExpectedMessagePlain(TEXT("failed to write"), EAutomationExpectedMessageFlags::Contains, 0);
	}
	TArray<uint8> Before, DuringLock;
	if (!FFileHelper::LoadFileToArray(Before, *Filename)) return false;
	Step->NodeLabel = FText::FromString(TEXT("AfterRetry"));
	Graph->MarkPackageDirty();
	SaveThroughEditor(*Editors, *Graph);
	FFileHelper::LoadFileToArray(DuringLock, *Filename);
	TestEqual(TEXT("Only a successful package write changes disk bytes"), Before == DuringLock, bPackage);
	if (bPackage)
	{
		FString Tags;
		TestTrue(TEXT("The old package still owns the persisted tags"),
			FFileHelper::LoadFileToString(Tags, *Generated) && Tags.Contains(Old.ToString()) && !Tags.Contains(New.ToString()));
		TestTrue(TEXT("The old tag still resolves for the published package"), FGameplayTag::RequestGameplayTag(Old, false).IsValid());
	}

	ADD_LATENT_AUTOMATION_COMMAND(FDelayedFunctionLatentCommand(
		[this, HasRedirect, Guard = MakeShared<TUniquePtr<IFileHandle>>(MoveTemp(Lock))]
		{
			TestFalse(TEXT("A failed write does not publish a redirect"), HasRedirect());
			Guard->Reset();
		}, 0.2f));
	ADD_LATENT_AUTOMATION_COMMAND(FDelayedFunctionLatentCommand([this, Fixture, Editors, Filename, Scenario, bPackage]
	{
		if (bPackage)
		{
			TestTrue(TEXT("Retry the ordinary editor Save command"), SaveThroughEditor(*Editors, *Fixture->Graph));
		}
		else if (Scenario == TEXT("RedirectIniThenApply"))
		{
			int32 Compiled = 0;
			TestTrue(TEXT("Retry through the normal Apply compile batch"),
				ISimpleQuestEditorModule::Get().CompileQuestlineAndNeighborhood(Fixture->Graph, Compiled) && Compiled > 0);
		}
		else
		{
			FSavePackageArgs Args;
			Args.SaveFlags = SAVE_NoError;
			TestTrue(TEXT("Retry through the normal package writer"), UPackage::SavePackage(Fixture->Package, Fixture->Graph, *Filename, Args));
		}
	}, 0.2f));
	ADD_LATENT_AUTOMATION_COMMAND(FDelayedFunctionLatentCommand([this, Fixture, Editors, Filename, HasRedirect, Old]
	{
		TestTrue(TEXT("The successful retry publishes the original redirect"), HasRedirect());
		FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects({Old});
		Editors->CloseAllEditorsForAsset(Fixture->Graph);
		ResetLoaders(Fixture->Package);
		FAssetRegistryModule::PackageDeleted(Fixture->Package);
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	}, 0.2f));
	return true;
}
#endif

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestLinkedNeighborSave, "SimpleQuest.Compile.SaveDoesNotPublishUnsavedNeighbor",
	QuestCompilePublicationTests::Flags)
void FQuestLinkedNeighborSave::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("ThenSaveChild"), TEXT("ThenCompileChild")};
}

bool FQuestLinkedNeighborSave::RunTest(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	const bool bCompileChild = Scenario == TEXT("ThenCompileChild");
	const FString Folder = TEXT("/Game/SimpleQuestAutomation/") + UniqueName();
	auto Child = MakeShared<QuestTestFixtures::FCompileFixture>(*(Folder / TEXT("Child")));
	auto Parent = MakeShared<QuestTestFixtures::FCompileFixture>(*(Folder / TEXT("Parent")));
	Child->Graph->SetQuestlineID(UniqueName());
	Parent->Graph->SetQuestlineID(UniqueName());
	TArray<UQuestlineNode_Step*> ChildSteps;
	Child->Graph->QuestlineEdGraph->GetNodesOfClass(ChildSteps);
	for (auto* ChildStep : ChildSteps) ChildStep->DisplayData = nullptr;
	auto* Step = StartFirst(*Child->Graph);
	if (!TestNotNull(TEXT("The linked child has a playable entry"), Step)) return false;
	Step->QuestGuid = FGuid::NewGuid();
	auto& ParentRoot = *Parent->Graph->QuestlineEdGraph;
	auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(ParentRoot);
	Placement->LinkedGraph = Child->Graph;
	Placement->RebuildOutcomePinsFromLinkedGraph();
	if (!TestTrue(TEXT("Link the parent to the child"), Wire(EntryOf(ParentRoot), TEXT("Entered"), Placement, TEXT("Activate")))) return false;

	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	TArray<FString> Filenames;
	for (const auto& Fixture : {Child, Parent})
	{
		const FString Filename = FPackageName::LongPackageNameToFilename(Fixture->Package->GetName(), FPackageName::GetAssetPackageExtension());
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
		FAssetRegistryModule::AssetCreated(Fixture->Graph);
		if (!TestTrue(TEXT("Save each asset through its editor"), Editors->OpenEditorForAsset(Fixture->Graph)
			&& SaveThroughEditor(*Editors, *Fixture->Graph) && FPaths::FileExists(Filename))) return false;
		Filenames.Add(Filename);
	}
	FAssetRegistryModule::GetRegistry().ScanFilesSynchronous(Filenames, true);
	const FName Old = StepTag(*Child->Graph, TEXT("First")).GetTagName();
	const FName New(*(Child->Graph->GetCompiledIdentityTag().ToString() + TEXT(".UnsavedChild")));
	TArray<uint8> Previous;
	if (!FFileHelper::LoadFileToArray(Previous, *Filenames[0])) return false;
	if (!bCompileChild)
	{
		Step->NodeLabel = FText::FromString(TEXT("UnsavedChild"));
		Child->Graph->MarkPackageDirty();
	}
	TestTrue(TEXT("Save only the parent"), SaveThroughEditor(*Editors, *Parent->Graph));
	if (!bCompileChild)
		TestTrue(TEXT("The linked neighbor was recompiled in memory"), Child->Graph->GetCompiledQuestTags().Contains(New));

	ADD_LATENT_AUTOMATION_COMMAND(FDelayedFunctionLatentCommand([this, Child, Previous, Filenames, Old, New, Editors, Step, bCompileChild]
	{
		TArray<uint8> OnDisk;
		TestTrue(TEXT("Saving the parent did not write the child's package"), FFileHelper::LoadFileToArray(OnDisk, *Filenames[0]) && OnDisk == Previous);
		FString Tags;
		const FString TagsPath = QuestPublication::ConfigDir() / TEXT("SimpleQuest/SimpleQuestCompiledTags.ini");
		const auto& Module = static_cast<FSimpleQuestEditor&>(ISimpleQuestEditorModule::Get());
		const auto* Published = Module.CompiledTagRegistry.Find(Child->Package->GetName());
		TestTrue(TEXT("The published child keeps its old tags while its new model is still a draft"),
			Published && Published->Contains(Old) && !Published->Contains(New));
		// The saved parent can legitimately register the new alias for its embedded copy in the same INI.
		TestTrue(TEXT("The old standalone tag is still on disk"),
			FFileHelper::LoadFileToString(Tags, *TagsPath) && Tags.Contains(TEXT("\"") + Old.ToString() + TEXT("\"")));
		if (bCompileChild)
		{
			Step->NodeLabel = FText::FromString(TEXT("UnsavedChild"));
			Child->Graph->MarkPackageDirty();
			int32 NumCompiled = 0;
			TestTrue(TEXT("Now compile the child explicitly"), ISimpleQuestEditorModule::Get()
				.CompileQuestlineAndNeighborhood(Child->Graph, NumCompiled));
		}
		else TestTrue(TEXT("Now save the child"), SaveThroughEditor(*Editors, *Child->Graph));
	}, 0.2f));
	ADD_LATENT_AUTOMATION_COMMAND(FDelayedFunctionLatentCommand([this, Child, Parent, Filenames, Old, New, Editors, Previous, bCompileChild]
	{
		FString Tags;
		const FString TagsPath = QuestPublication::ConfigDir() / TEXT("SimpleQuest/SimpleQuestCompiledTags.ini");
		const auto& Module = static_cast<FSimpleQuestEditor&>(ISimpleQuestEditorModule::Get());
		const auto* Published = Module.CompiledTagRegistry.Find(Child->Package->GetName());
		TestTrue(TEXT("The child's own operation publishes the new tags"),
			Published && Published->Contains(New) && !Published->Contains(Old)
			&& FFileHelper::LoadFileToString(Tags, *TagsPath) && Tags.Contains(TEXT("\"") + New.ToString() + TEXT("\"")));
		TestTrue(TEXT("The published tag and redirect advance together"),
			GetDefault<UGameplayTagsSettings>()->GameplayTagRedirects.ContainsByPredicate([Old, New](const FGameplayTagRedirect& Redirect)
			{
				return Redirect.OldTagName == Old && Redirect.NewTagName == New;
			}));
		if (bCompileChild)
		{
			TArray<uint8> OnDisk;
			TestTrue(TEXT("Explicit Compile leaves the child's saved bytes intact"),
				FFileHelper::LoadFileToArray(OnDisk, *Filenames[0]) && OnDisk == Previous);
		}
		FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects({Old});
		for (const auto& Fixture : {Child, Parent})
		{
			Editors->CloseAllEditorsForAsset(Fixture->Graph);
			ResetLoaders(Fixture->Package);
			FAssetRegistryModule::PackageDeleted(Fixture->Package);
		}
		for (const FString& Filename : Filenames) IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filenames[0]));
	}, 0.2f));
	return true;
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestSaveThenCompile, "SimpleQuest.Compile.ExplicitCompileSupersedesQueuedSave",
	QuestCompilePublicationTests::Flags)
void FQuestSaveThenCompile::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("Neighborhood"), TEXT("Direct")};
}

bool FQuestSaveThenCompile::RunTest(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	const FString PackageName = TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/QL_SaveCompile");
	QuestTestFixtures::FCompileFixture Fixture(*PackageName);
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto* Step = StartFirst(*Fixture.Graph);
	if (!Step) return false;
	Step->QuestGuid = FGuid::NewGuid();
	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	FAssetRegistryModule::AssetCreated(Fixture.Graph);
	FName Original, Saved;
	ON_SCOPE_EXIT
	{
		FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects({Original, Saved});
		Editors->CloseAllEditorsForAsset(Fixture.Graph);
		ResetLoaders(Fixture.Package);
		FAssetRegistryModule::PackageDeleted(Fixture.Package);
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};
	if (!Editors->OpenEditorForAsset(Fixture.Graph) || !SaveThroughEditor(*Editors, *Fixture.Graph)) return false;
	const FString Prefix = Fixture.Graph->GetCompiledIdentityTag().ToString();
	Original = FName(Prefix + TEXT(".First"));
	Saved = FName(Prefix + TEXT(".Saved"));
	const FName Latest(Prefix + TEXT(".Latest"));
	Step->NodeLabel = FText::FromString(TEXT("Saved"));
	Fixture.Graph->MarkPackageDirty();
	if (!TestTrue(TEXT("Save B and keep its publication queued"), SaveThroughEditor(*Editors, *Fixture.Graph))) return false;
	TArray<uint8> SavedBytes;
	if (!FFileHelper::LoadFileToArray(SavedBytes, *Filename)) return false;
	Step->NodeLabel = FText::FromString(TEXT("Latest"));
	Fixture.Graph->MarkPackageDirty();
	int32 Compiled = 0;
	auto& EditorModule = ISimpleQuestEditorModule::Get();
	const bool bCompiled = Scenario == TEXT("Direct") ? EditorModule.CreateCompiler()->Compile(Fixture.Graph)
		: EditorModule.CompileQuestlineAndNeighborhood(Fixture.Graph, Compiled) && Compiled == 1;
	if (!TestTrue(TEXT("Compile C in the same call stack as Save B"), bCompiled)) return false;

	TArray<uint8> DiskAfterCompile;
	TestTrue(TEXT("B is still the version saved to disk"), FFileHelper::LoadFileToArray(DiskAfterCompile, *Filename) && DiskAfterCompile == SavedBytes);
	const auto& Module = static_cast<FSimpleQuestEditor&>(ISimpleQuestEditorModule::Get());
	const auto* Published = Module.CompiledTagRegistry.Find(PackageName);
	TestTrue(TEXT("C owns the current registration"), Published && Published->Contains(Latest) && !Published->Contains(Saved));
	FString Tags, Display;
	const FString Config = QuestPublication::ConfigDir() / TEXT("SimpleQuest");
	TestTrue(TEXT("The generated tag and display data are both for C"),
		FFileHelper::LoadFileToString(Tags, *(Config / TEXT("SimpleQuestCompiledTags.ini"))) && Tags.Contains(Latest.ToString())
		&& FFileHelper::LoadFileToString(Display, *(Config / TEXT("SimpleQuestCompiledDisplay.ini"))) && Display.Contains(Latest.ToString()));
	for (FName Old : {Original, Saved})
	{
		TestTrue(TEXT("Old references reach C after the queued save and explicit compile"),
			GetDefault<UGameplayTagsSettings>()->GameplayTagRedirects.ContainsByPredicate([Old, Latest](const FGameplayTagRedirect& Redirect)
			{
				return Redirect.OldTagName == Old && Redirect.NewTagName == Latest;
			}));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestOrphanedWildcardPrereq, "SimpleQuest.Compile.WildcardPrerequisiteIgnoresOrphan",
	QuestCompilePublicationTests::Flags)
bool FQuestOrphanedWildcardPrereq::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	SetReplay(*Fixture.Graph, true);
	auto* Step = StartFirst(*Fixture.Graph);
	TArray<UQuestlineNode_Step*> Steps;
	Fixture.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	if (!Step || Steps.Num() != 2) return false;
	const FGameplayTag Victory = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Victory"));
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	Step->ObjectiveClass = UQuestCompileVictoryObjective::StaticClass();
	Step->RefreshOutcomePins();
	if (!Wire(Step, Victory.GetTagName(), Steps[1], TEXT("Activate"))) return false;
	auto* ObjectiveClass = FindFProperty<FProperty>(Step->GetClass(), GET_MEMBER_NAME_CHECKED(UQuestlineNode_Step, ObjectiveClass));
	Step->PreEditChange(ObjectiveClass);
	Step->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	FPropertyChangedEvent Change(ObjectiveClass, EPropertyChangeType::ValueSet);
	Step->PostEditChangeProperty(Change);
	auto* Stale = Step->FindPin(Victory.GetTagName(), EGPD_Output);
	if (!TestTrue(TEXT("Changing Objective Class keeps the old linked pin as an orphan"), Stale && Stale->bOrphanedPin)) return false;
	if (!Wire(Step, TEXT("Any Outcome"), Steps[1], TEXT("Prerequisites"))) return false;
	AddExpectedMessagePlain(TEXT("stale pin"), EAutomationExpectedMessageFlags::Contains, 0);
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("The first compile binds only real outcomes"), Compiler.Compile(Fixture.Graph))) return false;
	const FName Recipient = StepTag(*Fixture.Graph, TEXT("Second")).GetTagName();
	const auto* CompiledSecond = Fixture.Graph->GetCompiledNodes().FindRef(Recipient).Get();
	if (!CompiledSecond) return false;
	const FPrerequisiteExpression Before = CompiledSecond->GetPrerequisiteExpression();
	const auto CheckPlay = [&](const FPrerequisiteExpression& Expression)
	{
		const FQuestWorld Game;
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		const auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		return TestFalse(TEXT("The wildcard waits for an active outcome"), Expression.Evaluate(Facts, State))
			&& Complete(Game, *Fixture.Graph, TEXT("First"), Solved)
			&& TestTrue(TEXT("The current outcome satisfies the wildcard"), Expression.Evaluate(Facts, State));
	};
	if (!CheckPlay(Before)) return false;
	Stale->BreakAllPinLinks();
	Step->RemovePin(Stale);
	if (!Compiler.Compile(Fixture.Graph)) return false;
	const auto* Recompiled = Fixture.Graph->GetCompiledNodes().FindRef(Recipient).Get();
	if (!Recompiled) return false;
	TArray<FPrereqLeafDescriptor> BeforeLeaves, AfterLeaves;
	Before.CollectLeaves(BeforeLeaves);
	const auto& After = Recompiled->GetPrerequisiteExpression();
	After.CollectLeaves(AfterLeaves);
	const auto IsSolved = [Solved](const TArray<FPrereqLeafDescriptor>& Leaves)
	{
		return Leaves.Num() == 1 && Leaves[0].bResettableRead && Leaves[0].LeafPathIdentity == Solved.GetTagName();
	};
	return TestTrue(TEXT("Both prerequisites contain precisely the live Solved path"),
		IsSolved(BeforeLeaves) && IsSolved(AfterLeaves)
		&& BeforeLeaves[0].LeafQuestTag == AfterLeaves[0].LeafQuestTag && BeforeLeaves[0].Type == AfterLeaves[0].Type)
		&& CheckPlay(After);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestHeldFacts, "SimpleQuest.Hold.FactsForPlacedAndAliasTags",
	QuestCompilePublicationTests::Flags)
bool FQuestHeldFacts::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Child(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Parent(*(TEXT("/Temp/") + UniqueName()));
	Child.Graph->SetQuestlineID(UniqueName());
	Parent.Graph->SetQuestlineID(UniqueName());
	if (!StartFirst(*Child.Graph)) return false;
	auto& Root = *Parent.Graph->QuestlineEdGraph;
	auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(Root);
	Placement->NodeLabel = FText::FromString(TEXT("Placement"));
	Placement->LinkedGraph = Child.Graph;
	FQuestlineGraphCompiler Compiler;
	if (!Wire(EntryOf(Root), TEXT("Entered"), Placement, TEXT("Activate")) || !Compiler.Compile(Parent.Graph)) return false;
	const FGameplayTag Step = StepTag(*Parent.Graph, TEXT("Placement.First"));
	const FGameplayTag Alias = FGameplayTag::RequestGameplayTag(FName(FString::Printf(TEXT("SimpleQuest.Questline.%s.First"),
		*Child.Graph->GetEffectiveID())), false);
	const auto Held = FQuestTagComposer::ResolveStateFactTag(Step, EQuestStateLeaf::Held);
	const auto HeldAlias = FQuestTagComposer::ResolveStateFactTag(Alias, EQuestStateLeaf::Held);
	if (!TestTrue(TEXT("Compile registers the Held facts for a fresh placement and alias"),
		Held.IsValid() && HeldAlias.IsValid() && Held != HeldAlias)) return false;
	const FQuestWorld Game;
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Parent.Graph);
	const auto A = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(Game.World, Step, TEXT("A"));
	const auto B = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(Game.World, Step, TEXT("B"));
	TestTrue(TEXT("An active hold publishes both facts"), Facts->HasFact(Held) && Facts->HasFact(HeldAlias));
	USimpleQuestBlueprintLibrary::ReleaseQuestAdvancement(Game.World, A);
	TestTrue(TEXT("The second hold retains both facts"), Facts->HasFact(Held) && Facts->HasFact(HeldAlias));
	USimpleQuestBlueprintLibrary::ReleaseQuestAdvancement(Game.World, B);
	return TestFalse(TEXT("Releasing the last hold clears both facts"), Facts->HasFact(Held) || Facts->HasFact(HeldAlias));
}

// REQ-NARRATIVE-AUTHORING. An invalid first compile under a fresh ID keeps the previous runnable model.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompileLateErrorPreservesPublication, "SimpleQuest.Compile.LateErrorPreservesPublication",
	QuestCompilePublicationTests::Flags)
bool FQuestCompileLateErrorPreservesPublication::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto* Root = Fixture.Graph->QuestlineEdGraph.Get();
	auto* Quest = AddNode<UQuestlineNode_Quest>(*Root);
	auto* InnerExit = AddNode<UQuestlineNode_Exit>(*Quest->GetInnerGraph());
	auto* OuterExit = AddNode<UQuestlineNode_Exit>(*Root);
	InnerExit->OutcomeTag = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"), false);
	OuterExit->OutcomeTag = InnerExit->OutcomeTag;
	Quest->RebuildOutcomePinsFromInnerGraph();

	UEdGraphPin* Any = Quest->FindPin(TEXT("Any Outcome"), EGPD_Output);
	UEdGraphPin* Solved = Quest->FindPin(InnerExit->OutcomeTag.GetTagName(), EGPD_Output);
	UEdGraphPin* Exit = OuterExit->FindPinChecked(TEXT("Outcome"), EGPD_Input);
	if (!TestTrue(TEXT("Fixture has a named and an any-outcome path"), Any && Solved && InnerExit->OutcomeTag.IsValid())) return false;
	Any->MakeLinkTo(Exit);
	TArray<UQuestlineNode_Entry*> Entries;
	TArray<UQuestlineNode_Step*> Steps;
	Root->GetNodesOfClass(Entries);
	Root->GetNodesOfClass(Steps);
	if (!TestTrue(TEXT("The original graph has an entry route"), Entries.Num() == 1 && Steps.Num() == 2
		&& Root->GetSchema()->TryCreateConnection(Entries[0]->FindPinChecked(TEXT("Entered")), Steps[0]->FindPinChecked(TEXT("Activate")))))
	{
		return false;
	}

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile the original quest"), Compiler.Compile(Fixture.Graph))) return false;
	const uint32 SuccessfulHash = Fixture.Graph->GetCompiledSourceHash();
	const auto OldNodes = Fixture.Graph->GetCompiledNodes();
	const auto OldTags = Fixture.Graph->GetCompiledQuestTags();
	const FName OldIdentity = Fixture.Graph->GetCompiledIdentityTag();
	const FString NewID = UniqueName();
	Fixture.Graph->SetQuestlineID(NewID);
	const FName FreshIdentity(TEXT("SimpleQuest.Questline.") + NewID);
	TestFalse(TEXT("The new ID has never been registered"), FGameplayTag::RequestGameplayTag(FreshIdentity, false).IsValid());

	// Like the source importer, add the second wire directly so the late compiler check sees both paths.
	Solved->MakeLinkTo(Exit);
	Quest->NodeLabel = FText::FromString(TEXT("RenamedQuest"));
	AddExpectedError(TEXT("reaches a questline end node"), EAutomationExpectedErrorFlags::Contains, 2);
	TestFalse(TEXT("The first compile rejects overlapping exits"), Compiler.Compile(Fixture.Graph));
	TestFalse(TEXT("Compiling the same candidate again also rejects overlapping exits"), Compiler.Compile(Fixture.Graph));
	TestFalse(TEXT("The rejected ID was never registered"), FGameplayTag::RequestGameplayTag(FreshIdentity, false).IsValid());
	TestEqual(TEXT("The previous identity is retained"), Fixture.Graph->GetCompiledIdentityTag(), OldIdentity);
	TestTrue(TEXT("The previous route still starts in a new game"), IsStepActive(*Fixture.Graph, TEXT("First"), TEXT("Second")));
	TestEqual(TEXT("The successful compile hash is retained"), Fixture.Graph->GetCompiledSourceHash(), SuccessfulHash);
	TestEqual(TEXT("The previous compiled node count is retained"), Fixture.Graph->GetCompiledNodes().Num(), OldNodes.Num());
	for (const auto& [Tag, PublishedNode] : OldNodes)
	{
		TestTrue(TEXT("The previous compiled node object is retained"), Fixture.Graph->GetCompiledNodes().FindRef(Tag) == PublishedNode);
	}
	TestEqual(TEXT("Only successful compile tags are exposed"), Fixture.Graph->GetCompiledQuestTags(), OldTags);
	TestTrue(TEXT("A failed compile reports no published renames"), Compiler.GetDetectedRenames().IsEmpty());

	return true;
}

// REQ-NARRATIVE-AUTHORING. A first successful compile publishes a real questline completion and reward.
IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestFreshExitPublication, "SimpleQuest.Compile.FreshExitPublishesReward",
	QuestCompilePublicationTests::Flags)
void FQuestFreshExitPublication::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = { TEXT("Standalone"), TEXT("Linked") };
}

bool FQuestFreshExitPublication::RunTest(const FString& Parameters)
{
	using namespace QuestCompilePublicationTests;
	const bool bLinked = Parameters == TEXT("Linked");
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Parent(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	Parent.Graph->SetQuestlineID(UniqueName());

	auto* Root = Source.Graph->QuestlineEdGraph.Get();
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Root);
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	Exit->OutcomeTag = Solved;
	TArray<UQuestlineNode_Entry*> Entries;
	TArray<UQuestlineNode_Step*> Steps;
	Root->GetNodesOfClass(Entries);
	Root->GetNodesOfClass(Steps);
	if (!TestTrue(TEXT("The quest first activates a step and then reaches its exit"), Entries.Num() == 1 && Steps.Num() == 2
		&& Root->GetSchema()->TryCreateConnection(Entries[0]->FindPinChecked(TEXT("Entered")), Steps[0]->FindPinChecked(TEXT("Activate")))
		&& Root->GetSchema()->TryCreateConnection(Steps[0]->FindPinChecked(TEXT("Any Outcome")), Exit->FindPinChecked(TEXT("Outcome")))))
	{
		return false;
	}

	Steps[0]->QuestGuid = FGuid::NewGuid();
	Steps[1]->QuestGuid = FGuid::NewGuid();
	auto* Reward = NewObject<UXPReward>(Source.Graph);
	Reward->RewardGuid = FGuid::NewGuid();
	auto* Amount = FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"));
	if (!TestNotNull(TEXT("The test reward has an amount"), Amount)) return false;
	Amount->SetPropertyValue_InContainer(Reward, 5);
	Source.Graph->QuestlineRewards.FindOrAdd(Solved).Rewards.Add(Reward);

	UQuestlineGraph* Running = Source.Graph;
	const FName SourceIdentity(TEXT("SimpleQuest.Questline.") + Source.Graph->GetQuestlineID());
	FString StepSuffix = TEXT(".First");
	if (bLinked)
	{
		Running = Parent.Graph;
		auto* ParentRoot = Running->QuestlineEdGraph.Get();
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(*ParentRoot);
		Placement->NodeLabel = FText::FromString(TEXT("Placement"));
		Placement->LinkedGraph = Source.Graph;
		Placement->RebuildOutcomePinsFromLinkedGraph();
		Entries.Reset();
		ParentRoot->GetNodesOfClass(Entries);
		if (!TestTrue(TEXT("The parent enters the linked quest"), Entries.Num() == 1
			&& ParentRoot->GetSchema()->TryCreateConnection(Entries[0]->FindPinChecked(TEXT("Entered")), Placement->FindPinChecked(TEXT("Activate")))))
		{
			return false;
		}
		StepSuffix = TEXT(".Placement.First");
	}

	TestFalse(TEXT("The source identity is absent before the first compile"), FGameplayTag::RequestGameplayTag(SourceIdentity, false).IsValid());
	FQuestlineGraphCompiler Compiler;
	for (int32 Attempt = 0; Attempt < 2; ++Attempt)
	{
		if (!TestTrue(TEXT("The candidate compiles"), Compiler.Compile(Running))) return false;
		const FQuestWorld Game;
		if (!TestNotNull(TEXT("Open a game world"), Game.World)) return false;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		const FGameplayTag PublishedSource = FGameplayTag::RequestGameplayTag(SourceIdentity, false);
		TestTrue(TEXT("The source identity is available after publication"), PublishedSource.IsValid());
		Observer->ExpectedReward = Reward->RewardGuid;
		USignalSubsystem* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
		if (!TestNotNull(TEXT("The reward bus is running"), Signals)) return false;
		Signals->SubscribeMessage(FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Reward.Experience")),
			Observer.Get(), &UQuestCompileRewardObserver::OnReward);

		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Running);
		const FName StepName(Running->GetCompiledIdentityTag().ToString() + StepSuffix);
		auto* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World,
			FGameplayTag::RequestGameplayTag(StepName));
		auto* Complete = Objective ? Objective->FindFunction(TEXT("CompleteObjectiveWithOutcome")) : nullptr;
		const auto* Outcome = Complete ? FindFProperty<FStructProperty>(Complete, TEXT("OutcomeTag")) : nullptr;
		if (!TestNotNull(TEXT("The active Objective can be completed through its Blueprint API"), Outcome)) return false;
		FStructOnScope Arguments(Complete);
		*Outcome->ContainerPtrToValuePtr<FGameplayTag>(Arguments.GetStructMemory()) = Solved;
		Objective->ProcessEvent(Complete, Arguments.GetStructMemory());
		const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		const auto* Record = State ? State->GetQuestResolution(PublishedSource) : nullptr;
		TestTrue(TEXT("One completion is recorded under the source identity with the authored outcome"),
			Record && Record->GetCount() == 1 && Record->GetLatest()->OutcomeTag == Solved);
		TestEqual(TEXT("One completion emits exactly one grant from the authored reward"), Observer->Grants, 1);
	}
	return true;
}

// REQ-NARRATIVE-AUTHORING. A draft cannot release the ID still held by its working version.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompileReservesPublishedID, "SimpleQuest.Compile.FailedSaveReservesPublishedID",
	QuestCompilePublicationTests::Flags)
bool FQuestCompileReservesPublishedID::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FString Directory = TEXT("/Game/SimpleQuestAutomation/") + UniqueName();
	const FString PackageA = Directory + TEXT("/QL_Owner");
	QuestTestFixtures::FCompileFixture A(*PackageA);
	QuestTestFixtures::FCompileFixture B(*(Directory + TEXT("/QL_Applicant")));
	const FString OldID = UniqueName();
	const FString NewID = UniqueName();
	A.Graph->SetQuestlineID(OldID);
	A.Graph->MarkPackageDirty();

	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	const FString Filename = FPackageName::LongPackageNameToFilename(PackageA, FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	ON_SCOPE_EXIT
	{
		Editors->CloseAllEditorsForAsset(A.Graph);
		ResetLoaders(A.Package);
		FAssetRegistryModule::PackageDeleted(A.Package);
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};

	auto PrepareRoute = [this](QuestTestFixtures::FCompileFixture& Fixture, int32 Index)
	{
		auto* Graph = Fixture.Graph->QuestlineEdGraph.Get();
		TArray<UQuestlineNode_Entry*> Entries;
		TArray<UQuestlineNode_Step*> Steps;
		Graph->GetNodesOfClass(Entries);
		Graph->GetNodesOfClass(Steps);
		if (!TestTrue(TEXT("The graph has an independent working route"), Entries.Num() == 1 && Steps.Num() == 2
			&& Graph->GetSchema()->TryCreateConnection(Entries[0]->FindPinChecked(TEXT("Entered")), Steps[Index]->FindPinChecked(TEXT("Activate")))))
		{
			return static_cast<UQuestlineNode_Step*>(nullptr);
		}
		return Steps[1];
	};
	auto* ObjectiveStep = PrepareRoute(A, 0);
	if (!ObjectiveStep || !PrepareRoute(B, 1)) return false;
	FAssetRegistryModule::AssetCreated(A.Graph);
	if (!TestTrue(TEXT("Save the original owner"), Editors->OpenEditorForAsset(A.Graph) && SaveThroughEditor(*Editors, *A.Graph)))
	{
		return false;
	}
	const FName PublishedID = A.Graph->GetCompiledIdentityTag();
	if (!TestEqual(TEXT("The owner published its original ID"), PublishedID, FName(TEXT("SimpleQuest.Questline.") + OldID))) return false;
	A.Graph->SetQuestlineID(NewID);
	ObjectiveStep->Modify();
	ObjectiveStep->ObjectiveClass = TSoftClassPtr<UQuestObjective>(FSoftObjectPath(TEXT("/Game/SimpleQuestAutomation/MissingObjective.MissingObjective_C")));
	AddExpectedError(TEXT("cannot use Objective Class"), EAutomationExpectedErrorFlags::Contains, 0);
	if (!TestTrue(TEXT("Save and close the renamed draft with a bad Objective"), SaveThroughEditor(*Editors, *A.Graph))) return false;
	Editors->CloseAllEditorsForAsset(A.Graph);

	IAssetRegistry& Registry = FAssetRegistryModule::GetRegistry();
	Registry.ScanFilesSynchronous({Filename}, true);
	const FAssetData SavedOwner = Registry.GetAssetByObjectPath(FSoftObjectPath(A.Graph), true);
	TestEqual(TEXT("The saved draft has the new ID"), SavedOwner.GetTagValueRef<FString>(TEXT("QuestlineEffectiveID")), NewID);
	TestEqual(TEXT("Its published model still owns the old ID"),
		SavedOwner.GetTagValueRef<FString>(TEXT("CompiledIdentityTag")), PublishedID.ToString());

	B.Graph->SetQuestlineID(OldID);
	FQuestlineGraphCompiler Compiler;
	AddExpectedError(TEXT("is already used"), EAutomationExpectedErrorFlags::Contains, 0);
	TestFalse(TEXT("A second asset cannot publish under the old ID"), Compiler.Compile(B.Graph));
	TestTrue(TEXT("The rejected applicant remains unpublished"), B.Graph->GetCompiledIdentityTag().IsNone());

	ObjectiveStep->ObjectiveClass = UCountingQuestObjective::StaticClass();
	if (!TestTrue(TEXT("Save the repaired owner under its new ID"),
		Editors->OpenEditorForAsset(A.Graph) && SaveThroughEditor(*Editors, *A.Graph))) return false;
	Editors->CloseAllEditorsForAsset(A.Graph);
	Registry.ScanFilesSynchronous({Filename}, true);
	if (!TestTrue(TEXT("The applicant can publish after the previous owner has moved"), Compiler.Compile(B.Graph))) return false;

	for (const bool bOwnerFirst : { true, false })
	{
		const FQuestWorld Game;
		if (!TestNotNull(TEXT("Open a game world"), Game.World)) return false;
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, bOwnerFirst ? A.Graph : B.Graph);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, bOwnerFirst ? B.Graph : A.Graph);
		TestTrue(TEXT("The original owner's step starts"), Game.IsActive(*A.Graph, TEXT("First")));
		TestTrue(TEXT("The new owner's step starts independently"), Game.IsActive(*B.Graph, TEXT("Second")));
	}
	return true;
}


// REQ-NARRATIVE-AUTHORING. A linked placement cannot publish another asset's identity or reward.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestLinkedIdentityOwnership, "SimpleQuest.Compile.LinkedIdentityOwnership",
	QuestCompilePublicationTests::Flags)
bool FQuestLinkedIdentityOwnership::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FString Dir = TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/");
	QuestTestFixtures::FCompileFixture Owner(*(Dir + TEXT("Owner")));
	QuestTestFixtures::FCompileFixture Child(*(Dir + TEXT("Child")));
	QuestTestFixtures::FCompileFixture Parent(*(Dir + TEXT("Parent")));
	const FString OwnerID = UniqueName();
	const FString OldID = UniqueName();
	Owner.Graph->SetQuestlineID(OwnerID);
	Child.Graph->SetQuestlineID(OldID);
	Parent.Graph->SetQuestlineID(UniqueName());
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto Build = [&](UQuestlineGraph& Graph)
	{
		auto* Step = StartFirst(Graph);
		auto* Exit = AddNode<UQuestlineNode_Exit>(*Graph.QuestlineEdGraph);
		Exit->OutcomeTag = Solved;
		return Wire(Step, TEXT("Any Outcome"), Exit, TEXT("Outcome"));
	};
	if (!TestTrue(TEXT("Independent reward routes"), Build(*Owner.Graph) && Build(*Child.Graph))) return false;
	const FGuid OwnerReward = AddXP(*Owner.Graph, Solved, 10);
	const FGuid ChildReward = AddXP(*Child.Graph, Solved, 50);
	auto* Set = NewObject<URewardSetDataAsset>(Child.Package, TEXT("SharedReward"));
	FQuestRewardSet& ChildRewards = Child.Graph->QuestlineRewards.FindChecked(Solved);
	Set->Rewards.Add(ChildRewards.Rewards[0]);
	ChildRewards.Rewards.Reset();
	ChildRewards.RewardSets.Add(Set);
	auto* ParentRoot = Parent.Graph->QuestlineEdGraph.Get();
	for (const TCHAR* Label : {TEXT("FirstPlacement"), TEXT("SecondPlacement")})
	{
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(*ParentRoot);
		Placement->NodeLabel = FText::FromString(Label);
		Placement->LinkedGraph = Child.Graph;
		Placement->RebuildOutcomePinsFromLinkedGraph();
		if (!TestTrue(TEXT("Enter each linked placement"), Wire(EntryOf(*ParentRoot), TEXT("Entered"), Placement, TEXT("Activate")))) return false;
	}
	FAssetRegistryModule::AssetCreated(Owner.Graph);
	FAssetRegistryModule::AssetCreated(Child.Graph);
	FAssetRegistryModule::AssetCreated(Parent.Graph);
	ON_SCOPE_EXIT
	{
		FAssetRegistryModule::AssetDeleted(Parent.Graph);
		FAssetRegistryModule::AssetDeleted(Child.Graph);
		FAssetRegistryModule::AssetDeleted(Owner.Graph);
	};

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Published owner and two placements of the same child"), Compiler.Compile(Owner.Graph)
		&& Compiler.Compile(Child.Graph) && Compiler.Compile(Parent.Graph))) return false;
	const auto OldNodes = Parent.Graph->GetCompiledNodes();
	Child.Graph->SetQuestlineID(OwnerID);
	AddExpectedError(TEXT("is already used"), EAutomationExpectedErrorFlags::Contains, 0);
	TestFalse(TEXT("The direct compile rejects the occupied identity"), Compiler.Compile(Child.Graph));
	TestFalse(TEXT("The parent also rejects the occupied identity"), Compiler.Compile(Parent.Graph));
	for (const auto& Pair : OldNodes)
		TestTrue(TEXT("The parent keeps its published nodes"), Parent.Graph->GetCompiledNodes().FindRef(Pair.Key) == Pair.Value);

	for (bool bOwnerFirst : {true, false})
	{
		const FQuestWorld Game;
		TStrongObjectPtr<UQuestCompileRewardObserver> OwnerXP(NewObject<UQuestCompileRewardObserver>());
		TStrongObjectPtr<UQuestCompileRewardObserver> ChildXP(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *OwnerXP, OwnerReward);
		ObserveXP(Game, *ChildXP, ChildReward);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, bOwnerFirst ? Owner.Graph : Parent.Graph);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, bOwnerFirst ? Parent.Graph : Owner.Graph);
		TestTrue(TEXT("The existing run completes"), Complete(Game, *Owner.Graph, TEXT("First"), Solved));
		TestEqual(TEXT("Only the owner's reward is granted for its completion"), OwnerXP->Grants, 1);
		TestEqual(TEXT("No reward from the linked graph yet"), ChildXP->Grants, 0);
		TestTrue(TEXT("The last working linked route completes"), Complete(Game, *Parent.Graph, TEXT("FirstPlacement.First"), Solved));
		TestEqual(TEXT("The first placement grants its own reward once"), ChildXP->Grants, 1);
		TestTrue(TEXT("The second placement completes independently"), Complete(Game, *Parent.Graph, TEXT("SecondPlacement.First"), Solved));
		TestEqual(TEXT("The second placement grants the shared set once for itself"), ChildXP->Grants, 2);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestDuplicatePublishedIdentity, "SimpleQuest.Compile.DuplicatePublishedIdentity",
	QuestCompilePublicationTests::Flags)
bool FQuestDuplicatePublishedIdentity::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FString Dir = TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/");
	QuestTestFixtures::FCompileFixture Original(*(Dir + TEXT("Original")));
	FAssetRegistryModule::AssetCreated(Original.Graph);
	ON_SCOPE_EXIT { FAssetRegistryModule::AssetDeleted(Original.Graph); };

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Publish the original"), StartFirst(*Original.Graph) && Compiler.Compile(Original.Graph))) return false;

	UPackage* Package = CreatePackage(*(Dir + TEXT("Copy")));
	auto* Copy = DuplicateObject<UQuestlineGraph>(Original.Graph, Package, TEXT("Copy"));
	Copy->SetQuestlineID(UniqueName());
	FAssetRegistryModule::AssetCreated(Copy);
	ON_SCOPE_EXIT { FAssetRegistryModule::AssetDeleted(Copy); };

	TestTrue(TEXT("An uncompiled copy has no published identity"), Copy->GetCompiledIdentityTag().IsNone());
	TestTrue(TEXT("The copy does not claim the original's identity"), Compiler.Compile(Original.Graph));

	const FQuestWorld Game;
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Copy);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Original.Graph);
	return TestTrue(TEXT("Starting the unpublished copy does not block the original"), Game.IsActive(*Original.Graph, TEXT("First")));
}

// REQ-NARRATIVE-AUTHORING. v0.9.2 persisted the original identity on an otherwise uncompiled copy.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestLegacyCopyIdentity, "SimpleQuest.Compile.LegacyCopyDoesNotClaimPublishedID",
	QuestCompilePublicationTests::Flags)
bool FQuestLegacyCopyIdentity::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FString Dir = TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/");
	const FString OwnerName = UniqueName();
	QuestTestFixtures::FCompileFixture Owner(*(Dir + OwnerName));
	Owner.Graph->Rename(*OwnerName, Owner.Package, REN_DontCreateRedirectors | REN_DoNotDirty);
	FAssetRegistryModule::AssetCreated(Owner.Graph);
	ON_SCOPE_EXIT { FAssetRegistryModule::AssetDeleted(Owner.Graph); };
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Publish the original under its asset name"), StartFirst(*Owner.Graph) && Compiler.Compile(Owner.Graph)))
		return false;

	auto* Package = CreatePackage(*(Dir + TEXT("Copy")));
	auto* Copy = DuplicateObject<UQuestlineGraph>(Owner.Graph, Package, TEXT("Copy"));
	const auto* Identity = FindFProperty<FNameProperty>(UQuestlineGraph::StaticClass(), TEXT("CompiledIdentityTag"));
	if (!TestTrue(TEXT("Set up the exact v0.9.2 copy shape"), Identity && Copy->GetCompiledQuestTags().IsEmpty()
		&& Copy->GetCompiledNodes().IsEmpty() && Copy->GetEffectiveID() != Owner.Graph->GetEffectiveID())) return false;
	const FName OwnerID = Owner.Graph->GetCompiledIdentityTag();
	Identity->SetPropertyValue_InContainer(Copy, OwnerID);

	const FString Filename = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	ON_SCOPE_EXIT
	{
		ResetLoaders(Package);
		FAssetRegistryModule::PackageDeleted(Package);
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};
	const FSoftObjectPath CopyPath(Copy);
	FAssetRegistryModule::AssetCreated(Copy);
	FSavePackageArgs Args;
	Args.SaveFlags = SAVE_NoError;
	if (!TestTrue(TEXT("Save the legacy copy without compiling it"), UPackage::SavePackage(Package, Copy, *Filename, Args))) return false;
	auto& Registry = FAssetRegistryModule::GetRegistry();
	Registry.ScanFilesSynchronous({ FPaths::ConvertRelativePathToFull(Filename) }, true);
	const auto DiskCopy = Registry.GetAssetByObjectPath(CopyPath, true);
	if (!TestTrue(TEXT("Saved metadata reproduces the original ID without a published tag list"),
		DiskCopy.IsValid() && DiskCopy.GetTagValueRef<FName>(TEXT("CompiledIdentityTag")) == OwnerID
		&& DiskCopy.GetTagValueRef<FString>(TEXT("CompiledQuestTags")).IsEmpty())) return false;

	TestTrue(TEXT("The loaded legacy copy cannot reserve the original's ID"), Compiler.Compile(Owner.Graph));
	{
		const FQuestWorld Game;
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Copy);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Owner.Graph);
		TestTrue(TEXT("Starting the legacy copy cannot take over the original run"), Game.IsActive(*Owner.Graph, TEXT("First")));
	}

	if (!TestTrue(TEXT("Leave only the saved registry record for the old copy"),
		Copy->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_DoNotDirty)
		&& CopyPath.ResolveObject() == nullptr && Registry.GetAssetByObjectPath(CopyPath, true).IsValid())) return false;
	TestTrue(TEXT("The original can publish with the old copy present only on disk"), Compiler.Compile(Owner.Graph));

	QuestTestFixtures::FCompileFixture Parent(*(Dir + TEXT("Parent")));
	Parent.Graph->SetQuestlineID(UniqueName());
	auto* Linked = AddNode<UQuestlineNode_LinkedQuestline>(*Parent.Graph->QuestlineEdGraph);
	Linked->NodeLabel = FText::FromString(TEXT("Placement"));
	Linked->LinkedGraph = Owner.Graph;
	Linked->RebuildOutcomePinsFromLinkedGraph();
	if (!TestTrue(TEXT("Connect the original through a linked placement"),
		Wire(EntryOf(*Parent.Graph->QuestlineEdGraph), TEXT("Entered"), Linked, TEXT("Activate")))) return false;
	return TestTrue(TEXT("The parent can also embed the actual owner"), Compiler.Compile(Parent.Graph));
}

// REQ-NARRATIVE-AUTHORING. The saved parent keeps its embedded identity until republished.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestSavedPlacementOwnsID, "SimpleQuest.Compile.SavedPlacementReservesIdentity",
	QuestCompilePublicationTests::Flags)
bool FQuestSavedPlacementOwnsID::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FString Dir = TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/");
	QuestTestFixtures::FCompileFixture Child(*(Dir + TEXT("Child")));
	QuestTestFixtures::FCompileFixture Parent(*(Dir + TEXT("Parent")));
	QuestTestFixtures::FCompileFixture Applicant(*(Dir + TEXT("Applicant")));
	const FString OldID = UniqueName();
	Child.Graph->SetQuestlineID(OldID);
	TArray<UQuestlineNode_Step*> ChildSteps;
	Child.Graph->QuestlineEdGraph->GetNodesOfClass(ChildSteps);
	for (auto* Step : ChildSteps) Step->DisplayData = nullptr;
	Parent.Graph->SetQuestlineID(UniqueName());
	Applicant.Graph->SetQuestlineID(UniqueName());
	auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(*Parent.Graph->QuestlineEdGraph);
	Placement->NodeLabel = FText::FromString(TEXT("Placement"));
	Placement->LinkedGraph = Child.Graph;
	Placement->RebuildOutcomePinsFromLinkedGraph();
	const FString Filename = FPackageName::LongPackageNameToFilename(Parent.Package->GetName(),
		FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	FAssetRegistryModule::AssetCreated(Parent.Graph);
	FAssetRegistryModule::AssetCreated(Child.Graph);
	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	ON_SCOPE_EXIT
	{
		Editors->CloseAllEditorsForAsset(Parent.Graph);
		FAssetRegistryModule::AssetDeleted(Child.Graph);
		ResetLoaders(Parent.Package);
		FAssetRegistryModule::PackageDeleted(Parent.Package);
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Save the old placement from the editor"), Editors->OpenEditorForAsset(Parent.Graph)
		&& SaveThroughEditor(*Editors, *Parent.Graph) && FPaths::FileExists(Filename))) return false;
	Child.Graph->SetQuestlineID(UniqueName());
	if (!TestTrue(TEXT("The child can publish under a new ID"), Compiler.Compile(Child.Graph))) return false;
	Applicant.Graph->SetQuestlineID(OldID);
	AddExpectedError(TEXT("is already used"), EAutomationExpectedErrorFlags::Contains, 0);
	TestFalse(TEXT("Another asset cannot steal the ID of the saved placement"), Compiler.Compile(Applicant.Graph));
	if (!TestTrue(TEXT("Republish and save the parent"), SaveThroughEditor(*Editors, *Parent.Graph))) return false;
	TestTrue(TEXT("The retired ID is usable after its last placement is saved"), Compiler.Compile(Applicant.Graph));
	return true;
}

// REQ-NARRATIVE-AUTHORING. A released parent could record a placement before its child ever compiled on its own.
IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestLegacyPlacementOwner, "SimpleQuest.Compile.LegacyPlacementOwner",
	QuestCompilePublicationTests::Flags)
void FQuestLegacyPlacementOwner::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("LoadedParent"), TEXT("ChildWithParentOnDisk"), TEXT("DirtyLegacyParent"),
		TEXT("DirtyIntermediateParent"), TEXT("SavedDraftRetargetsLegacyParent"), TEXT("CopiedApplicantWithDirtyOriginal")};
}

bool FQuestLegacyPlacementOwner::RunTest(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	const FString Dir = TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/");
	QuestTestFixtures::FCompileFixture Child(*(Dir + TEXT("Child")));
	QuestTestFixtures::FCompileFixture Parent(*(Dir + TEXT("Parent")));
	QuestTestFixtures::FCompileFixture Applicant(*(Dir + TEXT("Applicant")));
	const FString ChildID = UniqueName();
	Child.Graph->SetQuestlineID(ChildID);
	TArray<UQuestlineNode_Step*> ChildSteps;
	Child.Graph->QuestlineEdGraph->GetNodesOfClass(ChildSteps);
	for (auto* Step : ChildSteps)
	{
		Step->DisplayData = nullptr;
		Step->QuestGuid = FGuid::NewGuid();
	}
	Parent.Graph->SetQuestlineID(UniqueName());
	Applicant.Graph->SetQuestlineID(UniqueName());
	FSavePackageArgs Args;
	Args.SaveFlags = SAVE_NoError;
	TUniquePtr<QuestTestFixtures::FCompileFixture> Intermediate;
	FString IntermediateFilename;
	FString SavedChildFilename;
	ON_SCOPE_EXIT
	{
		if (!SavedChildFilename.IsEmpty())
		{
			ResetLoaders(Child.Package);
			FAssetRegistryModule::PackageDeleted(Child.Package);
			IFileManager::Get().Delete(*SavedChildFilename);
			IFileManager::Get().DeleteDirectory(*FPaths::GetPath(SavedChildFilename));
		}
		if (!Intermediate) return;
		ResetLoaders(Intermediate->Package);
		FAssetRegistryModule::PackageDeleted(Intermediate->Package);
		IFileManager::Get().Delete(*IntermediateFilename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(IntermediateFilename));
	};
	UQuestlineGraph* DirectChild = Child.Graph;
	if (Scenario == TEXT("DirtyIntermediateParent"))
	{
		Intermediate = MakeUnique<QuestTestFixtures::FCompileFixture>(*(Dir + TEXT("Intermediate")));
		DirectChild = Intermediate->Graph;
		IntermediateFilename = FPackageName::LongPackageNameToFilename(Intermediate->Package->GetName(), FPackageName::GetAssetPackageExtension());
		DirectChild->SetQuestlineID(UniqueName());
		TArray<UQuestlineNode_Step*> Steps;
		DirectChild->QuestlineEdGraph->GetNodesOfClass(Steps);
		for (auto* Step : Steps) Step->DisplayData = nullptr;
		auto* Nested = AddNode<UQuestlineNode_LinkedQuestline>(*DirectChild->QuestlineEdGraph);
		Nested->LinkedGraph = Child.Graph;
		Nested->RebuildOutcomePinsFromLinkedGraph();
		if (!TestTrue(TEXT("The intermediate asset links the child"),
			Wire(EntryOf(*DirectChild->QuestlineEdGraph), TEXT("Entered"), Nested, TEXT("Activate")))) return false;
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(IntermediateFilename), true);
		FAssetRegistryModule::AssetCreated(DirectChild);
		if (!TestTrue(TEXT("Save the authored intermediate graph before its own publication"),
			UPackage::SavePackage(Intermediate->Package, DirectChild, *IntermediateFilename, Args))) return false;
		Intermediate->Package->SetDirtyFlag(false);
		FAssetRegistryModule::GetRegistry().ScanFilesSynchronous({IntermediateFilename}, true);
	}
	auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(*Parent.Graph->QuestlineEdGraph);
	Placement->NodeLabel = FText::FromString(TEXT("Placement"));
	Placement->LinkedGraph = DirectChild;
	Placement->RebuildOutcomePinsFromLinkedGraph();
	if (!TestTrue(TEXT("The parent places the child and the child has a reachable objective"),
		StartFirst(*Child.Graph) && Wire(EntryOf(*Parent.Graph->QuestlineEdGraph), TEXT("Entered"), Placement, TEXT("Activate"))))
		return false;

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile only the parent"), Compiler.Compile(Parent.Graph) && !Child.Graph->HasPublishedIdentity())) return false;
	const auto* Owners = FindFProperty<FMapProperty>(UQuestlineGraph::StaticClass(), TEXT("CompiledPlacementOwners"));
	if (!TestNotNull(TEXT("The property that did not exist in the released parent"), Owners)) return false;
	FScriptMapHelper(Owners, Owners->ContainerPtrToValuePtr<void>(Parent.Graph)).EmptyValues();

	const FString Filename = FPackageName::LongPackageNameToFilename(Parent.Package->GetName(), FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	FAssetRegistryModule::AssetCreated(Child.Graph);
	FAssetRegistryModule::AssetCreated(Parent.Graph);
	const FString ParentPackageName = Parent.Package->GetName();
	ON_SCOPE_EXIT
	{
		FAssetRegistryModule::AssetDeleted(Child.Graph);
		if (UPackage* LoadedPackage = FindPackage(nullptr, *ParentPackageName))
		{
			ResetLoaders(LoadedPackage);
			FAssetRegistryModule::PackageDeleted(LoadedPackage);
		}
		ISimpleQuestEditorModule::Get().RegisterCompiledTags(ParentPackageName, {});
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};
	if (!TestTrue(TEXT("Save a parent with the released placement metadata"), UPackage::SavePackage(Parent.Package, Parent.Graph, *Filename, Args)))
		return false;
	Parent.Package->SetDirtyFlag(false);
	auto& Registry = FAssetRegistryModule::GetRegistry();
	const FSoftObjectPath ParentPath(Parent.Graph);
	Registry.ScanFilesSynchronous({FPaths::ConvertRelativePathToFull(Filename)}, true);
	const auto OnDisk = Registry.GetAssetByObjectPath(ParentPath, true);
	if (!TestTrue(TEXT("The on-disk record names the placement and ID without a recorded owner"),
		OnDisk.IsValid() && OnDisk.GetTagValueRef<FString>(TEXT("CompiledPlacementIdentities")).Contains(ChildID)
		&& OnDisk.GetTagValueRef<FString>(TEXT("CompiledPlacementOwners")).IsEmpty())) return false;

	AddExpectedError(TEXT("is already used"), EAutomationExpectedErrorFlags::Contains, 0);
	if (Scenario == TEXT("ChildWithParentOnDisk"))
	{
		const TStrongObjectPtr<UQuestlineGraph> LiveChild(Child.Graph);
		const TStrongObjectPtr<UQuestlineGraph> LiveApplicant(Applicant.Graph);
		const TArray<UPackage*> Packages{Parent.Package};
		UPackageTools::FUnloadPackageParams Unload(Packages);
		Unload.bResetTransBuffer = false;
		Parent.Graph = nullptr;
		Parent.Package = nullptr;
		if (!TestTrue(TEXT("The old parent now exists only on disk"),
			UPackageTools::UnloadPackages(Unload) && FindPackage(nullptr, *ParentPackageName) == nullptr)) return false;
		TestTrue(TEXT("The child can publish with the old parent unloaded"), Compiler.Compile(Child.Graph));
		Parent.Graph = Cast<UQuestlineGraph>(ParentPath.ResolveObject());
		Parent.Package = Parent.Graph ? Parent.Graph->GetOutermost() : nullptr;
	}
	else if (Scenario == TEXT("DirtyLegacyParent") || Intermediate)
	{
		UQuestlineGraph* Draft = Intermediate ? Intermediate->Graph : Parent.Graph;
		const FString& DraftFilename = Intermediate ? IntermediateFilename : Filename;
		auto* Comment = NewObject<UEdGraphNode_Comment>(Draft->QuestlineEdGraph);
		Draft->QuestlineEdGraph->AddNode(Comment);
		Draft->MarkPackageDirty();
		TestTrue(TEXT("The published placement still belongs to the Child while its ancestor has a comment draft"), Compiler.Compile(Child.Graph));
		TestTrue(TEXT("Reading the published placement leaves the ancestor's file available for its next save"),
			UPackage::SavePackage(Draft->GetOutermost(), Draft, *DraftFilename, Args));
	}
	else if (Scenario == TEXT("SavedDraftRetargetsLegacyParent") || Scenario == TEXT("CopiedApplicantWithDirtyOriginal"))
	{
		Child.Graph->SetQuestlineID(UniqueName());
		if (Scenario == TEXT("CopiedApplicantWithDirtyOriginal"))
		{
			TArray<UQuestlineNode_Step*> Copied;
			Applicant.Graph->QuestlineEdGraph->GetNodesOfClass(Copied);
			if (Copied.Num() != ChildSteps.Num() || Copied.IsEmpty()) return false;
			for (int32 Index = 0; Index < Copied.Num(); ++Index) Copied[Index]->QuestGuid = ChildSteps[Index]->QuestGuid;
			SavedChildFilename = FPackageName::LongPackageNameToFilename(Child.Package->GetName(), FPackageName::GetAssetPackageExtension());
			if (!TestTrue(TEXT("Save the original child with a new ID before editing its nodes"),
				UPackage::SavePackage(Child.Package, Child.Graph, *SavedChildFilename, Args))) return false;
			Registry.ScanFilesSynchronous({SavedChildFilename}, true);
			for (auto* Removed : ChildSteps)
			{
				Removed->BreakAllNodeLinks();
				Child.Graph->QuestlineEdGraph->RemoveNode(Removed);
			}
			Child.Graph->MarkPackageDirty();
		}
		Placement->LinkedGraph = Applicant.Graph;
		Parent.Package->SetDirtyFlag(true);
		if (!TestTrue(TEXT("Save an authored draft with a different link and the old compiled placement"),
			UPackage::SavePackage(Parent.Package, Parent.Graph, *Filename, Args))) return false;
		Parent.Package->SetDirtyFlag(false);
		Registry.ScanFilesSynchronous({FPaths::ConvertRelativePathToFull(Filename)}, true);
	}
	else
	{
		TestTrue(TEXT("The old parent can compile before the child has its own publication"), Compiler.Compile(Parent.Graph));
	}

	Applicant.Graph->SetQuestlineID(ChildID);
	return TestFalse(TEXT("A different asset cannot take the saved placement's ID"), Compiler.Compile(Applicant.Graph));
}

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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestLinkedEntryDeactivation, "SimpleQuest.Compile.LinkedEntryDeactivation",
	QuestCompilePublicationTests::Flags)
bool FQuestLinkedEntryDeactivation::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Child(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Parent(*(TEXT("/Temp/") + UniqueName()));
	Child.Graph->SetQuestlineID(UniqueName());
	Parent.Graph->SetQuestlineID(UniqueName());
	UEdGraph& ChildRoot = *Child.Graph->QuestlineEdGraph;
	auto* ChildEntry = CastChecked<UQuestlineNode_Entry>(EntryOf(ChildRoot));
	ChildEntry->bShowDeactivationPins = true;
	FPropertyChangedEvent Changed(FindFProperty<FBoolProperty>(UQuestlineNode_Entry::StaticClass(),
		GET_MEMBER_NAME_CHECKED(UQuestlineNode_Entry, bShowDeactivationPins)));
	ChildEntry->PostEditChangeProperty(Changed);
	auto* Forward = AddNode<UQuestlineNode_AddFact>(ChildRoot);
	TArray<UQuestlineNode_Step*> Steps;
	ChildRoot.GetNodesOfClass(Steps);
	if (!TestNotNull(TEXT("Entry exposes its Deactivated output"), ChildEntry->FindPin(TEXT("Deactivated"), EGPD_Output))
		|| !TestTrue(TEXT("The child runs one objective on entry and another on deactivation through a utility node"),
		Steps.Num() == 2 && Wire(ChildEntry, TEXT("Entered"), Steps[0], TEXT("Activate"))
		&& Wire(ChildEntry, TEXT("Deactivated"), Forward, TEXT("Enter"))
		&& Wire(Forward, TEXT("Forward"), Steps[1], TEXT("Activate")))) return false;

	UEdGraph& ParentRoot = *Parent.Graph->QuestlineEdGraph;
	for (const TCHAR* Label : {TEXT("Left"), TEXT("Right")})
	{
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(ParentRoot);
		Placement->NodeLabel = FText::FromString(Label);
		Placement->LinkedGraph = Child.Graph;
		Placement->RebuildOutcomePinsFromLinkedGraph();
		if (!TestTrue(TEXT("Both copies are reachable"), Wire(EntryOf(ParentRoot), TEXT("Entered"), Placement, TEXT("Activate"))))
			return false;
	}

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile the parent with both placements"), Compiler.Compile(Parent.Graph))) return false;
	for (const bool bLeft : {true, false})
	{
		const TCHAR* Placement = bLeft ? TEXT("Left") : TEXT("Right");
		const TCHAR* Second = bLeft ? TEXT("Left.Second") : TEXT("Right.Second");
		const TCHAR* OtherSecond = bLeft ? TEXT("Right.Second") : TEXT("Left.Second");
		const FQuestWorld Game;
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Parent.Graph);
		if (!TestTrue(TEXT("Both placements start before deactivation"),
			Game.IsActive(*Parent.Graph, TEXT("Left.First")) && Game.IsActive(*Parent.Graph, TEXT("Right.First")))) return false;
		USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, StepTag(*Parent.Graph, Placement));
		// The public lookup also returns aliases. Verify the contextual tag of the objective that actually started.
		const FGameplayTag OwnTag = StepTag(*Parent.Graph, Second);
		const FGameplayTag OtherTag = StepTag(*Parent.Graph, OtherSecond);
		const auto* Own = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, OwnTag);
		const auto* Other = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, OtherTag);
		TestTrue(FString::Printf(TEXT("%s starts its own deactivation objective"), Placement), Own && Own->GetOwningStepTag() == OwnTag);
		TestFalse(FString::Printf(TEXT("%s cannot start the other placement's objective"), Placement),
			Other && Other->GetOwningStepTag() == OtherTag);
	}
	return true;
}

// REQ-NARRATIVE-AUTHORING. A completion crossing a utility node is still the same completion.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompileOverlappingForwardExit, "SimpleQuest.Compile.RefusesOverlappingForwardExit",
	QuestCompilePublicationTests::Flags)
bool FQuestCompileOverlappingForwardExit::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	UEdGraph* Root = Fixture.Graph->QuestlineEdGraph;
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Step = StartFirst(*Fixture.Graph);
	auto* DirectExit = AddNode<UQuestlineNode_Exit>(*Root);
	auto* ForwardExit = AddNode<UQuestlineNode_Exit>(*Root);
	auto* AddFact = AddNode<UQuestlineNode_AddFact>(*Root);
	DirectExit->OutcomeTag = ForwardExit->OutcomeTag = Solved;
	if (!Step) return false;
	Step->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	Step->RefreshOutcomePins();
	auto* Specific = Step->FindPin(Solved.GetTagName(), EGPD_Output);
	if (!TestNotNull(TEXT("The objective exposes the named Solved output"), Specific)) return false;
	if (!TestTrue(TEXT("Different exit nodes use the same authored outcome"),
		Wire(Step, TEXT("Any Outcome"), DirectExit, TEXT("Outcome")) &&
		Wire(Step, Solved.GetTagName(), AddFact, TEXT("Enter")) &&
		Wire(AddFact, TEXT("Forward"), ForwardExit, TEXT("Outcome")))) return false;

	const FGuid Reward = AddXP(*Fixture.Graph, Solved, 5);
	FQuestlineGraphCompiler Compiler;
	AddExpectedError(TEXT("reaches a questline end node"), EAutomationExpectedErrorFlags::Contains, 0);
	for (int32 Attempt = 0; Attempt != 2; ++Attempt)
	{
		TestFalse(TEXT("The overlapping routes must be rejected before publication"), Compiler.Compile(Fixture.Graph));
		TestTrue(TEXT("A failed first compile never publishes its ID"), Fixture.Graph->GetCompiledIdentityTag().IsNone());
	}

	auto* Any = Step->FindPinChecked(TEXT("Any Outcome"));
	Specific->BreakAllPinLinks();
	if (!TestTrue(TEXT("Add the second completion route to the same output"),
		Wire(Step, TEXT("Any Outcome"), AddFact, TEXT("Enter")))) return false;
	TestFalse(TEXT("One output still cannot resolve the questline twice"), Compiler.Compile(Fixture.Graph));
	Any->BreakAllPinLinks();
	if (!Wire(Step, Solved.GetTagName(), AddFact, TEXT("Enter"))) return false;
	for (bool bThroughForward : {true, false})
	{
		if (!bThroughForward)
		{
			Specific->BreakAllPinLinks();
			if (!Wire(Step, TEXT("Any Outcome"), DirectExit, TEXT("Outcome"))) return false;
		}
		if (!TestTrue(TEXT("Either route compiles on its own"), Compiler.Compile(Fixture.Graph))) return false;
		const FQuestWorld Game;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *Observer, Reward);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		TestTrue(TEXT("Complete the active objective"), Complete(Game, *Fixture.Graph, TEXT("First"), Solved));
		auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		const auto* Record = State->GetQuestResolution(Fixture.Graph->GetIdentityTag());
		TestTrue(TEXT("One completion under the questline identity"), Record && Record->GetCount() == 1);
		TestEqual(TEXT("One reward for one completion"), Observer->Grants, 1);
	}
	return true;
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestCompileCompletionHold, "SimpleQuest.Compile.ReplaysHeldCompletion",
	QuestCompilePublicationTests::Flags)

void FQuestCompileCompletionHold::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("PrerequisiteFirst"), TEXT("CompletionFirst")};
}

bool FQuestCompileCompletionHold::RunTest(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto* Root = Fixture.Graph->QuestlineEdGraph.Get();
	auto* First = StartFirst(*Fixture.Graph);
	TArray<UQuestlineNode_Step*> Steps;
	Root->GetNodesOfClass(Steps);
	if (!First || Steps.Num() != 2) return false;
	auto* Second = Steps[0] == First ? Steps[1] : Steps[0];
	Second->PrerequisiteGateMode = EPrerequisiteGateMode::GatesCompletion;
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	First->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	Second->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	First->RefreshOutcomePins();
	Second->RefreshOutcomePins();
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Root);
	Exit->OutcomeTag = Solved;
	if (!TestTrue(TEXT("Both Steps start, and the Second waits for the First's outcome when completing"),
		Wire(EntryOf(*Root), TEXT("Entered"), Second, TEXT("Activate")) &&
		Wire(First, Solved.GetTagName(), Second, TEXT("Prerequisites")) &&
		Wire(Second, Solved.GetTagName(), Exit, TEXT("Outcome")))) return false;
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile the completion gate"), Compiler.Compile(Fixture.Graph))) return false;
	const FQuestWorld Game;
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	const FGameplayTag RootTag = Fixture.Graph->GetIdentityTag();
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
	const auto Hold = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(Game.World, StepTag(*Fixture.Graph, TEXT("First")), TEXT("Cutscene"), true);
	if (!Hold.IsValid() || !State) return false;
	const bool bFirst = Scenario == TEXT("PrerequisiteFirst");
	if (!TestTrue(TEXT("Both objectives complete successfully under the hold"),
		Complete(Game, *Fixture.Graph, bFirst ? TEXT("First") : TEXT("Second"), Solved)
		&& Complete(Game, *Fixture.Graph, bFirst ? TEXT("Second") : TEXT("First"), Solved))) return false;
	const bool bWaited = TestEqual(TEXT("The questline is unresolved while the source's advancement is held"),
		State->GetResolutionCount(RootTag), 0);
	USimpleQuestBlueprintLibrary::ReleaseQuestAdvancement(Game.World, Hold);
	return TestEqual(TEXT("Release finishes the questline without another fact event"), State->GetResolutionCount(RootTag), 1) && bWaited;
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestCompileRewardOnceThroughGate, "SimpleQuest.Compile.RewardsOnceThroughGate",
	QuestCompilePublicationTests::Flags)

void FQuestCompileRewardOnceThroughGate::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("Immediate"), TEXT("Deferred")};
}

bool FQuestCompileRewardOnceThroughGate::RunTest(const FString& Scenario)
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

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestDelayedCompletionIdentity, "SimpleQuest.Compile.DelayedCompletionIdentity",
	QuestCompilePublicationTests::Flags)
void FQuestDelayedCompletionIdentity::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("Gate"), TEXT("GateAfterRestore"), TEXT("CaptureInFirstGateReward"), TEXT("EndInFirstGateReward"), TEXT("Wrapper"), TEXT("WrapperAfterRestore")};
}

bool FQuestDelayedCompletionIdentity::RunTest(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	const bool bWrapper = Scenario.StartsWith(TEXT("Wrapper"));
	const bool bRestore = Scenario.EndsWith(TEXT("AfterRestore"));
	const bool bCaptureDuringGrant = Scenario == TEXT("CaptureInFirstGateReward");
	const bool bEndDuringGrant = Scenario == TEXT("EndInFirstGateReward");
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto& Root = *Fixture.Graph->QuestlineEdGraph;
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const TCHAR* StepPath = bWrapper ? TEXT("Wrapper.First") : TEXT("First");
	UQuestlineNode_Quest* Wrapper = nullptr;
	UEdGraph* Level = &Root;
	UQuestlineNode_Step* Step = nullptr;
	if (bWrapper)
	{
		Wrapper = AddNode<UQuestlineNode_Quest>(Root);
		Wrapper->NodeLabel = FText::FromString(TEXT("Wrapper"));
		Level = Wrapper->GetInnerGraph();
		Step = AddNode<UQuestlineNode_Step>(*Level);
		Step->NodeLabel = FText::FromString(TEXT("First"));
		if (!Wire(EntryOf(Root), TEXT("Entered"), Wrapper, TEXT("Activate"))
			|| !Wire(EntryOf(*Level), TEXT("Entered"), Step, TEXT("Activate"))) return false;
	}
	else Step = StartFirst(*Fixture.Graph);
	if (!Step) return false;
	Step->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	Step->RefreshOutcomePins();
	const auto AddExit = [&]()
	{
		auto* Exit = AddNode<UQuestlineNode_Exit>(*Level);
		Exit->OutcomeTag = Solved;
		return Exit;
	};
	auto* Fact = AddNode<UQuestlineNode_PrerequisiteFactTag>(*Level);
	Fact->FactTag = Solved;
	auto* Gate = AddNode<UQuestlineNode_PrereqGate>(*Level);
	if (!TestTrue(TEXT("Each completion reaches the gate while the shared fact is absent"),
		Wire(Step, Solved.GetTagName(), Gate, TEXT("Enter")) && Wire(Fact, TEXT("Exit"), Gate, TEXT("Prerequisites"))
		&& Wire(Gate, TEXT("Forward"), AddExit(), TEXT("Outcome")))) return false;

	FGuid Reward;
	if (Wrapper)
	{
		if (!Wire(Step, TEXT("Any Outcome"), AddExit(), TEXT("Outcome"))) return false;
		Wrapper->RebuildOutcomePinsFromInnerGraph();
		auto* Grant = AddNode<UQuestlineNode_Reward>(Root);
		auto* XP = NewObject<UXPReward>(Grant);
		Reward = XP->RewardGuid = FGuid::NewGuid();
		FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(XP, 5);
		Grant->Rewards.Add(XP);
		if (!Wire(Wrapper, Solved.GetTagName(), Grant, TEXT("Enter"))) return false;
	}
	else Reward = AddXP(*Fixture.Graph, Solved, 5);
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile the conditional route"), Compiler.Compile(Fixture.Graph))) return false;

	FSimpleQuestSaveSnapshot Snapshot;
	const FGameplayTag Completion = bWrapper ? StepTag(*Fixture.Graph, TEXT("Wrapper")) : Fixture.Graph->GetIdentityTag();
	const auto CheckAfterFact = [&](const FQuestWorld& Game, const UQuestCompileRewardObserver& Observer, int32 ExpectedGrants)
	{
		Game.Instance->GetSubsystem<UWorldStateSubsystem>()->AddFact(Solved);
		return TestEqual(TEXT("The fact grants once per still-unpublished completion"), Observer.Grants, ExpectedGrants)
			&& TestEqual(TEXT("Two originating events produce two resolution records"),
				Game.Instance->GetSubsystem<UQuestStateSubsystem>()->GetResolutionCount(Completion), 2);
	};
	{
		const FQuestWorld Game;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *Observer, Reward);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		if (!Complete(Game, *Fixture.Graph, StepPath, Solved)) return false;
		USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, StepTag(*Fixture.Graph, StepPath));
		if (!Complete(Game, *Fixture.Graph, StepPath, Solved)) return false;
		if (!TestEqual(TEXT("Only the direct wrapper route grants before the fact"), Observer->Grants, bWrapper ? 2 : 0)) return false;
		if (bEndDuringGrant)
		{
			Observer->FirstGrant = [&] { USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Fixture.Graph); };
			Game.Instance->GetSubsystem<UWorldStateSubsystem>()->AddFact(Solved);
			return TestEqual(TEXT("Stopping in the first reward cancels the remaining Gate arrival"), Observer->Grants, 1)
				&& TestEqual(TEXT("The first completed resolution stays in history"),
					Game.Instance->GetSubsystem<UQuestStateSubsystem>()->GetResolutionCount(Completion), 1);
		}
		if (bCaptureDuringGrant)
		{
			Observer->FirstGrant = [&]
			{
				FSimpleQuestSaveSnapshot Partial;
				TestEqual(TEXT("Capture cannot take a partial Gate dispatch"),
					USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Busy);
				Game.Instance->GetTimerManager().SetTimerForNextTick([&]
				{
					TestEqual(TEXT("Capture after dispatch succeeds"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World,
						Snapshot), EQuestSnapshotCaptureResult::Captured);
				});
			};
			if (!CheckAfterFact(Game, *Observer, 2)) return false;
			Game.Instance->GetTimerManager().Tick(0.016f);
		}
		else
		{
			if (!bRestore) return CheckAfterFact(Game, *Observer, 2);
			Snapshot = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
			if (!TestTrue(TEXT("The save captures both waiting events"), Snapshot.DeferredEntryQueues.Num() == 1
				&& Snapshot.DeferredEntryQueues.CreateConstIterator().Value().Activations.Num() == 2)) return false;
		}
	}
	const FQuestWorld Restored;
	TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
	ObserveXP(Restored, *Observer, Reward);
	USimpleQuestBlueprintLibrary::RestoreQuestState(Restored.World, Snapshot);
	return CheckAfterFact(Restored, *Observer, bWrapper || bCaptureDuringGrant ? 0 : 2);
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestGateForwardMultiplicity, "SimpleQuest.Compile.GateForwardMultiplicity",
	QuestCompilePublicationTests::Flags)
void FQuestGateForwardMultiplicity::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("SeparateDeactivations"), TEXT("LateCopies"), TEXT("LateCopiesAfterRestore")};
}

bool FQuestGateForwardMultiplicity::RunTest(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto& Root = *Fixture.Graph->QuestlineEdGraph;
	auto* First = StartFirst(*Fixture.Graph);
	if (!First) return false;
	TArray<UQuestlineNode_Step*> Steps;
	Root.GetNodesOfClass(Steps);
	auto* Second = Steps[1];
	if (First == Second || !Wire(EntryOf(Root), TEXT("Entered"), Second, TEXT("Activate"))) return false;
	const bool bDistinctDeactivations = Scenario == TEXT("SeparateDeactivations");
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Fact = AddNode<UQuestlineNode_PrerequisiteFactTag>(Root);
	Fact->FactTag = Solved;
	auto* Gate = AddNode<UQuestlineNode_PrereqGate>(Root);
	auto* PrereqGate = bDistinctDeactivations ? Gate : AddNode<UQuestlineNode_PrereqGate>(Root);
	if (bDistinctDeactivations)
	{
		auto* Prerequisite = AddNode<UQuestlineNode_Step>(Root);
		Prerequisite->NodeLabel = FText::FromString(TEXT("Prerequisite"));
		Prerequisite->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
		Prerequisite->RefreshOutcomePins();
		if (!Wire(EntryOf(Root), TEXT("Entered"), Prerequisite, TEXT("Activate"))
			|| !Wire(Prerequisite, Solved.GetTagName(), Gate, TEXT("Prerequisites"))) return false;
		for (auto* Source : Steps)
		{
			Source->EnsureDeactivationPinsForAutowire();
			if (!Wire(Source, TEXT("Deactivated"), Gate, TEXT("Enter"))) return false;
		}
	}
	else
	{
		// Each completion visits the open Gate first. The second path is queued until a distinct condition changes.
		First->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
		First->RefreshOutcomePins();
		if (!TestTrue(TEXT("An unresolved relay can be connected before its source is known"),
			Wire(Fact, TEXT("Exit"), PrereqGate, TEXT("Prerequisites"))
			&& Wire(First, Solved.GetTagName(), Gate, TEXT("Enter"))
			&& Wire(PrereqGate, TEXT("Forward"), Gate, TEXT("Enter"))
			&& Wire(First, TEXT("Any Outcome"), PrereqGate, TEXT("Enter")))) return false;
	}
	auto* Grant = AddNode<UQuestlineNode_Reward>(Root);
	auto* XP = NewObject<UXPReward>(Grant);
	const FGuid Reward = XP->RewardGuid = FGuid::NewGuid();
	FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(XP, 5);
	Grant->Rewards.Add(XP);
	if (!Wire(Gate, TEXT("Forward"), Grant, TEXT("Enter"))) return false;
	AssignMissingPlacementIds(*Fixture.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;

	TArray<uint8> SaveBytes;
	{
		const FQuestWorld Game;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *Observer, Reward);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		if (bDistinctDeactivations)
		{
			TestTrue(TEXT("Both sources begin live"), Game.IsActive(*Fixture.Graph, TEXT("First")) && Game.IsActive(*Fixture.Graph, TEXT("Second")));
			USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, StepTag(*Fixture.Graph, TEXT("First")));
			USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, StepTag(*Fixture.Graph, TEXT("Second")));
		}
		else
		{
			if (!Complete(Game, *Fixture.Graph, TEXT("First"), Solved)) return false;
			USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, StepTag(*Fixture.Graph, TEXT("First")));
			if (!Complete(Game, *Fixture.Graph, TEXT("First"), Solved)) return false;
		}
		if (!TestEqual(TEXT("Only the open path has awarded XP so far"), Observer->Grants, bDistinctDeactivations ? 0 : 2)) return false;
		if (!Scenario.EndsWith(TEXT("AfterRestore")))
		{
			if (bDistinctDeactivations)
			{
				if (!Complete(Game, *Fixture.Graph, TEXT("Prerequisite"), Solved)) return false;
			}
			else Game.Instance->GetSubsystem<UWorldStateSubsystem>()->AddFact(Solved);
			return TestEqual(TEXT("Gate directly awards XP once per distinct arrival"), Observer->Grants, 2);
		}
		FSimpleQuestSaveSnapshot Snapshot;
		if (!TestEqual(TEXT("The pending gate can be saved"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Snapshot),
			EQuestSnapshotCaptureResult::Captured)) return false;
		FMemoryWriter Writer(SaveBytes);
		FObjectAndNameAsStringProxyArchive Archive(Writer, false);
		Archive.ArIsSaveGame = true;
		FSimpleQuestSaveSnapshot::StaticStruct()->SerializeTaggedProperties(Archive, reinterpret_cast<uint8*>(&Snapshot), nullptr, nullptr);
		if (Archive.IsError()) return false;
	}
	FSimpleQuestSaveSnapshot Snapshot;
	FMemoryReader Reader(SaveBytes);
	FObjectAndNameAsStringProxyArchive Archive(Reader, false);
	Archive.ArIsSaveGame = true;
	FSimpleQuestSaveSnapshot::StaticStruct()->SerializeTaggedProperties(Archive, reinterpret_cast<uint8*>(&Snapshot), nullptr, nullptr);
	if (!TestTrue(TEXT("The save restores Gate history and the deferred path's queue"), !Archive.IsError()
		&& !Snapshot.GateForwardHistory.IsEmpty() && !Snapshot.DeferredEntryQueues.IsEmpty())) return false;
	const FQuestWorld Restored;
	TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
	ObserveXP(Restored, *Observer, Reward);
	if (!RestoreChecked(*this, Restored.World, Snapshot)) return false;
	Restored.Instance->GetSubsystem<UWorldStateSubsystem>()->AddFact(Solved);
	return TestEqual(TEXT("A restored delayed copy cannot repeat a Gate side effect"), Observer->Grants, 0);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestEndAfterRecompile, "SimpleQuest.Compile.EndRunAfterRecompile",
	QuestCompilePublicationTests::Flags)
bool FQuestEndAfterRecompile::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture A(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture B(*(TEXT("/Temp/") + UniqueName()));
	A.Graph->SetQuestlineID(UniqueName());
	B.Graph->SetQuestlineID(UniqueName());
	SetReplay(*A.Graph, true);
	AssignMissingPlacementIds(*A.Graph);
	AssignMissingPlacementIds(*B.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Two independent quests have playable entries"), StartFirst(*A.Graph) && StartFirst(*B.Graph)
		&& Compiler.Compile(A.Graph) && Compiler.Compile(B.Graph))) return false;
	const FQuestWorld Game;
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, A.Graph);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, B.Graph);
	if (!TestTrue(TEXT("Both objectives are active"), Game.IsActive(*A.Graph, TEXT("First")) && Game.IsActive(*B.Graph, TEXT("First")))) return false;
	FSimpleQuestSaveSnapshot Snapshot;
	if (!TestEqual(TEXT("Both active placements can be saved"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Snapshot),
		EQuestSnapshotCaptureResult::Captured)) return false;
	TArray<UQuestlineNode_Step*> Steps;
	A.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	EntryOf(*A.Graph->QuestlineEdGraph)->FindPinChecked(TEXT("Entered"))->BreakAllPinLinks();
	if (!TestTrue(TEXT("Recompile the asset with a different entry"),
		Steps.Num() == 2 && Wire(EntryOf(*A.Graph->QuestlineEdGraph), TEXT("Entered"), Steps[1], TEXT("Activate"))
		&& Compiler.Compile(A.Graph))) return false;
	USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, A.Graph);
	TestFalse(TEXT("End releases the objective held by the current game instance"), Game.IsActive(*A.Graph, TEXT("First")));
	TestTrue(TEXT("The other quest is still playing"), Game.IsActive(*B.Graph, TEXT("First")));
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, A.Graph);
	TestTrue(TEXT("Replay in the same game instance uses its published entry"), Game.IsActive(*A.Graph, TEXT("First")));
	TestFalse(TEXT("Replay does not start the entry of the recompiled asset"), Game.IsActive(*A.Graph, TEXT("Second")));
	USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, A.Graph);
	if (!TestFalse(TEXT("Restore must reactivate the original objective"), Game.IsActive(*A.Graph, TEXT("First")))) return false;
	if (!RestoreChecked(*this, Game.World, Snapshot)) return false;
	return TestTrue(TEXT("Restore uses the registered instance after recompile"), Game.IsActive(*A.Graph, TEXT("First")));
}

namespace QuestCompilePublicationTests
{
	class FFilteringCompiler : public FQuestlineGraphCompiler
	{
	public:
		explicit FFilteringCompiler(UQuestlineGraph& InAsset) : Asset(InAsset) {}
		UQuestlineGraph& Asset;
		bool bReceivedAsset = false;
		bool bCoherent = false;
		int32 Registrations = 0;
		bool bAlreadyPublished = false;

	protected:
		void RegisterCompiledTags(UQuestlineGraph* Graph) override
		{
			++Registrations;
			const FName Root = Graph->GetCompiledIdentityTag();
			bCoherent = !Graph->GetCompiledNodes().IsEmpty() && !Root.IsNone() && Graph->GetCompiledQuestTags().Contains(Root);
			if (Registrations == 1) bAlreadyPublished = FGameplayTag::RequestGameplayTag(Root, false).IsValid();
			bReceivedAsset = Graph == &Asset && !Graph->HasAnyFlags(RF_Transient) && Graph->QuestlineEdGraph != nullptr;
			FQuestlineGraphCompiler::RegisterCompiledTags(Graph);
		}

		void ResolvePinToTags(UEdGraphPin* Pin, const FString& Prefix,
			const TMap<FName, TArray<FQuestBoundaryCompletion>>& Boundaries, TArray<FString>& Visited,
			TArray<FName>& Tags, TArray<FQuestBoundaryCompletion>& Completions,
			TMap<FName, TArray<TWeakObjectPtr<const UEdGraphNode>>>* Exits,
			TArray<FQuestGraphResolution>* Resolutions, TArray<FName>* Deactivations) override
		{
			FQuestlineGraphCompiler::ResolvePinToTags(Pin, Prefix, Boundaries, Visited, Tags, Completions, Exits, Resolutions, Deactivations);
			if (Resolutions) Resolutions->RemoveAll([](const auto& Exit)
			{
				return Exit.OutcomeTag.GetTagName() == TEXT("SimpleQuest.Outcome.Solved");
			});
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompilerHooks, "SimpleQuest.Compile.PreservesCompilerHooks",
	QuestCompilePublicationTests::Flags)
bool FQuestCompilerHooks::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Fixture.Graph->QuestlineEdGraph);
	Exit->OutcomeTag = Solved;
	if (!TestTrue(TEXT("There is a completion for the override to filter"),
		Wire(StartFirst(*Fixture.Graph), TEXT("Any Outcome"), Exit, TEXT("Outcome")))) return false;
	const FGuid Reward = AddXP(*Fixture.Graph, Solved, 5);
	FFilteringCompiler Compiler(*Fixture.Graph);
	for (int32 Attempt = 0; Attempt != 2; ++Attempt)
	{
		if (!TestTrue(TEXT("Compile with the public extension"), Compiler.Compile(Fixture.Graph))) return false;
		TestTrue(TEXT("The registrar receives the original asset"), Compiler.bReceivedAsset);
		TestTrue(TEXT("A registrar sees one version of the nodes, name and tags"), Compiler.bCoherent);
		TestEqual(TEXT("The public hook decides when publication begins"), Compiler.Registrations, Attempt + 1);
		TestFalse(TEXT("The tag index must not be changed behind the registrar's back"), Compiler.bAlreadyPublished);
		TestTrue(TEXT("The base hook publishes the graph"), FGameplayTag::RequestGameplayTag(
			Fixture.Graph->GetCompiledIdentityTag(), false).IsValid());
		const FQuestWorld Game;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *Observer, Reward);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		TestTrue(TEXT("The objective completes through the public API"), Complete(Game, *Fixture.Graph, TEXT("First"), Solved));
		TestEqual(TEXT("The filtered Exit never rewards on the first or subsequent compile"), Observer->Grants, 0);
	}

	QuestTestFixtures::FCompileFixture Fresh(*(TEXT("/Temp/") + UniqueName()));
	Fresh.Graph->SetQuestlineID(UniqueName());
	SetReplay(*Fresh.Graph, false);
	auto* First = StartFirst(*Fresh.Graph);
	TArray<UQuestlineNode_Step*> Steps;
	Fresh.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	if (!First || Steps.Num() != 2) return false;
	First->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	First->RefreshOutcomePins();
	if (!Wire(First, Solved.GetTagName(), Steps[1], TEXT("Prerequisites"))) return false;
	FQuestlineGraphCompiler DefaultCompiler;
	for (int32 Attempt = 0; Attempt < 2; ++Attempt)
	{
		if (!DefaultCompiler.Compile(Fresh.Graph)) return false;
		const auto* Target = Fresh.Graph->GetCompiledNodes().FindRef(StepTag(*Fresh.Graph, TEXT("Second")).GetTagName()).Get();
		if (!Target) return false;
		const auto& Nodes = Target->GetPrerequisiteExpression().Nodes;
		const auto* Path = Nodes.FindByPredicate([](const auto& Leaf) { return Leaf.Type == EPrerequisiteExpressionType::Leaf_Path; });
		if (!TestTrue(TEXT("Ordinary non-replayable path prerequisite"), Path && !Path->bResettableRead)) return false;
		const FName Expected = FQuestTagComposer::MakeNodePathFact(StepTag(*Fresh.Graph, TEXT("First")).GetTagName(), Solved.GetTagName());
		TestEqual(TEXT("The diagnostic path exists on the first compile and recompile"), Path->LeafTag.GetTagName(), Expected);
	}
	return true;
}


// REQ-NARRATIVE-AUTHORING. Failure after Rename preflight leaves the previous quest and rewards playable.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompileMoveFailure, "SimpleQuest.Compile.FailedMovePreservesPublication",
	QuestCompilePublicationTests::Flags)
bool FQuestCompileMoveFailure::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto* Step = StartFirst(*Fixture.Graph);
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Fixture.Graph->QuestlineEdGraph);
	Exit->OutcomeTag = Solved;
	if (!Wire(Step, TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return false;
	const FGuid Reward = AddXP(*Fixture.Graph, Solved, 10);
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Publish the first graph"), Compiler.Compile(Fixture.Graph))) return false;
	const auto Previous = Fixture.Graph->GetCompiledNodes();
	const auto Tags = Fixture.Graph->GetCompiledQuestTags();
	Fixture.Graph->QuestlineRewards.FindChecked(Solved).Rewards = {NewObject<UQuestCompileUnmovableReward>(Fixture.Graph)};
	Step->NodeLabel = FText::FromString(TEXT("Replacement"));
	const FName NewTag(Fixture.Graph->GetCompiledIdentityTag().ToString() + TEXT(".Replacement"));

	AddExpectedError(TEXT("cannot move compiled subobject"), EAutomationExpectedErrorFlags::Contains, 0);
	TestFalse(TEXT("An export that cannot move makes publication fail"), Compiler.Compile(Fixture.Graph));
	TestEqual(TEXT("The previous published tag list remains"), Fixture.Graph->GetCompiledQuestTags(), Tags);
	TestFalse(TEXT("The candidate is not left in the tag registry"), FGameplayTag::RequestGameplayTag(NewTag, false).IsValid());
	for (const auto& Pair : Previous)
	{
		const auto* Retained = Fixture.Graph->GetCompiledNodes().FindRef(Pair.Key).Get();
		TestTrue(TEXT("The original export is still stored in the original asset"), Retained && Retained == Pair.Value
			&& Retained->GetOuter() == Fixture.Graph);
	}

	const FQuestWorld Game;
	TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
	ObserveXP(Game, *Observer, Reward);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
	TestTrue(TEXT("The previously published objective can complete"), Complete(Game, *Fixture.Graph, TEXT("First"), Solved));
	return TestEqual(TEXT("It still grants the originally published reward"), Observer->Grants, 1);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestApplyRewardOrder, "SimpleQuest.Resolver.Apply.RewardOrderAndInvalidClass",
	QuestCompilePublicationTests::Flags)
bool FQuestApplyRewardOrder::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Step = StartFirst(*Fixture.Graph);
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Fixture.Graph->QuestlineEdGraph);
	Exit->OutcomeTag = Solved;
	if (!Wire(Step, TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return false;
	const FGuid FirstID = AddXP(*Fixture.Graph, Solved, 100);
	AssignMissingPlacementIds(*Fixture.Graph);
	const FGuid SecondID = AddXP(*Fixture.Graph, Solved, 20);
	auto& Rewards = Fixture.Graph->QuestlineRewards.FindChecked(Solved).Rewards;
	auto* First = Rewards[0].Get();
	auto* Clamp = NewObject<UClampAmountModifier>(First, NAME_None, RF_Transactional);
	FindFProperty<FIntProperty>(Clamp->GetClass(), TEXT("MaxAmount"))->SetPropertyValue_InContainer(Clamp, 10);
	AppendModifier(*First, *Clamp);

	auto& Editor = ISimpleQuestEditorModule::Get();
	TMap<FString, FString> Files;
	TArray<FString> Warnings;
	FString Error;
	if (!TestTrue(TEXT("Export the authored reward order"), Editor.ExportQuestline(Fixture.Graph, TEXT("TSV"), nullptr, Files, Warnings, Error))) return false;
	Rewards.Swap(0, 1);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;

	const auto Apply = [&](const TMap<FString, FString>& Source, FQuestInPlacePlan& Applied)
	{
		FQuestInPlacePlan Reviewed;
		if (!Editor.PlanInPlaceImport(Source, TEXT("TSV"), Fixture.Graph, nullptr, false, Reviewed, Error))
		{
			AddError(Error);
			return false;
		}
		const FScopedTransaction Transaction(INVTEXT("Apply test reward source"));
		if (Editor.ApplyInPlaceImport(Source, TEXT("TSV"), Fixture.Graph, nullptr, false, false, Reviewed, Applied, Error)) return true;
		AddError(Error);
		return false;
	};
	const auto CheckGrants = [&](const TCHAR* Message, const TArray<int32>& Expected)
	{
		const FQuestWorld Game;
		if (!Game.World) return false;
		TArray<int32> Actual;
		TStrongObjectPtr<UQuestCompileRewardObserver> A(NewObject<UQuestCompileRewardObserver>());
		TStrongObjectPtr<UQuestCompileRewardObserver> B(NewObject<UQuestCompileRewardObserver>());
		A->FirstGrant = [&] { Actual.Append(A->Amounts); };
		B->FirstGrant = [&] { Actual.Append(B->Amounts); };
		ObserveXP(Game, *A, FirstID);
		ObserveXP(Game, *B, SecondID);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		return Complete(Game, *Fixture.Graph, TEXT("First"), Solved) && TestEqual(Message, Actual, Expected);
	};
	FQuestInPlacePlan Applied;
	if (!Apply(Files, Applied)) return false;
	for (const FString& Refusal : Applied.Refusals) AddError(Refusal);
	if (!TestTrue(TEXT("Apply an order-only change"), Applied.Refusals.IsEmpty())) return false;
	if (!CheckGrants(TEXT("Grant order agrees with the exported indices"), {10, 20})) return false;
	if (!GEditor->UndoTransaction() || !CheckGrants(TEXT("Undo restores both the previous order and the clamp"), {20, 10})) return false;

	for (auto& [Name, Contents] : Files)
		Contents.ReplaceInline(TEXT("ClampAmountModifier"), TEXT("MissingAuthoredModifier"), ESearchCase::CaseSensitive);
	Applied = {};
	if (!TestTrue(TEXT("The missing modifier class refuses the staged Apply"), Apply(Files, Applied)
		&& Applied.Refusals.ContainsByPredicate([](const FString& Problem) { return Problem.Contains(TEXT("MissingAuthoredModifier")); }))) return false;
	if (!CheckGrants(TEXT("The refused Apply leaves the original reward and clamp intact"), {20, 10})) return false;
	return TestTrue(TEXT("The refused Apply preserves Redo"), GEditor->RedoTransaction())
		&& CheckGrants(TEXT("Redo grants in the authored order with the working clamp"), {10, 20});
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestLegacyRewardEdits, "SimpleQuest.Resolver.Apply.LegacyRewardEdits",
	QuestCompilePublicationTests::Flags)
void FQuestLegacyRewardEdits::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("JSON"), TEXT("TSV")};
}

bool FQuestLegacyRewardEdits::RunTest(const FString& Format)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Fixture.Graph->QuestlineEdGraph);
	Exit->OutcomeTag = Solved;
	if (!Wire(StartFirst(*Fixture.Graph), TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return false;
	AssignMissingPlacementIds(*Fixture.Graph);
	AddXP(*Fixture.Graph, Solved, 10);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;
	auto& Module = ISimpleQuestEditorModule::Get();
	TMap<FString, FString> Files;
	TArray<FString> Warnings;
	FString Error;
	if (!Module.ExportQuestline(Fixture.Graph, Format, nullptr, Files, Warnings, Error)) return false;
	FJsonQuestDataFormat Json;
	FTsvQuestDataFormat Tsv;
	ISimpleQuestDataFormat& Provider = Format == TEXT("JSON") ? static_cast<ISimpleQuestDataFormat&>(Json) : Tsv;
	FQuestDataBundle Legacy;
	if (!Provider.ReadBundle(Files, Legacy)) return false;
	// HQ-PLAN. Reject invalid values in an owned child before publishing a fresh asset.
	{
		auto Invalid = Legacy;
		bool Changed = false;
		for (auto& Pair : Invalid.TablesByType)
			for (auto& Row : Pair.Value.Rows)
				if (auto* Cell = Row.Cells.Find(TEXT("Amount")))
				{
					*Cell = FQuestDataValue::MakeEmpty();
					Cell->Kind = EQuestDataValueKind::Bool;
					Cell->bBool = true;
					Changed = true;
				}
		TMap<FString, const FQuestDataRow*> Nodes;
		TSet<FString> Keys;
		FString Failure;
		FQuestCreateOutcome Created;
		if (!TestTrue(TEXT("Reward amount present"), Changed)) return false;
		const bool Accepted = QuestImport_ValidateBundle(nullptr, Invalid, Nodes, Keys, Warnings, Failure)
			&& QuestImport_CreateFromBundle(Invalid, Nodes, TEXT("/Temp"), UniqueName(), Created, Warnings, Failure, Fixture.Graph);
		TestTrue(TEXT("A bad nested amount refuses the whole import"), !Accepted && Failure.Contains(TEXT("Amount")));
	}
	const FString SelfKey = Legacy.TablesByType.FindChecked(TEXT("questline_graph")).Rows[0].Key;
	Legacy.TablesByType.Remove(TEXT("quest_reward_set"));
	FString OriginalRewardKey, EntryKey, FlatKey;
	FQuestDataRow* RewardRow = nullptr;
	for (auto& [Stem, Table] : Legacy.TablesByType)
	{
		for (FQuestDataRow& Row : Table.Rows)
		{
			const int32 Close = Row.Key.Find(TEXT("]/Rewards["));
			if (!Row.Key.StartsWith(SelfKey + TEXT("/QuestlineRewards[")) || Close == INDEX_NONE) continue;
			OriginalRewardKey = Row.Key;
			EntryKey = Row.Key.Left(Close + 1);
			FlatKey = EntryKey + TEXT(".Rewards[0]");
			Row.Key = FlatKey;
			Row.Cells.Remove(TEXT("index"));
			RewardRow = &Row;
		}
	}
	if (!TestNotNull(TEXT("Export contains a reward to render using the historical position key"), RewardRow)) return false;
	Legacy.Edges.RemoveAll([&](const auto& Edge) { return Edge.To == EntryKey; });
	for (auto& Edge : Legacy.Edges)
	{
		if (Edge.To != OriginalRewardKey) continue;
		Edge.From = SelfKey;
		Edge.To = FlatKey;
		Edge.Type = FString::Printf(TEXT("contains(%s)"), *FlatKey.Mid(SelfKey.Len() + 1));
	}
	Fixture.Graph->QuestlineRewards.Reset();
	if (!Compiler.Compile(Fixture.Graph)) return false;
	const auto ApplyAmount = [&](const TCHAR* Amount)
	{
		RewardRow->Cells.FindOrAdd(TEXT("Amount")) = FQuestDataValue::MakeNumber(Amount);
		Files.Reset();
		FQuestInPlacePlan Reviewed, Applied;
		if (!Provider.WriteBundle(Legacy, Files) || !Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, Reviewed, Error)) return false;
		const FScopedTransaction Transaction(INVTEXT("Apply legacy position-keyed quest rewards"));
		const bool AppliedCleanly = Module.ApplyInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, false, Reviewed, Applied, Error)
			&& Applied.Refusals.IsEmpty();
		if (!AppliedCleanly) AddError(Error + FString::Join(Applied.Refusals, TEXT(" | ")));
		return AppliedCleanly;
	};
	const auto Pays = [&](const TCHAR* Message, int32 Expected)
	{
		const auto* Compiled = Fixture.Graph->GetCompiledQuestlineRewards().Find(Fixture.Graph->GetCompiledIdentityTag());
		const auto* Set = Compiled ? Compiled->RewardsByOutcome.Find(Solved) : nullptr;
		if (!Set || Set->Rewards.Num() != 1) return TestTrue(Message, false);
		const FQuestWorld Game;
		if (!Game.World) return false;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *Observer, Set->Rewards[0]->RewardGuid);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		return Complete(Game, *Fixture.Graph, TEXT("First"), Solved) && TestEqual(Message, Observer->Amounts, TArray<int32>{Expected});
	};
	FQuestInPlacePlan Identical;
	return TestTrue(TEXT("The first legacy import succeeds before any package Save"), ApplyAmount(TEXT("10")))
		&& Pays(TEXT("The first import grants 10 XP"), 10)
		&& TestTrue(TEXT("A second import updates an existing legacy reward"), ApplyAmount(TEXT("60")))
		&& Pays(TEXT("The second import grants 60 XP"), 60)
		&& TestTrue(TEXT("Replanning the identical legacy files has no stale reward edits"),
			Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, Identical, Error)
			&& !Identical.Entries.ContainsByPredicate([](const auto& Entry) { return !Entry.Changes.IsEmpty(); }))
		&& GEditor->UndoTransaction() && Pays(TEXT("Undo restores the previous legacy value"), 10)
		&& GEditor->RedoTransaction() && Pays(TEXT("Redo restores the new legacy value"), 60);
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestApplySameNamedModifiers, "SimpleQuest.Resolver.Apply.SameNamedBlueprintModifiers",
	QuestCompilePublicationTests::Flags)
void FQuestApplySameNamedModifiers::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("JSON"), TEXT("TSV")};
}

bool FQuestApplySameNamedModifiers::RunTest(const FString& Format)
{
	using namespace QuestCompilePublicationTests;
	const FString Root = TEXT("/Game/SimpleQuestAutomation/") + UniqueName();
	QuestTestFixtures::FCompileFixture Fixture(*(Root / TEXT("QL_Modifiers")));
	Fixture.Graph->SetQuestlineID(UniqueName());
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Fixture.Graph->QuestlineEdGraph);
	Exit->OutcomeTag = Solved;
	if (!Wire(StartFirst(*Fixture.Graph), TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return false;
	const FGuid RewardID = AddXP(*Fixture.Graph, Solved, 100);
	UQuestRewardBase* Reward = Fixture.Graph->QuestlineRewards.FindChecked(Solved).Rewards[0];
	const auto BlueprintClass = [&](const TCHAR* Folder, UClass* Parent)
	{
		auto* Blueprint = FKismetEditorUtilities::CreateBlueprint(Parent, CreatePackage(*(Root / Folder / TEXT("BP_Adjust"))),
			TEXT("BP_Adjust"), BPTYPE_Normal);
		return Blueprint ? Blueprint->GeneratedClass.Get() : nullptr;
	};
	UClass* ClampClass = BlueprintClass(TEXT("Clamp"), UClampAmountModifier::StaticClass());
	UClass* ScaleClass = BlueprintClass(TEXT("Scale"), UScaleAmountModifier::StaticClass());
	if (!TestTrue(TEXT("The two Blueprint modifiers have the same short name and different native properties"),
		ClampClass && ScaleClass && ClampClass != ScaleClass && ClampClass->GetFName() == ScaleClass->GetFName())) return false;
	auto* Clamp = NewObject<UClampAmountModifier>(Reward, ClampClass, NAME_None, RF_Transactional);
	auto* Scale = NewObject<UScaleAmountModifier>(Reward, ScaleClass, NAME_None, RF_Transactional);
	const auto* Max = FindFProperty<FIntProperty>(ClampClass, TEXT("MaxAmount"));
	const auto* Multiplier = FindFProperty<FFloatProperty>(ScaleClass, TEXT("Multiplier"));
	const bool bResetScale = Format == TEXT("JSON");
	Max->SetPropertyValue_InContainer(Clamp, 10);
	Multiplier->SetPropertyValue_InContainer(Scale, bResetScale ? 1.0f : 2.0f);
	AppendModifier(*Reward, *Clamp);
	AppendModifier(*Reward, *Scale);
	AssignMissingPlacementIds(*Fixture.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;
	auto& Editor = ISimpleQuestEditorModule::Get();
	TMap<FString, FString> Files;
	TArray<FString> Warnings;
	FString Error;
	if (!Editor.ExportQuestline(Fixture.Graph, Format, nullptr, Files, Warnings, Error))
	{
		AddError(Error);
		return false;
	}
	TArray<FString> Written;
	Files.GenerateValueArray(Written);
	const FString Export = FString::Join(Written, TEXT("\n"));
	TestTrue(TEXT("The shared table covers both qualified types and both property columns"), Export.Contains(ClampClass->GetPathName())
		&& Export.Contains(ScaleClass->GetPathName()) && Export.Contains(TEXT("MaxAmount")) && Export.Contains(TEXT("Multiplier")));
	Max->SetPropertyValue_InContainer(Clamp, 11);
	Multiplier->SetPropertyValue_InContainer(Scale, 3.0f);
	if (!Compiler.Compile(Fixture.Graph)) return false;
	FQuestInPlacePlan Reviewed, Applied;
	if (!Editor.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, bResetScale, Reviewed, Error))
	{
		AddError(Error);
		return false;
	}
	{
		const FScopedTransaction Transaction(INVTEXT("Apply the two Blueprint reward modifiers"));
		if (!Editor.ApplyInPlaceImport(Files, Format, Fixture.Graph, nullptr, bResetScale, false, Reviewed, Applied, Error))
		{
			AddError(Error);
			return false;
		}
	}
	const auto CheckGrant = [&](const TCHAR* Message, int32 Amount)
	{
		const FQuestWorld Game;
		if (!Game.World) return false;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *Observer, RewardID);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		return Complete(Game, *Fixture.Graph, TEXT("First"), Solved) && TestEqual(Message, Observer->Amounts, TArray<int32>{Amount});
	};
	const int32 Expected = bResetScale ? 10 : 20;
	return TestTrue(TEXT("The plan applies the fields without replacing the authored classes"), Applied.Refusals.IsEmpty()
		&& Max->GetPropertyValue_InContainer(Clamp) == 10 && Multiplier->GetPropertyValue_InContainer(Scale) == (bResetScale ? 1.0f : 2.0f))
		&& CheckGrant(TEXT("Imported modifiers grant the amount from their compiled settings"), Expected)
		&& GEditor->UndoTransaction() && CheckGrant(TEXT("Undo restores both edited values"), 33)
		&& GEditor->RedoTransaction() && CheckGrant(TEXT("Redo restores both imported values"), Expected);
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward",
	QuestCompilePublicationTests::Flags)
void FQuestDirectRewardStopsForward::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("Normal"), TEXT("EndOnGrant"), TEXT("ResetOnGrant"), TEXT("EndOnRootEnded"), TEXT("ResetOnRootEnded"),
		TEXT("EndOnRootRecord"), TEXT("ResetOnRootRecord"),
		TEXT("ResetBetweenGrants"), TEXT("BlockedSecondGrant"), TEXT("AllowedSecondGrant")};
}

bool FQuestDirectRewardStopsForward::RunTest(const FString& Scenario)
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

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestGroupFirstSignalReachesColdListener, "SimpleQuest.Runtime.ActivationGroup.FirstSignalReachesColdListener",
	QuestCompilePublicationTests::Flags)
void FQuestGroupFirstSignalReachesColdListener::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("Delivery"), TEXT("ResetFromExactListener"), TEXT("IndependentPublicationAfterReset")};
}

bool FQuestGroupFirstSignalReachesColdListener::RunTest(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	const FString Root = TEXT("/Game/SimpleQuestAutomation/") + UniqueName();
	QuestTestFixtures::FCompileFixture Source(*(Root / TEXT("QL_Sender")));
	QuestTestFixtures::FCompileFixture Receiver(*(Root / TEXT("QL_Listener")));
	Source.Graph->SetQuestlineID(UniqueName());
	Receiver.Graph->SetQuestlineID(UniqueName());
	const FSoftObjectPath ReceiverPath(Receiver.Graph);
	const FString ReceiverPackage = Receiver.Package->GetName();
	const FString Filename = FPackageName::LongPackageNameToFilename(ReceiverPackage, FPackageName::GetAssetPackageExtension());
	const FString GroupName = FQuestTagComposer::ActivationGroupNamespace + UniqueName();
	const FString SenderGroupName = GroupName + TEXT(".Child");
	const FString IndependentGroupName = FQuestTagComposer::ActivationGroupNamespace + UniqueName();
	FGameplayTag Group, SenderGroup, IndependentGroup;
	const FScopedFixtureGameplayTags GroupTags(TEXT("SimpleQuest"), TEXT("SimpleQuest"),
		{{Group, *GroupName}, {SenderGroup, *SenderGroupName}, {IndependentGroup, *IndependentGroupName}});
	const bool bReset = Scenario != TEXT("Delivery");
	const bool bPublishAgain = Scenario == TEXT("IndependentPublicationAfterReset");
	auto* Work = StartFirst(*Source.Graph);
	if (!Work) return false;
	Work->EnsureDeactivationPinsForAutowire();
	auto* Sender = AddNode<UQuestlineNode_ActivationGroupEntry>(*Source.Graph->QuestlineEdGraph);
	Sender->SetGroupTag(SenderGroup);
	const auto ConnectListener = [&](UQuestlineGraph& Graph, int32 Index, FGameplayTag ListenOn)
	{
		TArray<UQuestlineNode_Step*> Steps;
		Graph.QuestlineEdGraph->GetNodesOfClass(Steps);
		auto* Listener = AddNode<UQuestlineNode_ActivationGroupExit>(*Graph.QuestlineEdGraph);
		Listener->SetGroupTag(ListenOn);
		return Steps.IsValidIndex(Index) && Wire(Listener, TEXT("Exit"), Steps[Index], TEXT("Activate"));
	};
	if (!Wire(Work, TEXT("Deactivated"), Sender, TEXT("Enter")) || !ConnectListener(*Source.Graph, 1, Group)
		|| !ConnectListener(*Receiver.Graph, 0, SenderGroup) || !ConnectListener(*Receiver.Graph, 1, IndependentGroup)) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Source.Graph) || !Compiler.Compile(Receiver.Graph)) return false;
	const FGameplayTag ReceiverTag = StepTag(*Receiver.Graph, TEXT("First"));
	const FGameplayTag IndependentTag = StepTag(*Receiver.Graph, TEXT("Second"));
	ON_SCOPE_EXIT
	{
		if (UPackage* Loaded = FindPackage(nullptr, *ReceiverPackage))
		{
			ResetLoaders(Loaded);
			FAssetRegistryModule::PackageDeleted(Loaded);
		}
		ISimpleQuestEditorModule::Get().RegisterCompiledTags(ReceiverPackage, {});
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	FAssetRegistryModule::AssetCreated(Receiver.Graph);
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	if (!UPackage::SavePackage(Receiver.Package, Receiver.Graph, *Filename, Args)) return false;
	FAssetRegistryModule::GetRegistry().ScanFilesSynchronous({FPaths::ConvertRelativePathToFull(Filename)}, true);
	{
		Receiver.Package->SetDirtyFlag(false);
		const TStrongObjectPtr<UQuestlineGraph> KeepSource(Source.Graph);
		const TArray<UPackage*> Packages{Receiver.Package};
		UPackageTools::FUnloadPackageParams Unload(Packages);
		Unload.bResetTransBuffer = false;
		Receiver.Graph = nullptr;
		Receiver.Package = nullptr;
		if (!TestTrue(TEXT("The matching listener begins unloaded in the first game session"),
			UPackageTools::UnloadPackages(Unload) && ReceiverPath.ResolveObject() == nullptr)) return false;
	}
	// Keep the manager UObject reachable after shutdown, as it can be until the next GC.
	const auto Retired = MakeShared<TArray<TStrongObjectPtr<UQuestManagerSubsystem>>>();
	const auto CheckDelivery = [&]
	{
		const FQuestWorld Game;
		if (!Game.World) return false;
		Retired->Emplace(Game.Instance->GetSubsystem<UQuestManagerSubsystem>());
		TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
		if (bReset)
		{
			auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
			Observer->FirstStart = [&Game, Signals, IndependentGroup, bPublishAgain]
			{
				USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
				if (bPublishAgain) Signals->PublishMessage(IndependentGroup,
					FQuestActivationGroupTriggeredEvent(IndependentGroup, FQuestObjectiveRuntimeContext{}, NAME_None));
			};
			Signals->SubscribeMessage(ReceiverTag, Observer.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
		}
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
		USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, StepTag(*Source.Graph, TEXT("First")));
		const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		if (bReset)
		{
			const bool ResetIsolated = Observer->Starts == 1 && !Game.IsActive(*Source.Graph, TEXT("Second"))
				&& !USimpleQuestBlueprintLibrary::IsQuestLive(Game.World, ReceiverTag)
				&& State->GetEntryCount(ReceiverTag) == 0 && State->GetEntryCount(StepTag(*Source.Graph, TEXT("Second"))) == 0
				&& USimpleQuestBlueprintLibrary::IsQuestLive(Game.World, IndependentTag) == bPublishAgain
				&& State->GetEntryCount(IndependentTag) == (bPublishAgain ? 1 : 0);
			if (!ResetIsolated || !bPublishAgain) return ResetIsolated;

			USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
			Game.Instance->GetSubsystem<USignalSubsystem>()->PublishMessage(IndependentGroup,
				FQuestActivationGroupTriggeredEvent(IndependentGroup, FQuestObjectiveRuntimeContext{}, TEXT("ExternalSource")));
			TestEqual(TEXT("The legacy source label is diagnostic, not a lifetime"), State->GetEntryCount(IndependentTag), 1);

			// An explicit new game keeps the warm listener. Loading another slot must
			// agree with a fresh instance loading that same slot, with no source roots.
			const auto LoadEmptySlot = [&](const FQuestWorld& Target)
			{
				USimpleQuestBlueprintLibrary::RestoreQuestState(Target.World, FSimpleQuestSaveSnapshot{});
				Target.Instance->GetSubsystem<USignalSubsystem>()->PublishMessage(IndependentGroup,
					FQuestActivationGroupTriggeredEvent(IndependentGroup, FQuestObjectiveRuntimeContext{}, NAME_None));
				return Target.Instance->GetSubsystem<UQuestStateSubsystem>()->GetEntryCount(IndependentTag);
			};
			const FQuestWorld Fresh;
			const auto ColdCount = LoadEmptySlot(Fresh);
			return TestEqual(TEXT("Another slot has the same passive subscribers after prior play as on a cold load"),
				LoadEmptySlot(Game), ColdCount);
		}
		return Game.IsActive(*Source.Graph, TEXT("Second"))
			&& USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, ReceiverTag) != nullptr
			&& State->GetEntryCount(ReceiverTag) == 1 && State->GetEntryCount(StepTag(*Source.Graph, TEXT("Second"))) == 1;
	};
	const bool bCold = TestTrue(TEXT("First delivery honors the source session with a cold listener"), CheckDelivery());
	const bool bResident = TestTrue(TEXT("Delivery honors the same session boundaries with a resident listener"), CheckDelivery());
	// The listener is now resident, but the streamable manager still owes the warm-up its callback.
	const auto Instances = [Retired]
	{
		TSet<TWeakObjectPtr<UQuestNodeBase>> Nodes;
		for (const auto& Manager : *Retired)
			ForEachObjectWithOuter(Manager.Get(), [&Nodes](UObject* Object)
			{
				if (auto* Node = Cast<UQuestNodeBase>(Object)) Nodes.Add(Node);
#if UE_VERSION_OLDER_THAN(5, 8, 0)
			}, false);
#else
			}, EGetObjectsFlags::None);
#endif
		return Nodes;
	};
	const auto Previous = Instances();
	const uint64 Dispatched = GFrameCounter;
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, Instances, Previous, Dispatched]
	{
		if (GFrameCounter < Dispatched + 2) return false;
		TestTrue(TEXT("A delayed warm-up cannot repopulate a retired manager"), Instances().Difference(Previous).IsEmpty());
		return true;
	}));
	return bCold && bResident;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestEndDuringLiveFact, "SimpleQuest.Runtime.EndDuringLiveFact",
	QuestCompilePublicationTests::Flags)
bool FQuestEndDuringLiveFact::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Child(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Parent(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Other(*(TEXT("/Temp/") + UniqueName()));
	Child.Graph->SetQuestlineID(UniqueName());
	Parent.Graph->SetQuestlineID(UniqueName());
	Other.Graph->SetQuestlineID(UniqueName());
	if (!StartFirst(*Child.Graph)) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Child.Graph)) return false;
	for (UQuestlineGraph* Graph : {Parent.Graph, Other.Graph})
	{
		auto& Root = *Graph->QuestlineEdGraph;
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(Root);
		Placement->NodeLabel = INVTEXT("Placement");
		Placement->LinkedGraph = Child.Graph;
		if (!Wire(EntryOf(Root), TEXT("Entered"), Placement, TEXT("Activate")) || !Compiler.Compile(Graph)) return false;
	}
	const auto Node = StepTag(*Parent.Graph, TEXT("Placement.First"));
	const auto Alias = StepTag(*Child.Graph, TEXT("First"));
	const auto Live = FQuestTagComposer::ResolveStateFactTag(Node, EQuestStateLeaf::Live);
	const auto AliasLive = FQuestTagComposer::ResolveStateFactTag(Alias, EQuestStateLeaf::Live);
	if (!TestTrue(TEXT("The placement and its source have distinct registered fact channels"), Live.IsValid() && AliasLive.IsValid() && Live != AliasLive)) return false;
	for (int32 Scenario = 0; Scenario != 5; ++Scenario)
	{
		const FQuestWorld Game;
		if (!Game.World) return false;
		const auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		const bool bStopOnFact = Scenario >= 1 && Scenario <= 3;
		const bool bOtherLive = Scenario >= 3;
		if (bOtherLive)
		{
			USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Other.Graph);
			if (!TestTrue(TEXT("The other parent contributes once before the new launch"), Game.IsActive(*Other.Graph, TEXT("Placement.First"))
				&& Facts->GetFactValue(AliasLive) == 1)) return false;
		}
		bool bSawFact = false;
		TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
		TStrongObjectPtr<UQuestEditingStartObserver> SharedRemoval(NewObject<UQuestEditingStartObserver>());
		bool bRemovedSharedFact = false;
		SharedRemoval->FirstStart = [&] { bRemovedSharedFact = true; };
		Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(AliasLive, SharedRemoval.Get(),
			&UQuestEditingStartObserver::ObserveFactRemoved, FSignalRoutingDefaults::ExactOnly);
		Observer->FirstStart = [&]
		{
			bSawFact = true;
			if (Scenario == 2) USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Node);
			else if (bStopOnFact) USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Parent.Graph);
		};
		Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Live, Observer.Get(),
			&UQuestEditingStartObserver::ObserveFact, FSignalRoutingDefaults::ExactOnly);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Parent.Graph);
		TestTrue(TEXT("The canonical Live transition really reaches the external listener"), bSawFact);
		const int32 Expected = bStopOnFact ? 0 : 1;
		const int32 Shared = Expected + (bOtherLive ? 1 : 0);
		TestEqual(TEXT("The canonical perspective reflects the fate of the run"), Facts->GetFactValue(Live), Expected);
		TestEqual(TEXT("The shared perspective retains exactly the live placements"), Facts->GetFactValue(AliasLive), Shared);
		const UQuestObjective* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Node);
		TestEqual(TEXT("The objective of this exact placement agrees with its Live fact"), Objective && Objective->GetOwningStepTag() == Node, !bStopOnFact);
		FSimpleQuestSaveSnapshot Snapshot;
		TestTrue(TEXT("The snapshot contains the same shared count after reentrant delivery"),
			USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Snapshot) == EQuestSnapshotCaptureResult::Captured
			&& Snapshot.WorldFacts.FindRef(AliasLive) == Shared);
		if (bOtherLive)
		{
			TestTrue(TEXT("The other placement remains live and nobody observed a false removal"),
				Game.IsActive(*Other.Graph, TEXT("Placement.First")) && !bRemovedSharedFact);
			if (bStopOnFact)
			{
				USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Other.Graph);
				TestTrue(TEXT("Only ending the last placement removes the shared fact"), bRemovedSharedFact && Facts->GetFactValue(AliasLive) == 0);
			}
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestResetDuringBlock, "SimpleQuest.Runtime.ResetDuringBlock", QuestCompilePublicationTests::Flags)
void FQuestResetDuringBlock::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("Blueprint"), TEXT("GraphUtility"), TEXT("Ordinary")};
}

bool FQuestResetDuringBlock::RunTest(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto* First = StartFirst(*Fixture.Graph);
	if (!First) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;
	const bool bUseGraph = Scenario == TEXT("GraphUtility");
	const FGameplayTag Work = StepTag(*Fixture.Graph, bUseGraph ? TEXT("Second") : TEXT("First"));
	if (bUseGraph)
	{
		auto& Root = *Fixture.Graph->QuestlineEdGraph;
		TArray<UQuestlineNode_Step*> Steps;
		Root.GetNodesOfClass(Steps);
		auto* Block = AddNode<UQuestlineNode_SetBlocked>(Root);
		Block->SetTargetQuestTags(FGameplayTagContainer(Work));
		Block->bAlsoDeactivateTargets = true;
		if (!Wire(EntryOf(Root), TEXT("Entered"), Steps[1], TEXT("Activate"))
			|| !Wire(First, TEXT("Any Outcome"), Block, TEXT("Enter")) || !Compiler.Compile(Fixture.Graph)) return false;
	}
	const FQuestWorld Game;
	if (!Game.World) return false;
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
	auto* Old = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Work);
	if (!Old) return false;
	UQuestObjective* Replacement = nullptr;
	TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	Observer->FirstStart = [&]
	{
		if (Scenario == TEXT("Ordinary")) return;
		USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		Replacement = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Work);
	};
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Work, Observer.Get(),
		&UQuestEditingStartObserver::ObserveBlocked, FSignalRoutingDefaults::ExactOnly);
	if (bUseGraph)
	{
		if (!Complete(Game, *Fixture.Graph, TEXT("First"), FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")))) return false;
	}
	else USimpleQuestBlueprintLibrary::SetQuestBlocked(Game.World, Work, {}, true);
	const auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	if (Scenario == TEXT("Ordinary")) return TestTrue(TEXT("Without Reset, both phases affect the original work"),
		USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Work) == nullptr
		&& Facts->HasFact(FQuestTagComposer::ResolveStateFactTag(Work, EQuestStateLeaf::Blocked))
		&& Facts->HasFact(FQuestTagComposer::ResolveStateFactTag(Work, EQuestStateLeaf::Deactivated)));
	return TestTrue(TEXT("The replacement objective survives the older block-and-deactivate request"),
		Replacement && Replacement != Old && USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Work) == Replacement
		&& Facts->GetFactValue(FQuestTagComposer::ResolveStateFactTag(Work, EQuestStateLeaf::Live)) == 1
		&& !Facts->HasFact(FQuestTagComposer::ResolveStateFactTag(Work, EQuestStateLeaf::Blocked))
		&& !Facts->HasFact(FQuestTagComposer::ResolveStateFactTag(Work, EQuestStateLeaf::Deactivated)));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestUnblockKeepsItsSession, "SimpleQuest.Runtime.UnblockKeepsItsSession",
	QuestCompilePublicationTests::Flags)
bool FQuestUnblockKeepsItsSession::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	for (const bool bReset : {false, true})
	{
		QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
		Fixture.Graph->SetQuestlineID(UniqueName());
		FQuestlineGraphCompiler Compiler;
		if (!StartFirst(*Fixture.Graph) || !Compiler.Compile(Fixture.Graph)) return false;
		const FQuestWorld Game;
		if (!Game.World) return false;
		const FGameplayTag Work = StepTag(*Fixture.Graph, TEXT("First"));
		const FGameplayTag Blocked = FQuestTagComposer::ResolveStateFactTag(Work, EQuestStateLeaf::Blocked);
		const auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		USimpleQuestBlueprintLibrary::SetQuestBlocked(Game.World, Work);
		if (!TestTrue(TEXT("The original step is blocked"), Facts->HasFact(Blocked))) return false;

		bool bRemoved = false;
		bool bUnblocked = false;
		TStrongObjectPtr<UQuestEditingStartObserver> Removal(NewObject<UQuestEditingStartObserver>());
		TStrongObjectPtr<UQuestEditingStartObserver> Notice(NewObject<UQuestEditingStartObserver>());
		Removal->FirstStart = [&]
		{
			bRemoved = true;
			if (!bReset) return;
			USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
			USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
			USimpleQuestBlueprintLibrary::SetQuestBlocked(Game.World, Work);
		};
		Notice->FirstStart = [&] { bUnblocked = true; };
		Signals->SubscribeMessage(Blocked, Removal.Get(), &UQuestEditingStartObserver::ObserveFactRemoved,
			FSignalRoutingDefaults::ExactOnly);
		Signals->SubscribeMessage(Work, Notice.Get(), &UQuestEditingStartObserver::ObserveUnblocked,
			FSignalRoutingDefaults::ExactOnly);
		USimpleQuestBlueprintLibrary::ClearQuestBlocked(Game.World, Work);
		TestTrue(TEXT("The canonical Blocked removal ran the synchronous listener"), bRemoved);
		TestEqual(TEXT("The current fact represents the current run"), Facts->HasFact(Blocked), bReset);
		TestEqual(TEXT("Unblocked is emitted only for the run that owns the request"), bUnblocked, !bReset);
	}
	return !HasAnyErrors();
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestAliasedActivationsKeepTheirSession, "SimpleQuest.Runtime.AliasedActivationsKeepTheirSession",
	QuestCompilePublicationTests::Flags)
void FQuestAliasedActivationsKeepTheirSession::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("Ordinary"), TEXT("ResetFirstDelivery"), TEXT("EndFirstPlacement")};
}

bool FQuestAliasedActivationsKeepTheirSession::RunTest(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Child(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture A(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture B(*(TEXT("/Temp/") + UniqueName()));
	Child.Graph->SetQuestlineID(UniqueName());
	if (!StartFirst(*Child.Graph)) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Child.Graph)) return false;
	for (UQuestlineGraph* Parent : {A.Graph, B.Graph})
	{
		Parent->SetQuestlineID(UniqueName());
		auto& Root = *Parent->QuestlineEdGraph;
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(Root);
		Placement->NodeLabel = INVTEXT("Placement");
		Placement->LinkedGraph = Child.Graph;
		if (!Wire(EntryOf(Root), TEXT("Entered"), Placement, TEXT("Activate")) || !Compiler.Compile(Parent)) return false;
	}
	const FQuestWorld Game;
	if (!Game.World) return false;
	TStrongObjectPtr<UQuestEditingStartObserver> ListenerA(NewObject<UQuestEditingStartObserver>());
	TStrongObjectPtr<UQuestEditingStartObserver> ListenerB(NewObject<UQuestEditingStartObserver>());
	UQuestlineGraph* First = nullptr;
	const auto OnFirstDelivery = [&](UQuestlineGraph* Parent)
	{
		if (First) return;
		First = Parent;
		if (Scenario == TEXT("ResetFirstDelivery")) USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		if (Scenario == TEXT("EndFirstPlacement")) USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Parent);
	};
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	const auto TagA = StepTag(*A.Graph, TEXT("Placement.Second"));
	const auto TagB = StepTag(*B.Graph, TEXT("Placement.Second"));
	ListenerA->FirstStart = [&] { OnFirstDelivery(A.Graph); };
	ListenerB->FirstStart = [&] { OnFirstDelivery(B.Graph); };
	Signals->SubscribeMessage(TagA, ListenerA.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	Signals->SubscribeMessage(TagB, ListenerB.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, A.Graph);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, B.Graph);
	USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, StepTag(*Child.Graph, TEXT("Second")));
	const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	const auto IsExactObjectiveActive = [&](FGameplayTag Tag)
	{
		const UQuestObjective* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag);
		return Objective && Objective->GetOwningStepTag() == Tag;
	};
	if (Scenario == TEXT("ResetFirstDelivery"))
	{
		return TestTrue(TEXT("No old destination remains live or recorded after Reset"),
			First && ListenerA->Starts + ListenerB->Starts == 1 && State->GetEntryCount(TagA) == 0 && State->GetEntryCount(TagB) == 0
			&& !IsExactObjectiveActive(TagA) && !IsExactObjectiveActive(TagB));
	}
	const int32 ExpectedLive = Scenario == TEXT("Ordinary") ? 2 : 1;
	return TestTrue(TEXT("End of one root leaves delivery to the other accepted placement intact"),
		ListenerA->Starts == 1 && ListenerB->Starts == 1 && State->GetEntryCount(TagA) + State->GetEntryCount(TagB) >= ExpectedLive
		&& int32(IsExactObjectiveActive(TagA)) + int32(IsExactObjectiveActive(TagB)) == ExpectedLive);
}

class FQuestGiveSessionCases : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario, bool bReplay = false);
};

IMPLEMENT_CUSTOM_COMPLEX_AUTOMATION_TEST(FQuestGiveKeepsItsSession, FQuestGiveSessionCases, "SimpleQuest.Runtime.GiveKeepsItsSession",
	QuestCompilePublicationTests::Flags)
void FQuestGiveKeepsItsSession::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("Ordinary"), TEXT("ResetFromPendingRemoval"), TEXT("ResetBetweenPlacements"), TEXT("EndFirstPlacement"),
		TEXT("ReofferDuringDeactivation"), TEXT("Cancel"), TEXT("CancelOnActivated"), TEXT("CancelOtherPlacement")};
}

bool FQuestGiveKeepsItsSession::RunTest(const FString& Scenario)
{
	const bool bDefault = RunVariant(Scenario);
	if (Scenario != TEXT("EndFirstPlacement")) return bDefault;
	return RunVariant(Scenario, true) && bDefault;
}

bool FQuestGiveSessionCases::RunVariant(const FString& Scenario, bool bReplay)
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
			if (bReplay) SetReplay(*Parent, true);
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
	if (Scenario != TEXT("EndFirstPlacement") || !First) return !HasAnyErrors();

	using API = USimpleQuestBlueprintLibrary;
	auto Live = [](FGameplayTag Tag) { return FQuestTagComposer::ResolveStateFactTag(Tag, EQuestStateLeaf::Live); };
	auto CheckRun = [&](UQuestlineGraph* Graph, int32 Active, const TCHAR* Phase)
	{
		for (const auto Tag : {Graph->GetIdentityTag(), StepTag(*Graph, TEXT("Placement")), StepTag(*Graph, TEXT("Placement.First"))})
		{
			const FString Label = FString::Printf(TEXT("%s / %s"), Phase, *Tag.ToString());
			TestEqual(Label + TEXT(" in world"), WorldState->GetFactValue(Live(Tag)), Active);
			TestEqual(Label + TEXT(" in snapshot"), Snapshot.WorldFacts.FindRef(Live(Tag)), Active);
		}
	};
	UQuestlineGraph* Other = First == A.Graph ? B.Graph : A.Graph;
	CheckRun(First, 0, TEXT("Stopped during give"));
	CheckRun(Other, 1, TEXT("Independent placement"));
	if (!bReplay) return !HasAnyErrors();

	auto Capture = [&]()
	{
		return TestEqual(TEXT("Capture after transition"), API::TryCaptureQuestState(Game.World, Snapshot),
			EQuestSnapshotCaptureResult::Captured);
	};
	auto Restore = [&](const FSimpleQuestSaveSnapshot& Saved)
	{
		API::ResetQuestState(Game.World);
		if (!TestTrue(TEXT("Apply snapshot"), API::TryApplyQuestSnapshot(Game.World, Saved, false))) return false;
		API::RestoreQuestGraphs(Game.World);
		FString Failure;
		return TestTrue(TEXT("Restore completed"), API::IsQuestRestoreComplete(Game.World, Failure)) && Capture();
	};
	const FSimpleQuestSaveSnapshot Original = Snapshot;
	if (!Restore(Original)) return false;
	CheckRun(First, 0, TEXT("Restored stopped run"));
	CheckRun(Other, 1, TEXT("Restored other run"));

	// Older snapshots could retain this derived contribution on both the wrapper and its linked identity.
	FSimpleQuestSaveSnapshot Stale = Original;
	const auto Shared = Live(Child.Graph->GetIdentityTag());
	Stale.WorldFacts.Add(Live(StepTag(*First, TEXT("Placement"))), 1);
	Stale.WorldFacts.Add(Shared, 2);
	if (!Restore(Stale)) return false;
	CheckRun(First, 0, TEXT("Recovered stopped run"));
	CheckRun(Other, 1, TEXT("Recovered other run"));
	TestEqual(TEXT("Only the surviving placement contributes to the shared identity"), WorldState->GetFactValue(Shared), 1);

	// A second give by the shared name is only possible once the other copy has stopped.
	API::EndQuestlineRun(Game.World, Other);
	TestEqual(TEXT("Shared identity released"), WorldState->GetFactValue(Shared), 0);
	API::StartQuestline(Game.World, First);
	const auto Step = StepTag(*First, TEXT("Placement.First"));
	TestTrue(TEXT("Replay offers the step again"), WorldState->HasFact(FQuestTagComposer::ResolveStateFactTag(Step, EQuestStateLeaf::PendingGiver)));
	API::GiveQuest(Game.World, Offered, Params);
	if (!Capture()) return false;
	CheckRun(First, 1, TEXT("Replay owns one contribution"));
	CheckRun(Other, 0, TEXT("Sibling stays stopped"));
	TestEqual(TEXT("One accepted entry after replay"), QuestState->GetEntryCount(Step), 1);
	API::EndQuestlineRun(Game.World, First);
	if (!Capture()) return false;
	CheckRun(First, 0, TEXT("Replay stopped normally"));
	TestEqual(TEXT("No orphaned shared contribution"), Snapshot.WorldFacts.FindRef(Shared), 0);
	TestTrue(TEXT("Stopping preserves history"), WorldState->HasFact(FQuestTagComposer::ResolveStateFactTag(First->GetIdentityTag(), EQuestStateLeaf::Started)));
	return !HasAnyErrors();
}



IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestSnapshotReplacementTest, "SimpleQuest.Save.Restore.ReplacedFromActivation",
	QuestCompilePublicationTests::Flags)
bool FQuestSnapshotReplacementTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Setup;
	if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
	auto& Source = Setup.Source;
	const FQuestWorld Game;
	const auto Live = [&] { return Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(
		Game.World, StepTag(*Source.Graph, TEXT("First")))); };
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
	if (!Live() || !TestEqual(TEXT("Three interactions are required"), Live()->GetMaxElements(), 3)) return false;
	Live()->SetCurrentElements(1);
	const auto One = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
	Live()->SetCurrentElements(2);
	const auto Two = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
	const auto HasProgress = [](const FSimpleQuestSaveSnapshot& Snapshot, int32 Value)
	{
		return Snapshot.ObjectiveStates.Num() == 1 && Snapshot.ObjectiveStates.CreateConstIterator().Value().CurrentElements == Value;
	};
	if (!TestTrue(TEXT("Both input snapshots have saved progress for the same placement"),
		HasProgress(One, 1) && HasProgress(Two, 2) && Two.ObjectiveStates.Contains(One.ObjectiveStates.CreateConstIterator().Key()))) return false;
	bool bReplaced = false;
	UQuestEditingObjectiveProbe::OnNextRestore = [&]
	{
		bReplaced = USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Game.World, Two);
	};
	ON_SCOPE_EXIT { UQuestEditingObjectiveProbe::OnNextRestore = nullptr; };
	USimpleQuestBlueprintLibrary::RestoreQuestState(Game.World, One);
	if (!TestTrue(TEXT("A second snapshot was accepted from the first restore"), bReplaced)) return false;
	USimpleQuestBlueprintLibrary::RestoreQuestGraphs(Game.World);
	if (!TestNotNull(TEXT("The second objective was rebuilt"), Live())) return false;
	TestEqual(TEXT("The second snapshot owns its progress"), Live()->GetCurrentElements(), 2);
	FSimpleQuestSaveSnapshot Out;
	TestEqual(TEXT("The complete replacement is writable"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Out),
		EQuestSnapshotCaptureResult::Captured);
	if (!TestTrue(TEXT("The next save still contains two interactions"), HasProgress(Out, 2))) return false;

	// Same session and graph, different activation. An old checkpoint cannot leak into a new objective.
	TWeakObjectPtr<UQuestObjective> Replaced;
	UQuestEditingObjectiveProbe::OnNextRestore = [&]
	{
		const auto Tag = StepTag(*Source.Graph, TEXT("First"));
		Replaced = Live();
		USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Tag);
		USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, Tag);
	};
	USimpleQuestBlueprintLibrary::RestoreQuestState(Game.World, Two);
	if (!TestTrue(TEXT("The callback restarted the same step"), Live() && Replaced.IsValid() && Live() != Replaced.Get())) return false;
	return TestEqual(TEXT("The new activation starts with its own count"), Live()->GetCurrentElements(), 0);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRestoreObligationsTest, "SimpleQuest.Save.Restore.RequiredData",
	QuestCompilePublicationTests::Flags)
bool FQuestRestoreObligationsTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Setup;
	if (!Setup.Build()) return false;
	auto& Source = Setup.Source;
	const FQuestWorld Game;
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
	const FGameplayTag Tag = StepTag(*Source.Graph, TEXT("First"));
	const auto Saved = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
	FSimpleQuestSaveSnapshot Partial;
	// A real, loadable package with the wrong class cannot supply a questline.
	const FSoftObjectPath Unavailable(UObject::StaticClass());
	const FScopedCVar<int32> ImmediateCompletion(TEXT("s.StreamableDelegateDelayFrames"), 0);
	auto Mixed = Saved;
	Mixed.ActiveGraphs.Add(Unavailable);
	AddExpectedMessagePlain(TEXT("could not load graph '/Script/CoreUObject.Object'"), EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("Could not restore questline '/Script/CoreUObject.Object'"), EAutomationExpectedMessageFlags::Contains, 1);
	USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(Game.World, Mixed);
	USimpleQuestBlueprintLibrary::RestoreQuestline(Game.World, TSoftObjectPtr<UQuestlineGraph>(Unavailable));
	FlushAsyncLoading();
	TestEqual(TEXT("The missing manual root blocks writes"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Unavailable);
	USimpleQuestBlueprintLibrary::RestoreQuestGraphs(Game.World);
	TestTrue(TEXT("The other root did load"), Game.IsActive(*Source.Graph, TEXT("First")));
	TestEqual(TEXT("A successful batch cannot forgive the failed root"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Unavailable);

	USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(Game.World, Mixed);
	TestEqual(TEXT("An outstanding batch is busy"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial),
		EQuestSnapshotCaptureResult::Busy);
	USimpleQuestBlueprintLibrary::RestoreQuestGraphs(Game.World);
	FlushAsyncLoading();
	USimpleQuestBlueprintLibrary::RestoreQuestline(Game.World, Source.Graph);
	TestEqual(TEXT("A successful manual retry cannot forgive another failed root"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Unavailable);

	// Remove the dependency after compilation, as on a machine without the objective's package.
	auto* Published = Source.Graph->GetCompiledNodes().FindRef(Tag.GetTagName()).Get();
	if (!TestNotNull(TEXT("The saved step is still in the graph"), Published)) return false;
	auto* Type = FindFProperty<FSoftClassProperty>(Published->GetClass(), TEXT("QuestObjective"));
	if (!Type) return false;
	auto& Objective = *Type->ContainerPtrToValuePtr<TSoftClassPtr<UQuestObjective>>(Published);
	const auto ValidClass = Objective;
	Objective.Reset();
	AddExpectedMessagePlain(FString::Printf(TEXT("Cannot restore live objective '%s'"), *Tag.ToString()), EAutomationExpectedMessageFlags::Contains, 1);
	USimpleQuestBlueprintLibrary::RestoreQuestState(Game.World, Saved);
	TestFalse(TEXT("The missing class left the objective unavailable"), Game.IsActive(*Source.Graph, TEXT("First")));
	FCountingGraph Unrelated;
	if (!Unrelated.Build()) return false;
	TestNull(TEXT("Failed restoration blocks gameplay from another graph"), Unrelated.Start(Game));
	TestEqual(TEXT("A missing live objective blocks capture"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Unavailable);
	Objective = ValidClass;
	USimpleQuestBlueprintLibrary::RestoreQuestState(Game.World, Saved);
	TestTrue(TEXT("A fresh restore recovers the objective"), Game.IsActive(*Source.Graph, TEXT("First")));
	return TestEqual(TEXT("A fresh successful restore permits saving"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Captured);
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestTriggerSessionTest, "SimpleQuest.Runtime.Trigger.SessionBoundary",
	QuestCompilePublicationTests::Flags)
void FQuestTriggerSessionTest::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("Complete"), TEXT("ResetOnEnd"), TEXT("ResetOnTrigger"), TEXT("ResetOnProgress")};
}
bool FQuestTriggerSessionTest::RunTest(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Setup;
	if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
	auto& Source = Setup.Source;
	const FQuestWorld Game;
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
	const auto Tag = StepTag(*Source.Graph, TEXT("First"));
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	const TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	// Signal dispatch deduplicates by listener and handler. Observe each message independently.
	const TStrongObjectPtr<UQuestEditingStartObserver> Deactivations(NewObject<UQuestEditingStartObserver>());
	const auto Count = &UQuestEditingStartObserver::CountFeedback;
	bool bReset = false;
	const auto Reset = [&] { bReset = true; USimpleQuestBlueprintLibrary::ResetQuestState(Game.World); };
	if (Scenario == TEXT("ResetOnProgress"))
	{
		const TStrongObjectPtr<UQuestEditingProgressObserver> Progress(NewObject<UQuestEditingProgressObserver>());
		Signals->SubscribeRawMessage<FQuestTriggerResponseEvent>(Tag, Observer.Get(), Count);
		Signals->SubscribeMessage(Tag, Progress.Get(), &UQuestEditingProgressObserver::Observe, FSignalRoutingDefaults::ExactOnly);
		auto* Probe = Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag));
		if (!Probe) return false;
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Previous(Probe);
		Progress->Watch(*Probe);
		// An observer of the old activation cannot resolve a new one under the same tag.
		const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
		int32 DirectWrites = 0;
		Progress->OnDirect = [&]
		{
			USimpleQuestBlueprintLibrary::ResolveQuest(Game.World, Tag, Solved);
			if (auto* Replacement = Setup.Get(Game); Replacement && Replacement != Probe)
			{
				Replacement->SetCurrentElements(++DirectWrites);
			}
		};
		Progress->OnProgress = [&] { Reset(); USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph); };
		Probe->SetCurrentElements(1);
		Progress->OnProgress = nullptr;
		TestEqual(TEXT("The original progress reaches its direct observer across Reset"), Progress->DirectProgress, 1);
		auto* Current = Setup.Get(Game);
		if (!TestTrue(TEXT("New activation owns a distinct objective"), Previous->IsReleased() && Current && Current != Probe)) return false;
		TStrongObjectPtr<UQuestEditingProgressObserver> Next(NewObject<UQuestEditingProgressObserver>());
		Next->Watch(*Current);
		Signals->SubscribeRawMessage<FQuestTriggerDeactivatedEvent>(Tag, Deactivations.Get(), Count);
		Previous->PublishObservations(Solved);
		Progress->OnDirect = nullptr;
		TestEqual(TEXT("Both old progress callbacks attempted a direct write to the replacement"), DirectWrites, 2);
		TestEqual(TEXT("Direct progress delivered once per report"), Progress->DirectProgress, 2);
		TestEqual(TEXT("Direct refusal"), Progress->Refusals, 1);
		TestEqual(TEXT("Direct deactivation"), Progress->Deactivations, 1);
		TestEqual(TEXT("Direct satisfaction"), Progress->Satisfied, 1);
		TestEqual(TEXT("No message on the replacement"), Next->DirectProgress + Next->Refusals + Next->Deactivations + Next->Satisfied, 0);
		TestEqual(TEXT("Only live progress reaches the manager"), Progress->Reports, 1);
		TestTrue(TEXT("The replacement stays at its starting count"), Setup.Get(Game) == Current && Current->GetCurrentElements() == 0);
		TestEqual(TEXT("No new outcome"), Game.Instance->GetSubsystem<UQuestStateSubsystem>()->GetResolutionCount(Tag), 0);
	}
	else if (Scenario == TEXT("ResetOnTrigger"))
	{
		const auto Second = StepTag(*Source.Graph, TEXT("Second"));
		USimpleQuestBlueprintLibrary::SetQuestBlocked(Game.World, Second, FQuestEventPayload{}, true);
		Signals->SubscribeRawMessage<FQuestProgressRefusedEvent>(Second, Observer.Get(), Count);
		auto* Probe = Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag));
		if (!Probe) return false;
		FGameplayTagContainer Both(Tag);
		Both.AddTag(Second);
		auto* Trigger = SpawnTrigger(*Game.World, Both);
		Trigger->SendTriggerEvent();
		if (!TestEqual(TEXT("A control fire reports the second step's blocker"), Observer->TriggerFeedback, 1)) return false;
		Observer->TriggerFeedback = 0;
		Probe->OnTriggered = Reset;
		Trigger->SendTriggerEvent();
	}
	else
	{
		Signals->SubscribeRawMessage<FQuestTriggerResponseEvent>(Tag, Observer.Get(), Count);
		Signals->SubscribeRawMessage<FQuestTriggerDeactivatedEvent>(Tag, Deactivations.Get(), Count);
		Signals->SubscribeMessage(Tag, Observer.Get(), &UQuestEditingStartObserver::ObserveEnded, FSignalRoutingDefaults::ExactOnly);
		if (Scenario == TEXT("ResetOnEnd")) Observer->FirstStart = Reset;
		if (!Complete(Game, *Source.Graph, TEXT("First"), FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")))) return false;
	}
	const bool bControl = Scenario == TEXT("Complete");
	return TestEqual(TEXT("The callback actually replaced the session"), bReset, !bControl)
		&& TestEqual(TEXT("Only the original session may receive follow-up feedback"), Observer->TriggerFeedback, bControl ? 1 : 0)
		&& TestEqual(TEXT("Only the original session may receive deactivation"), Deactivations->TriggerFeedback, bControl ? 1 : 0);
}

// HQ-TX. A temporary copy of A must never repair an authored B -> C edge.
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPlacementResume, "SimpleQuest.Save.Schema.PlacementResume", QuestCompilePublicationTests::Flags)
bool FQuestPlacementResume::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FPlacementGraphs Layout;
	if (!Layout.Build(true)) return false;
	auto& [Child,Left,Right] = Layout;
	const auto First = StepTag(*Child.Graph, TEXT("First"));
	const auto Second = StepTag(*Child.Graph, TEXT("Second"));
	const auto Outcome = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Type = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveGame"));
	const auto* Field = Type ? FindFProperty<FStructProperty>(Type, TEXT("Snapshot")) : nullptr;
	if (!Field || Field->Struct != FSimpleQuestSaveSnapshot::StaticStruct()) return false;
	for (int Mode : {0,1,2})
	{
		const FQuestWorld Game;
		const auto Parents = [&]
		{
			API::StartQuestline(Game.World, Left.Graph);
			API::StartQuestline(Game.World, Right.Graph);
		};
		if (Mode == 2) Parents();
		API::StartQuestline(Game.World, Child.Graph);
		auto* Original = API::GetActiveObjectiveForTag(Game.World, First);
		if (!TestTrue(TEXT("Completion targets the standalone step"), Original && Original->GetOwningStepTag() == First)) continue;
		if (Mode == 1) Parents();
		const auto Before = API::CaptureQuestState(Game.World);
		if (!TestTrue(TEXT("Standalone starts"), CompleteInstance(Original, Outcome))) continue;
		const auto Check = [&](const FQuestWorld& Session, FSimpleQuestSaveSnapshot& Data)
		{
			if (!TestEqual(TEXT("Strict placement snapshot"), API::TryCaptureWithoutAdvancing(Session.World, Data), EQuestSnapshotCaptureResult::Captured)) return false;
			TestEqual(TEXT("No phantom step"), Data.RequiredPlacements.Num(), Mode ? 3 : 1);
			for (UQuestlineGraph* Graph : {Child.Graph,Left.Graph,Right.Graph})
			{
				if (!Mode && Graph != Child.Graph) continue;
				const auto Route = Graph == Child.Graph ? Second : StepTag(*Graph, TEXT("Placement.First"));
				auto* Node = Graph->GetCompiledNodes().FindRef(Route.GetTagName()).Get();
				bool Found = false;
				for (const auto& Pair : Data.RequiredPlacements)
				{
					const auto& Work = Pair.Value;
					Found |= Node && Work.bLive && Work.Root == FSoftObjectPath(Graph) && Work.Route == Route.GetTagName() && Work.Placement == Node->GetQuestGuid();
				}
				TestTrue(FString(TEXT("Correct owner of ")) + Route.ToString(), Found);
				auto* Objective = API::GetActiveObjectiveForTag(Session.World, Route);
				TestTrue(TEXT("The expected objective has that contextual tag"), Objective && Objective->GetOwningStepTag() == Route);
			}
			return true;
		};
		auto* Save = UGameplayStatics::CreateSaveGameObject(Type);
		auto& Data = *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Save);
		TArray<uint8> Bytes;
		if (!Check(Game, Data) || !UGameplayStatics::SaveGameToMemory(Save, Bytes)) return false;
		auto* Loaded = UGameplayStatics::LoadGameFromMemory(Bytes);
		if (!Loaded || !Loaded->IsA(Type)) return false;
		const FQuestWorld Next;
		if (!RestoreChecked(*this, Next.World, *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Loaded))) continue;
		FSimpleQuestSaveSnapshot Recaptured;
		if (!Check(Next, Recaptured) || !Mode) continue;
		API::EndQuestlineRun(Next.World, Child.Graph);
		const auto Local = StepTag(*Left.Graph, TEXT("Placement.First"));
		auto* A = Cast<UQuestEditingObjectiveProbe>(API::GetActiveObjectiveForTag(Next.World, Local));
		auto* B = Cast<UQuestEditingObjectiveProbe>(API::GetActiveObjectiveForTag(Next.World, StepTag(*Right.Graph, TEXT("Placement.First"))));
		if (!TestTrue(TEXT("Linked waits survive"), A && B && A != B)) continue;
		SpawnTrigger(*Next.World, FGameplayTagContainer(Local))->SendTriggerEvent();
		TestTrue(TEXT("Only addressed sibling advances"), A->Triggers == 1 && B->Triggers == 0);
		if (Mode == 1)
		{
			for (const auto& Entry : Before.RequiredPlacements)
				if (Entry.Value.Route == First.GetTagName()) Data.RequiredPlacements.Add(Entry.Key, Entry.Value);
			TArray<uint8> Inconsistent;
			if (!UGameplayStatics::SaveGameToMemory(Save, Inconsistent)) return false;
			const auto Untouched = Inconsistent;
			auto* OldArchive = UGameplayStatics::LoadGameFromMemory(Inconsistent);
			if (!OldArchive || !OldArchive->IsA(Type)) return false;
			const FQuestWorld Conflict;
			API::RestoreQuestState(Conflict.World, *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(OldArchive));
			TestTrue(TEXT("Rejected archive intact"), Untouched == Inconsistent);
			FString Reason;
			TestFalse(TEXT("Three claims on two contributions are ambiguous"), API::IsQuestRestoreComplete(Conflict.World, Reason));
			TestTrue(TEXT("Conflict identifies placement and root"), Reason.Contains(TEXT("placement")) && Reason.Contains(TEXT("/Temp/")));
			TestTrue(TEXT("Cannot overwrite failed slot"), API::TryCaptureWithoutAdvancing(Conflict.World, Recaptured) != EQuestSnapshotCaptureResult::Captured);
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestTriggerPlacementTest, "SimpleQuest.Runtime.Trigger.PlacementIdentity",
	QuestCompilePublicationTests::Flags)
bool FQuestTriggerPlacementTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FPlacementGraphs Layout;
	if (!Layout.Build(false)) return false;
	auto& [Child,Left,Right] = Layout;
	const FQuestWorld Game;
	const auto Alias = StepTag(*Child.Graph, TEXT("First"));
	const auto Local = StepTag(*Left.Graph, TEXT("Placement.First"));
	auto Probe = [&](UQuestlineGraph* Graph)
	{
		return Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(
			Game.World, StepTag(*Graph, TEXT("Placement.First"))));
	};
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Left.Graph);
	if (!TestNotNull(TEXT("The first placement is live"), Probe(Left.Graph))) return false;
	FGameplayTagContainer Watched;
	Watched.AddTag(Alias);
	Watched.AddTag(Local);
	auto* Trigger = SpawnTrigger(*Game.World, Watched);
	Trigger->SendTriggerEvent();
	TestEqual(TEXT("Two names of one step count once"), Probe(Left.Graph)->Triggers, 1);
	Trigger->RemoveTagsFromTrigger(FGameplayTagContainer(Local));
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Right.Graph);
	if (!TestNotNull(TEXT("The second placement is live"), Probe(Right.Graph))) return false;
	// A watched tag and the global class route must agree on the same two live placements.
	const auto CheckBoth = [&](const TCHAR* Route, auto&& Fire)
	{
		Probe(Left.Graph)->Triggers = Probe(Right.Graph)->Triggers = 0;
		Fire();
		for (auto* Graph : {Left.Graph, Right.Graph})
		{
			const auto* Recipient = Probe(Graph);
			TestEqual(FString::Printf(TEXT("%s reaches %s once"), Route, *Graph->GetPathName()),
				Recipient ? Recipient->Triggers : -1, 1);
		}
	};
	CheckBoth(TEXT("Shared name"), [&] { Trigger->SendTriggerEvent(); });
	CheckBoth(TEXT("Class filter"), [&]
	{
		Game.Instance->GetSubsystem<USignalSubsystem>()->PublishMessage(
			FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.QuestTrigger")), FQuestTriggerFiredEvent(Trigger->GetOwner()));
	});
	// Start the standalone child before its name is also registered as an alias of both placements.
	// HQ-IDENTITY. Reset one contributor while its sibling still owns the same outcome.
	const auto Outcome = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const auto Sibling = StepTag(*Right.Graph, TEXT("Placement.First"));
	auto HasPath = [&](FGameplayTag Tag) { return Game.Instance->GetSubsystem<UWorldStateSubsystem>()->HasFact(
		FQuestTagComposer::ResolvePathFactTag(Tag, Outcome.GetTagName())); };
	if (!CompleteInstance(Probe(Left.Graph), Outcome) || !CompleteInstance(Probe(Right.Graph), Outcome)) return false;
	if (!TestTrue(TEXT("Both placements contributed"), HasPath(Local) && HasPath(Sibling) && HasPath(Alias))) return false;
	USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, Local);
	TestTrue(TEXT("Only the restarted placement drops its path"), !HasPath(Local) && HasPath(Sibling) && HasPath(Alias));

	USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Child.Graph);
	auto* Standalone = Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Alias));
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Left.Graph);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Right.Graph);
	if (!TestTrue(TEXT("The child is also running independently"), Standalone && Probe(Left.Graph) && Probe(Right.Graph)
		&& Standalone != Probe(Left.Graph)
		&& Standalone != Probe(Right.Graph))) return false;
	auto* LocalOnly = SpawnTrigger(*Game.World, FGameplayTagContainer(Local));
	Probe(Left.Graph)->Triggers = Probe(Right.Graph)->Triggers = Standalone->Triggers = 0;
	LocalOnly->SendTriggerEvent();
	TestEqual(TEXT("The requested placement alone is selected"), Probe(Left.Graph)->Triggers, 1);
	TestEqual(TEXT("A sibling is not selected by an alias used for notification"), Probe(Right.Graph)->Triggers, 0);
	TestEqual(TEXT("A notification alias cannot target a standalone graph"), Standalone->Triggers, 0);
	return true;
}

// HQ-OWNER. Same placement, different activation, with a global class trigger.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompletionOwner, "SimpleQuest.Runtime.Trigger.RestartOnResolution", QuestCompilePublicationTests::Flags)
bool FQuestCompletionOwner::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Setup;
	if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
	auto& Graph = *Setup.Source.Graph;
	TArray<UQuestlineNode_Step*> Steps;
	Graph.QuestlineEdGraph->GetNodesOfClass(Steps);
	Steps[0]->TargetClasses.Add(TSoftClassPtr<AActor>(AActor::StaticClass()));
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(&Graph)) return false;
	const FQuestWorld Game;
	auto* Old = Setup.Start(Game);
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	Observer->FirstStart = [&] { USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, Setup.Tag); };
	Signals->SubscribeMessage(Setup.Tag, Observer.Get(), &UQuestEditingStartObserver::ObserveResolution, FSignalRoutingDefaults::ExactOnly);
	if (!CompleteInstance(Old, FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")))) return false;
	auto* Next = Cast<UQuestEditingObjectiveProbe>(Setup.Get(Game));
	if (!TestTrue(TEXT("Callback restarted the same placement"), Next && Next != Old)) return false;
	Signals->PublishMessage(FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.QuestTrigger")),
		FQuestTriggerFiredEvent(Game.World->SpawnActor<AActor>()));
	return TestEqual(TEXT("The replacement still receives the class event once"), Next->Triggers, 1);
}

// HQ-OWNER. Removing both facts makes the assertion independent of TMap iteration order.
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

// HQ-PHASE. An extension can change the world without replacing the game instance.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCleanupOwnership, "SimpleQuest.Runtime.Trigger.CleanupOwnership", QuestCompilePublicationTests::Flags)
bool FQuestCleanupOwnership::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Setup;
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto& Graph = *Setup.Source.Graph;
	SetReplay(Graph,true);
	auto* First = StartFirst(Graph);
	if (!First) return false;
	First->ObjectiveClass = UQuestEditingObjectiveProbe::StaticClass();
	AssignMissingPlacementIds(Graph);
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Graph.QuestlineEdGraph);
	Exit->OutcomeTag = Solved;
	const FGuid Reward = AddXP(Graph,Solved,5);
	Graph.SetQuestlineID(UniqueName());
	FQuestlineGraphCompiler Compiler;
	if (!Wire(First,TEXT("Any Outcome"),Exit,TEXT("Outcome")) || !Compiler.Compile(&Graph)) return false;
	Setup.Tag = StepTag(Graph,TEXT("First"));
	enum class EChange { None, Reset, Load, Restart };
	for (const bool External : {false, true})
	for (const auto Change : {EChange::None, EChange::Reset, EChange::Load, EChange::Restart})
	{
		const FQuestWorld Game;
		auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		const auto Empty = API::CaptureQuestState(Game.World);
		TStrongObjectPtr<UQuestCompileRewardObserver> XP(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game,*XP,Reward);
		auto* Old = Setup.Start(Game);
		if (!Old) return false;
		bool Entered = false;
		auto Handle = State->OnAnyRegistryChanged.AddLambda([&]
		{
			if (Entered) return;
			Entered = true;
			TestEqual(TEXT("Cleanup runs before publication"), State->GetResolutionCount(Setup.Tag), 0);
			if (Change == EChange::Reset) API::ResetQuestState(Game.World);
			if (Change == EChange::Load) API::RestoreQuestState(Game.World, Empty);
			if (Change == EChange::Restart)
			{
				API::EndQuestlineRun(Game.World, Setup.Source.Graph);
				Setup.Start(Game);
			}
		});
		if (External) API::ResolveQuest(Game.World, Setup.Tag, Solved);
		else CompleteInstance(Old, Solved);
		State->OnAnyRegistryChanged.Remove(Handle);
		TestTrue(TEXT("Intercepted cleanup"), Entered);
		const auto Done = FQuestTagComposer::ResolveStateFactTag(Setup.Tag,EQuestStateLeaf::Completed);
		TestEqual(TEXT("Only the uninterrupted step writes Completed"),Game.Instance->GetSubsystem<UWorldStateSubsystem>()->HasFact(Done), Change == EChange::None);
		TestEqual(TEXT("One graph exit reward, none on external resolution or interruption"), XP->Grants, Change == EChange::None && !External ? 1 : 0);
		TestEqual(TEXT("Only the uninterrupted operation may resolve"), State->GetResolutionCount(Setup.Tag), Change == EChange::None ? 1 : 0);
		if (Change == EChange::Restart)
		{
			auto* Replacement = Cast<UQuestEditingObjectiveProbe>(Setup.Get(Game));
			if (!TestTrue(TEXT("A new activation survives"), Replacement && Replacement != Old)) continue;
			SpawnTrigger(*Game.World, FGameplayTagContainer(Setup.Tag))->SendTriggerEvent();
			TestEqual(TEXT("New activation receives one event"), Replacement->Triggers, 1);
		}
	}
	return !HasAnyErrors();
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

namespace QuestCompilePublicationTests
{
struct FQuestWatch
{
	TStrongObjectPtr<UQuestEditingStartObserver> Events{NewObject<UQuestEditingStartObserver>()};
	UQuestObserverComponent* Observer;
	FQuestWatch(const FQuestWorld& Game, const FGameplayTagContainer& Tags, bool Cancel = false)
	{
		AActor* Owner = Game.World->SpawnActor<AActor>();
		Observer = NewObject<UQuestObserverComponent>(Owner);
		for (auto Tag : Tags) Observer->AddObservedTag(Tag, {});
		Observer->OnQuestStarted.AddDynamic(Events.Get(), &UQuestEditingStartObserver::OnObservedStart);
		if (Cancel) Events->FirstStart = [this, Tags] { for (auto Tag : Tags) Observer->RemoveObservedTag(Tag); };
		Owner->AddInstanceComponent(Observer);
		Observer->RegisterComponent();
		if (!Observer->HasBeenInitialized()) static_cast<UActorComponent*>(Observer)->InitializeComponent();
		if (!Owner->HasActorBegunPlay()) Owner->DispatchBeginPlay();
		Game.World->GetTimerManager().Tick(0.01f);
	}
	const FGameplayTagContainer& Active() const
	{
		return *FindFProperty<FStructProperty>(Observer->GetClass(), TEXT("ActiveQuestTags"))->ContainerPtrToValuePtr<FGameplayTagContainer>(Observer);
	}
};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObservationReplay, "SimpleQuest.Observer.RemoveDuringRegistration", QuestCompilePublicationTests::Flags)
bool FQuestObservationReplay::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph A, B;
	if (!A.Build() || !B.Build()) return false;
	FGameplayTagContainer Tags(A.Tag);
	Tags.AddTag(B.Tag);
	for (const bool Cancel : {false, true})
	{
		const FQuestWorld Game;
		if (!A.Start(Game) || !B.Start(Game)) return false;
		FQuestWatch Watch(Game, Tags, Cancel);
		TestEqual(TEXT("Initial subscriptions still requested"), Watch.Events->Starts, Cancel ? 1 : 2);
		USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		if (!A.Start(Game) || !B.Start(Game)) return false;
		TestEqual(TEXT("Removal survives registration"), Watch.Events->Starts, Cancel ? 1 : 4);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObserverProjection, "SimpleQuest.Observer.RestoreProjection", QuestCompilePublicationTests::Flags)
bool FQuestObserverProjection::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A,B,C;
	if (!A.Build() || !B.Build() || !C.Build()) return false;
	FGameplayTagContainer Tags(A.Tag);
	Tags.AddTag(B.Tag);
	Tags.AddTag(C.Tag);
	const FQuestWorld Source;
	const auto Empty = API::CaptureQuestState(Source.World);
	if (!C.Start(Source)) return false;
	const auto Other = API::CaptureQuestState(Source.World);
	for (const auto* Snapshot : {&Empty, &Other})
	{
		const FQuestWorld Game, Fresh;
		auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		FQuestWatch Watch(Game, Tags), Control(Fresh, Tags);
		if (!A.Start(Game) || !B.Start(Game)) return false;
		API::ActivateQuest(Game.World, A.Tag, {}, false);
		auto Invalid = *Snapshot;
		++Invalid.Version;
		TestFalse(TEXT("Unsupported version is refused"), API::TryApplyQuestSnapshot(Game.World, Invalid));
		TestTrue(TEXT("Old projection and refusal history intact"), Watch.Active().Num() == 2 && !State->GetRefusalHistory(A.Tag).IsEmpty());
		if (!RestoreChecked(*this, Game.World, *Snapshot) || !RestoreChecked(*this, Fresh.World, *Snapshot)) return false;
		const auto Expected = Snapshot == &Other ? FGameplayTagContainer(C.Tag) : FGameplayTagContainer();
		TestTrue(TEXT("Existing observer matches slot"), Watch.Active() == Expected);
		TestTrue(TEXT("Fresh observer matches slot"), Control.Active() == Expected);
		TestTrue(TEXT("Refusal history belongs to old session"), State->GetRefusalHistory(A.Tag).IsEmpty());
		TestEqual(TEXT("No synthetic start on restore"), Watch.Events->Starts, 2);
		TestEqual(TEXT("No replay to fresh observer"), Control.Events->Starts, 0);
		API::ResetQuestState(Game.World);
		TestTrue(TEXT("Reset removes all active tags"), Watch.Active().IsEmpty());
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCaptureMutation, "SimpleQuest.Save.Schema.MutationDuringCapture", QuestCompilePublicationTests::Flags)
bool FQuestCaptureMutation::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Setup;
	if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
	const FQuestWorld Game;
	auto* Objective = Cast<UQuestEditingObjectiveProbe>(Setup.Start(Game));
	if (!Objective) return false;
	Objective->SetCurrentElements(1);
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	const auto Fact = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	Objective->OnCapture = [=] { Facts->AddFact(Fact); };
	FSimpleQuestSaveSnapshot Data;
	auto Capture = [&] { return USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Data); };
	TestTrue(TEXT("A mutation invalidates the candidate"), Capture() != EQuestSnapshotCaptureResult::Captured);
	TestTrue(TEXT("Refused snapshot cannot be written"), Facts->HasFact(Fact) && Data.Version == FSimpleQuestSaveSnapshot::InvalidVersion);
	if (!TestTrue(TEXT("A retry captures the coherent state"), Capture() == EQuestSnapshotCaptureResult::Captured && Data.WorldFacts.Contains(Fact))) return false;
	// T09. Same live objective, same counters, different author policy.
	TestTrue(TEXT("Counters require progress by default"), Objective->GetProgressPolicy() == EQuestProgressPolicy::Required);
	Objective->SetPolicy(EQuestProgressPolicy::BlockCapture);
	TestTrue(TEXT("A blocked counter vetoes the whole snapshot"), Capture() != EQuestSnapshotCaptureResult::Captured
		&& Data.Version == FSimpleQuestSaveSnapshot::InvalidVersion);
	Objective->SetPolicy(EQuestProgressPolicy::Required);
	TestTrue(TEXT("Removing the veto re-enables capture"), Capture() == EQuestSnapshotCaptureResult::Captured);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepReactivationTest, "SimpleQuest.Runtime.Trigger.ReactivateOnFactRemoval",
	QuestCompilePublicationTests::Flags)
bool FQuestStepReactivationTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Setup;
	if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass(), false)) return false;
	auto& Source = Setup.Source;
	const FQuestWorld Game;
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
	const auto Tag = StepTag(*Source.Graph, TEXT("First"));
	const auto Live = FQuestTagComposer::ResolveStateFactTag(Tag, EQuestStateLeaf::Live);
	auto* Before = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag);
	TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	Observer->FirstStart = [&] { USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, Tag); };
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Live, Observer.Get(),
		&UQuestEditingStartObserver::ObserveFactRemoved, FSignalRoutingDefaults::ExactOnly);
	USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Tag);
	auto* After = Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag));
	if (!TestTrue(TEXT("The same step has a new activation"), Before && After && Before != After)) return false;
	const auto* State = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	TestTrue(TEXT("The replacement stays live"), State->HasFact(Live));
	TestFalse(TEXT("The old activation cannot deactivate its replacement"),
		State->HasFact(FQuestTagComposer::ResolveStateFactTag(Tag, EQuestStateLeaf::Deactivated)));
	auto* Trigger = SpawnTrigger(*Game.World, FGameplayTagContainer(Tag));
	Trigger->SendTriggerEvent();
	TestEqual(TEXT("The replacement kept its trigger subscription"), After->Triggers, 1);
	Game.Instance->GetSubsystem<USignalSubsystem>()->PublishMessage(Tag, FQuestTriggerFiredEvent(Trigger->GetOwner()));
	TestEqual(TEXT("A single-channel fire reaches exactly one subscription"), After->Triggers, 2);
	const TStrongObjectPtr<UQuestEditingStartObserver> Watch(NewObject<UQuestEditingStartObserver>());
	Watch->FirstStart = [&] { Trigger->AddTagsToTrigger(FGameplayTagContainer(Tag)); };
	Trigger->OnQuestTriggerDeactivated.AddDynamic(Watch.Get(), &UQuestEditingStartObserver::OnTriggerRemoved);
	Trigger->RemoveTagsFromTrigger(FGameplayTagContainer(Tag));
	return TestTrue(TEXT("Re-watching in a callback keeps both the tag and its registration"),
		Trigger->GetRegisteredStepTagsToTrigger().HasTagExact(Tag)
		&& Game.Instance->GetSubsystem<UQuestStateSubsystem>()->GetActiveTriggersForTag(Tag).Num() == 1);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestTriggerOwnsTargets, "SimpleQuest.Runtime.Trigger.OriginalRecipients",
	QuestCompilePublicationTests::Flags)
bool FQuestTriggerOwnsTargets::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture First(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Replaced(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Last(*(TEXT("/Temp/") + UniqueName()));
	const FQuestWorld Game;
	FGameplayTagContainer Targets;
	for (auto* Fixture : {&First, &Replaced, &Last})
	{
		auto& Graph = *Fixture->Graph;
		Graph.SetQuestlineID(UniqueName());
		SetReplay(Graph, true);
		auto* Step = StartFirst(Graph);
		if (!Step) return false;
		Step->ObjectiveClass = UQuestEditingObjectiveProbe::StaticClass();
		FQuestlineGraphCompiler Compiler;
		if (!Compiler.Compile(&Graph)) return false;
		Targets.AddTag(StepTag(Graph, TEXT("First")));
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, &Graph);
	}
	auto Probe = [&](UQuestlineGraph* Graph)
	{
		return Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(
			Game.World, StepTag(*Graph, TEXT("First"))));
	};
	auto* Trigger = SpawnTrigger(*Game.World, Targets);
	auto* Before = Probe(Replaced.Graph);
	if (!TestTrue(TEXT("All three recipients are live"), Probe(First.Graph) && Before && Probe(Last.Graph))) return false;
	Probe(First.Graph)->OnTriggered = [&]
	{
		USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Replaced.Graph);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Replaced.Graph);
	};
	Trigger->SendTriggerEvent();
	auto* After = Probe(Replaced.Graph);
	if (!TestTrue(TEXT("The middle objective was replaced inside the first callback"), After && After != Before)) return false;
	TestEqual(TEXT("An independent listener still receives the action"), Probe(Last.Graph)->Triggers, 1);
	TestEqual(TEXT("A replacement waits for a fresh trigger"), After->Triggers, 0);
	Probe(First.Graph)->OnTriggered = nullptr;
	Trigger->SendTriggerEvent();
	return TestEqual(TEXT("The replacement receives the next action once"), After->Triggers, 1);
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestGiveAllKeepsItsSession, "SimpleQuest.Runtime.GiveAllKeepsItsSession",
	QuestCompilePublicationTests::Flags)
void FQuestGiveAllKeepsItsSession::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("AuthoredOrder"), TEXT("Reoffer"), TEXT("ResetAndRestart"), TEXT("RestartOneRoot"),
		TEXT("CaptureAndSave"), TEXT("CaptureDuringNestedDispatch"), TEXT("RestoreBlockedOffer"), TEXT("RestoreEnabledOffer")};
}

bool FQuestGiveAllKeepsItsSession::RunTest(const FString& Scenario)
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

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestCrossAssetFactFollowsRename, "SimpleQuest.Runtime.CrossAssetFactFollowsRename",
	QuestCompilePublicationTests::Flags)
void FQuestCrossAssetFactFollowsRename::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = {TEXT("Gate"), TEXT("ResetFromPublisherFact"), TEXT("RequireFactReward")};
}

bool FQuestCrossAssetFactFollowsRename::RunTest(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/QL_Publisher")));
	QuestTestFixtures::FCompileFixture Receiver(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	Receiver.Graph->SetQuestlineID(UniqueName());
	auto* Work = StartFirst(*Source.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Work) return false;
	Work->QuestGuid = FGuid::NewGuid();
	Work->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	Work->RefreshOutcomePins();
	if (!Compiler.Compile(Source.Graph)) return false;
	const FGameplayTag Original = StepTag(*Source.Graph, TEXT("First"));
	ON_SCOPE_EXIT { FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects({Original.GetTagName()}); };
	TArray<UQuestlineNode_Step*> Steps;
	UEdGraph& Level = *Receiver.Graph->QuestlineEdGraph;
	Level.GetNodesOfClass(Steps);
	auto* Condition = AddNode<UQuestlineNode_PrerequisiteFactTag>(Level);
	Condition->FactTag = FQuestTagComposer::ResolveStateFactTag(Original, EQuestStateLeaf::Completed);
	if (!TestTrue(TEXT("The consumer references the original fact before the publisher is renamed"), Condition->FactTag.IsValid())) return false;
	auto* Gate = AddNode<UQuestlineNode_PrereqGate>(Level);
	if (!Wire(EntryOf(Level), TEXT("Entered"), Gate, TEXT("Enter")) || !Wire(Condition, TEXT("Exit"), Gate, TEXT("Prerequisites"))
		|| !Wire(Gate, TEXT("Forward"), Steps[0], TEXT("Activate")) || !Compiler.Compile(Receiver.Graph)) return false;
	const uint32 ConsumerHash = Receiver.Graph->GetCompiledSourceHash();
	Work->NodeLabel = INVTEXT("RenamedWork");
	if (!Compiler.Compile(Source.Graph)) return false;
	if (!TestTrue(TEXT("The rename publishes a redirect for the original owner"), Compiler.GetDetectedRenames().Contains(Original.GetTagName()))) return false;
	const FGameplayTag Current = StepTag(*Source.Graph, TEXT("RenamedWork"));
	const FGameplayTag CurrentFact = FQuestTagComposer::ResolveStateFactTag(Current, EQuestStateLeaf::Completed);
	TestTrue(TEXT("The current owner's completed state fact exists"), CurrentFact.IsValid());
	TestEqual(TEXT("The old fact is projected to the current owner"), FQuestTagComposer::ResolveStateFactRedirect(Condition->FactTag), CurrentFact);
	const FQuestWorld Game;
	if (!Game.World) return false;
	const FGameplayTag ReceiverTag = StepTag(*Receiver.Graph, TEXT("First"));
	TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	if (Scenario == TEXT("ResetFromPublisherFact"))
	{
		Observer->FirstStart = [&Game] { USimpleQuestBlueprintLibrary::ResetQuestState(Game.World); };
		Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(ReceiverTag, Observer.Get(),
			&UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	}
	const bool bReward = Scenario == TEXT("RequireFactReward");
	TStrongObjectPtr<UXPReward> Reward(NewObject<UXPReward>());
	TStrongObjectPtr<UQuestCompileRewardObserver> XP(NewObject<UQuestCompileRewardObserver>());
	AActor* Viewer = nullptr;
	FQuestRewardActivationContext GrantContext;
	if (bReward)
	{
		Viewer = Game.World->SpawnActor<AActor>();
		if (!Viewer) return false;
		GrantContext.Instigator = Viewer;
		Reward->RewardGuid = FGuid::NewGuid();
		FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(Reward.Get(), 25);
		auto* RequireFact = NewObject<URequireFactModifier>(Reward.Get());
		*FindFProperty<FStructProperty>(URequireFactModifier::StaticClass(), TEXT("RequiredFact"))
			->ContainerPtrToValuePtr<FGameplayTag>(RequireFact) = Condition->FactTag;
		AppendModifier(*Reward, *RequireFact);
		ObserveXP(Game, *XP, Reward->RewardGuid);
	}
	const auto IsRewardBlocked = [&]
	{
		const auto Preview = Reward->DispatchDescribeReward(Viewer, ReceiverTag);
		return Preview.Num() == 1 && !Preview[0].Blockers.IsEmpty();
	};
	const auto GrantReward = [&]
	{
		UQuestRewardNode::GrantRewardSet({Reward.Get()}, GrantContext, Game.Instance->GetSubsystem<USignalSubsystem>());
	};
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Receiver.Graph);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
	TestFalse(TEXT("An already compiled consumer waits before the renamed step completes"), Game.IsActive(*Receiver.Graph, TEXT("First")));
	if (bReward)
	{
		TestTrue(TEXT("The reward preview requires an unset fact"), IsRewardBlocked());
		GrantReward();
		TestEqual(TEXT("The unset fact blocks the actual grant"), XP->Grants, 0);
	}
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	if (!Complete(Game, *Source.Graph, TEXT("RenamedWork"), Solved)) return false;
	if (Scenario == TEXT("ResetFromPublisherFact"))
	{
		const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		const auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		FSimpleQuestSaveSnapshot Snapshot;
		return TestTrue(TEXT("The fact woke the other graph once and Reset cleared both the fact and its history"),
			Observer->Starts == 1 && Facts->GetFactValue(CurrentFact) == 0 && State->GetResolutionCount(Current) == 0
			&& State->GetEntryCount(ReceiverTag) == 0 && !USimpleQuestBlueprintLibrary::IsQuestLive(Game.World, ReceiverTag))
			&& TestEqual(TEXT("The new session can be captured"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Snapshot),
				EQuestSnapshotCaptureResult::Captured);
	}
	if (bReward)
	{
		TestFalse(TEXT("The same reward preview follows the renamed owner's fact"), IsRewardBlocked());
		GrantReward();
		TestTrue(TEXT("The granted amount matches the unblocked preview"), XP->Amounts == TArray<int32>{25});
	}
	TestTrue(TEXT("The renamed step publishes its completed fact"), Game.Instance->GetSubsystem<UWorldStateSubsystem>()->HasFact(CurrentFact));
	return TestTrue(TEXT("The direct fact wakes the already compiled consumer under the renamed owner"),
		Receiver.Graph->GetCompiledSourceHash() == ConsumerHash && Game.IsActive(*Receiver.Graph, TEXT("First")));
}

// D01. Diagnostic only: record the behavior of an explicit restore requested during registry publication.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRegistryDiagnostic, "SimpleQuest.Save.RegistryReentryDiagnostic", QuestCompilePublicationTests::Flags)
bool FQuestRegistryDiagnostic::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	const FQuestWorld Origin;
	if (!Graph.Build() || !Graph.Start(Origin)) return false;
	Graph.Get(Origin)->SetCurrentElements(2);
	FSimpleQuestSaveSnapshot Saved;
	if (API::TryCaptureWithoutAdvancing(Origin.World, Saved) != EQuestSnapshotCaptureResult::Captured) return false;
	for (bool Delayed : {false, true})
	for (bool Manual : {false, true})
	{
		const FQuestWorld Target;
		auto* State = Target.Instance->GetSubsystem<UQuestStateSubsystem>();
		TFunction<void()> Reply;
		if (Delayed)
		{
			Target.Instance->GetSubsystem<UQuestManagerSubsystem>()->HoldLoadResponse =
				[&Reply](TFunction<void()> Deliver) { Reply = MoveTemp(Deliver); };
		}
		bool Sent = false, Early = false;
		const auto Subscription = State->OnAnyRegistryChanged.AddLambda([&]
		{
			if (Sent) return;
			Sent = true;
			FString Reason;
			Early = API::IsQuestRestoreComplete(Target.World, Reason);
			if (Manual) API::RestoreQuestline(Target.World, Graph.Source.Graph);
		});
		API::TryApplyQuestSnapshot(Target.World, Saved, false);
		State->OnAnyRegistryChanged.Remove(Subscription);
		API::RestoreQuestGraphs(Target.World);
		if (Delayed)
		{
			if (!TestTrue(TEXT("The actual loader supplied its answer"), !!Reply)) return false;
			Reply();
		}
		FSimpleQuestSaveSnapshot Next;
		const auto Status = API::TryCaptureWithoutAdvancing(Target.World, Next);
		int32 Progress = Graph.Get(Target) ? Graph.Get(Target)->GetCurrentElements() : -1;
		AddInfo(FString::Printf(TEXT("D01 delayed=%d manual=%d notified=%d early=%d progress=%d capture=%d placements=%d"),
			Delayed, Manual, Sent, Early, Progress, Status == EQuestSnapshotCaptureResult::Captured, Next.RequiredPlacements.Num()));
		if (!Manual) TestTrue(TEXT("Standard restore keeps 2/3 and capture"), Sent && !Early && Progress == 2 &&
			Status == EQuestSnapshotCaptureResult::Captured && Next.RequiredPlacements.Num() == 1);
	}
	return !HasAnyErrors();
}

// T08. Exercise QuickStart's real UFUNCTIONs and physical save files.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestSlotOwner, "SimpleQuest.Save.QuickStartSlotOwners", QuestCompilePublicationTests::Flags)
bool FQuestSlotOwner::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FQuestWorld Game;
	auto* Type = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveGame"));
	auto* Service = Game.Instance->GetSubsystemBase(FindObjectChecked<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveSubsystem")));
	const auto* Field = FindFProperty<FStructProperty>(Type, TEXT("Snapshot"));
	if (!Service || !Field) return false;
	const auto Command = [&](FName Name, const FString& Slot)
	{
		auto* Func = Service->FindFunctionChecked(Name);
		FStructOnScope Params(Func);
		*FindFProperty<FStrProperty>(Func, TEXT("SlotName"))->ContainerPtrToValuePtr<FString>(Params.GetStructMemory()) = Slot;
		Service->ProcessEvent(Func, Params.GetStructMemory());
		auto* Result = CastField<FBoolProperty>(Func->GetReturnProperty());
		return Result && Result->GetPropertyValue_InContainer(Params.GetStructMemory());
	};
	const auto Bytes = [](const FString& Slot)
	{
		TArray<uint8> Image;
		UGameplayStatics::LoadDataFromSlot(Image, Slot, 0);
		return Image;
	};
	auto* State = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	const auto Fact = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	for (bool Reverse : {false,true})
	{
		const FString A = UniqueName(), B = A + TEXT(".v2"), C = B + TEXT(".v2");
		ON_SCOPE_EXIT { for (const auto& Path : {A,B,C}) if (UGameplayStatics::DoesSaveGameExist(Path,0)) UGameplayStatics::DeleteGameInSlot(Path,0); };
		const auto Store = [&](const FString& Name, int32 Value)
		{
			State->RestoreFacts({{Fact,Value}});
			Command(TEXT("RequestSave"), Name);
			TestTrue(TEXT("Owner sees own slot"), Command(TEXT("HasSave"), Name));
		};
		Store(Reverse ? B : A, Reverse ? 20 : 10);
		TestFalse(TEXT("A single file has only one logical name"), Command(TEXT("HasSave"), Reverse ? A : B));
		const auto First = Bytes(Reverse ? C : B);
		Store(Reverse ? A : B, Reverse ? 10 : 20);
		TestTrue(TEXT("Neighbor bytes unchanged"), First.Num() && Bytes(Reverse ? C : B) == First);
		for (const auto& Name : {A,B})
		{
			State->RestoreFacts({});
			Command(TEXT("RequestLoad"), Name);
			TestEqual(TEXT("Load selects the logical owner"), State->GetFactValue(Fact), Name == A ? 10 : 20);
			USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		}
	}
	for (int32 Schema : {1,2,3,99,0,-1,-2,-3,-4})
	{
		const FString A = UniqueName(), B = A + TEXT(".v2");
		ON_SCOPE_EXIT { if (UGameplayStatics::DoesSaveGameExist(B,0)) UGameplayStatics::DeleteGameInSlot(B,0); };
		TArray<uint8> Image;
		if (Schema == 0)
		{
			if (!FFileHelper::LoadFileToArray(Image, *(FPaths::ProjectDir() / TEXT("Scripts/Fixtures/HardQuest-v1.sav")))) return false;
		}
		else if (Schema == -4)
		{
			if (!FFileHelper::LoadFileToArray(Image, *(FPaths::ProjectDir() / TEXT("Scripts/Fixtures/HardQuest-v2.sav")))) return false;
		}
		else if (Schema == -1) Image = {0,0,0,0};
		else
		{
			auto* File = UGameplayStatics::CreateSaveGameObject(Type);
			auto& Snapshot = *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(File);
			Snapshot.Version = Schema < 0 ? FSimpleQuestSaveSnapshot::CurrentVersion : Schema;
			if (Schema == -2)
				if (auto* Owner = FindFProperty<FStrProperty>(Type, TEXT("LogicalSlot")))
					*Owner->ContainerPtrToValuePtr<FString>(File) = TEXT("another owner");
			if (!UGameplayStatics::SaveGameToMemory(File, Image)) return false;
			if (Schema == -3) Image.Pop(); // Retain the header and schema, truncate the payload.
		}
		if (!UGameplayStatics::SaveDataToSlot(Image,B,0)) return false;
		TestEqual(TEXT("Owner under suffix convention"), Command(TEXT("HasSave"), A), Schema == 2 || Schema == 3 || Schema == -4);
		TestEqual(TEXT("Owner under literal convention"), Command(TEXT("HasSave"), B), Schema == 1 || Schema == 0);
		if (Schema == 3) continue;
		for (int32 Attempt = 0; Attempt < 2; ++Attempt)
		{
			Command(TEXT("RequestSave"), A);
			TestTrue(TEXT("A refused write preserves every byte"), Image == Bytes(B));
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestSaveDuringColdStart, "SimpleQuest.Save.ColdStartUsesItsOwnSession",
	QuestCompilePublicationTests::Flags)
bool FQuestSaveDuringColdStart::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FString Mount = TEXT("/SimpleQuestColdStart") + UniqueName() + TEXT("/");
	const FString Directory = FPaths::ProjectSavedDir() / TEXT("Automation") / UniqueName() / TEXT("");
	FPackageName::RegisterMountPoint(Mount, Directory);
	const auto Fixture = MakeShared<QuestTestFixtures::FCompileFixture>(*(Mount + TEXT("Source")));
	Fixture->Graph->SetQuestlineID(UniqueName());
	const auto Unmount = [Mount, Directory] { FPackageName::UnRegisterMountPoint(Mount, Directory); };
	auto* Start = StartFirst(*Fixture->Graph);
	if (!Start) { Unmount(); return false; }
	AssignMissingPlacementIds(*Fixture->Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture->Graph)) { Unmount(); return false; }
	const FGameplayTag Target = StepTag(*Fixture->Graph, TEXT("First"));
	const FString ColdPackage = Mount + TEXT("Cold");
	const auto Filename = [](const FString& Package)
	{
		return FPackageName::LongPackageNameToFilename(Package, FPackageName::GetAssetPackageExtension());
	};
	const FString SavedSource = Filename(Fixture->Package->GetName());
	const FString SavedCold = Filename(ColdPackage);
	const auto Cleanup = [Fixture, ColdPackage, Unmount]
	{
		if (UPackage* Package = FindPackage(nullptr, *ColdPackage)) ResetLoaders(Package);
		ResetLoaders(Fixture->Package);
		Unmount();
	};
	FSavePackageArgs SaveArgs;
	SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(SavedSource), true);
	if (!TestTrue(TEXT("Write a real package for the cold start"), UPackage::SavePackage(Fixture->Package, Fixture->Graph, *SavedSource, SaveArgs)
		&& IFileManager::Get().Copy(*SavedCold, *SavedSource) == COPY_OK))
	{
		Cleanup();
		return false;
	}
	const TSoftObjectPtr<UQuestlineGraph> Cold(FSoftObjectPath(ColdPackage + TEXT(".") + Fixture->Graph->GetName()));
	if (!TestNull(TEXT("The soft start target begins unloaded"), Cold.Get()))
	{
		Cleanup();
		return false;
	}
	// Reuse the cold package before the first load. A hold can launch a manual restore while capture is draining it.
	// T09. Hold actual load completions, including the inline fast path when the package is resident.
	using FAnswer = TFunction<void()>;
	const auto NestedReply = MakeShared<FAnswer>();
	const auto RetiredReply = MakeShared<FAnswer>();
	const auto Restoring = MakeShared<FQuestWorld>();
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	AssignMissingPlacementIds(*Source.Graph);
	auto* Step = StartFirst(*Source.Graph);
	TArray<UQuestlineNode_Step*> Steps;
	Source.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	if (!Step || Steps.Num() != 2 || !Wire(Step, TEXT("Any Outcome"), Steps[1], TEXT("Activate"))
		|| !Compiler.Compile(Source.Graph)) { Cleanup(); return false; }
	USimpleQuestBlueprintLibrary::StartQuestline(Restoring->World, Source.Graph);
	const auto Hold = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(Restoring->World,
		StepTag(*Source.Graph, TEXT("First")), TEXT("Cutscene"));
	const TStrongObjectPtr<UQuestEditingStartObserver> Receiver(NewObject<UQuestEditingStartObserver>());
	Restoring->Instance->GetSubsystem<UQuestManagerSubsystem>()->HoldLoadResponse =
		[NestedReply](FAnswer Answer) { *NestedReply = MoveTemp(Answer); };
	Receiver->FirstStart = [World = Restoring->World, Cold] { USimpleQuestBlueprintLibrary::RestoreQuestline(World, Cold); };
	Restoring->Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(StepTag(*Source.Graph, TEXT("Second")),
		Receiver.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	if (!Hold.IsValid() || !Complete(*Restoring, *Source.Graph, TEXT("First"),
		FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")))) { Cleanup(); return false; }
	TestEqual(TEXT("The successor is held"), Receiver->Starts, 0);
	FSimpleQuestSaveSnapshot Partial;
	const auto Status = USimpleQuestBlueprintLibrary::TryCaptureQuestState(Restoring->World, Partial);
	TestEqual(TEXT("The drain started a cold restore"), Receiver->Starts, 1);
	TestEqual(TEXT("Capture waits for the nested manual restore"), Status, EQuestSnapshotCaptureResult::Busy);
	TestEqual(TEXT("The in-flight snapshot stays invalid"), Partial.Version, FSimpleQuestSaveSnapshot::InvalidVersion);
	const auto Cancelled = MakeShared<FQuestWorld>();
	const auto Accepted = MakeShared<FQuestWorld>();
	if (!Cancelled->World || !Accepted->World)
	{
		Cleanup();
		return false;
	}
	const FString Slot = UniqueName();
	auto* SaveClass = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveSubsystem"));
	auto* Save = SaveClass ? Cancelled->Instance->GetSubsystemBase(SaveClass) : nullptr;
	auto* Request = Save ? Save->FindFunction(TEXT("RequestSave")) : nullptr;
	if (!TestNotNull(TEXT("Find the demo's normal save entry point"), Request))
	{
		Cleanup();
		return false;
	}
	const FString Existing = Slot + TEXT("_existing");
	// Make an erroneous rewrite observable even if the test world has not advanced its clock.
	auto* Facts = Cancelled->Instance->GetSubsystem<UWorldStateSubsystem>();
	const auto Marker = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	Facts->RestoreFacts({{Marker, 37}});
	FStructOnScope Previous(Request);
	*FindFProperty<FStrProperty>(Request, TEXT("SlotName"))->ContainerPtrToValuePtr<FString>(Previous.GetStructMemory()) = Existing;
	Save->ProcessEvent(Request, Previous.GetStructMemory());
	TArray<uint8> Before;
	if (!TestTrue(TEXT("A complete save before a request"), UGameplayStatics::LoadDataFromSlot(Before, Existing + TEXT(".v2"), 0)
		&& UGameplayStatics::LoadGameFromMemory(Before) != nullptr)) { Cleanup(); return false; }
	Facts->RestoreFacts({});
	Cancelled->Instance->GetSubsystem<UQuestManagerSubsystem>()->HoldLoadResponse =
		[RetiredReply](FAnswer Answer) { *RetiredReply = MoveTemp(Answer); };
	USimpleQuestBlueprintLibrary::StartQuestline(Cancelled->World, Cold);
	FSimpleQuestSaveSnapshot Snapshot;
	TestEqual(TEXT("An accepted cold start keeps capture busy"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Cancelled->World, Snapshot),
		EQuestSnapshotCaptureResult::Busy);
	FStructOnScope Arguments(Request);
	*FindFProperty<FStrProperty>(Request, TEXT("SlotName"))->ContainerPtrToValuePtr<FString>(Arguments.GetStructMemory()) = Slot;
	Save->ProcessEvent(Request, Arguments.GetStructMemory());
	Save->ProcessEvent(Request, Previous.GetStructMemory());
	USimpleQuestBlueprintLibrary::ResetQuestState(Cancelled->World);
	USimpleQuestBlueprintLibrary::StartQuestline(Accepted->World, Cold);
	// Asset validation and async completion can span several frames. Wait on the observable
	// outcomes, and only retry Busy. A missing graph on a successful capture must fail immediately.
	const double Deadline = FPlatformTime::Seconds() + 10.0;
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, Cancelled, Accepted, Restoring, Slot, Target, Cleanup, Cold, Deadline, NestedReply, RetiredReply, Existing, Before, Successor = Steps[1]->QuestGuid]
	{
		const auto* Started = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Accepted->World, Target);
		if ((!Started || !*NestedReply || !*RetiredReply) && FPlatformTime::Seconds() < Deadline) return false;
		ON_SCOPE_EXIT
		{
			for (const auto& Name : {Existing, Slot, Slot + TEXT("_live")})
				for (auto Suffix : {TEXT(""),TEXT(".v2")})
					if (UGameplayStatics::DoesSaveGameExist(Name + Suffix,0)) UGameplayStatics::DeleteGameInSlot(Name + Suffix,0);
			Cleanup();
		};
		if (!TestTrue(TEXT("Both loader responses arrived"), !!*NestedReply && !!*RetiredReply)) return true;
		(*RetiredReply)();
		(*NestedReply)();
		FSimpleQuestSaveSnapshot Result;
		const auto Restored = USimpleQuestBlueprintLibrary::TryCaptureQuestState(Restoring->World, Result);
		Cancelled->Instance->GetTimerManager().Tick(0.016f);
		TArray<uint8> After;
		TestTrue(TEXT("Reset preserves previous slot bytes"), UGameplayStatics::LoadDataFromSlot(After, Existing + TEXT(".v2"), 0) && Before == After);
		TestFalse(TEXT("No literal legacy slot"), UGameplayStatics::DoesSaveGameExist(Existing,0));
		TestFalse(TEXT("QuickStart never writes a requested slot from a replacement session"), (UGameplayStatics::DoesSaveGameExist(Slot, 0) || UGameplayStatics::DoesSaveGameExist(Slot + TEXT(".v2"), 0)));
		TestNull(TEXT("The old async callback does not restart the reset session"),
			USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Cancelled->World, Target));
		TestNotNull(TEXT("An identical request in a separate session does finish"), Started);
		TestEqual(TEXT("Capture resumes after the nested restore"), Restored, EQuestSnapshotCaptureResult::Captured);
		TestTrue(TEXT("The snapshot contains the graph registered by the nested restore"), Result.ActiveGraphs.Contains(Cold.ToSoftObjectPath()));
		bool bFoundSuccessor = false;
		for (const auto& Work : Result.RequiredPlacements)
			bFoundSuccessor |= Work.Value.Placement == Successor && Work.Value.bLive;
		TestTrue(TEXT("The source step survives registering the cold graph"), bFoundSuccessor);
		auto* Class = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveSubsystem"));
		auto* Live = Accepted->Instance->GetSubsystemBase(Class);
		auto* Action = Live->FindFunctionChecked(TEXT("RequestSave"));
		FStructOnScope Params(Action);
		*FindFProperty<FStrProperty>(Action, TEXT("SlotName"))->ContainerPtrToValuePtr<FString>(Params.GetStructMemory()) = Slot + TEXT("_live");
		Live->ProcessEvent(Action, Params.GetStructMemory());
		TestNotNull(TEXT("Independent cold start wrote readable bytes"), UGameplayStatics::LoadGameFromSlot(Slot + TEXT("_live.v2"),0));
		TestEqual(TEXT("Capture resumes after all starts finish"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Accepted->World, Result),
			EQuestSnapshotCaptureResult::Captured);
		return true;
	}));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestIndependentWorldsTest, "SimpleQuest.Runtime.Instances.SharedDefinition",
	QuestCompilePublicationTests::Flags)
bool FQuestIndependentWorldsTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	TArray<UQuestlineNode_Step*> Steps;
	Graph.Source.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	auto* Selected = Steps.FindByPredicate([&](const auto* Step){ return Step->QuestGuid == Graph.Identity; });
	if (!Selected) return false;
	const FQuestWorld A;
	FQuestPIEDebugChannel Debug;
	ON_SCOPE_EXIT { Debug.Shutdown(); };
	UCountingQuestObjective* First = Graph.Start(A);
	if (!First) return false;
	First->SetCurrentElements(2);
	const auto* Definition = Graph.Source.Graph->GetCompiledNodes().FindRef(Graph.Tag.GetTagName()).Get();
	TestTrue(TEXT("Authoring definition never owns a world"), Definition && !Definition->GetWorld());
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	{
		const FQuestWorld B;
		const double StartTime = FPlatformTime::Seconds();
		auto* Other = Graph.Start(B);
		const double Elapsed = FPlatformTime::Seconds() - StartTime;
		if (!TestNotNull(TEXT("Second game has its own objective"), Other)) return false;
		AddInfo(FString::Printf(TEXT("Two game instances: graph=%p A=%p B=%p. Second start %.3f ms, live objective class size %d bytes"),
			Graph.Source.Graph, First, Other, Elapsed * 1000., Other->GetClass()->GetStructureSize()));
		TestTrue(TEXT("Same definition, independent activations"), First != Other && Graph.Get(A) == First && Other->GetCurrentElements() == 0);
		TestTrue(TEXT("Second game completes its own step"), Complete(B, *Graph.Source.Graph, TEXT("First"), Solved));
		TestTrue(TEXT("Select first debug world"), Debug.SelectWorld(A.World));
		TestTrue(TEXT("Overlay shows live work in the first world"), Debug.QueryNodeState(*Selected) == EQuestNodeDebugState::Live);
		TestTrue(TEXT("Select second debug world"), Debug.SelectWorld(B.World));
		TestTrue(TEXT("Same editor node shows completion in the second world"), Debug.QueryNodeState(*Selected) == EQuestNodeDebugState::Completed);
		TestTrue(TEXT("Select second debug world"), Debug.SelectWorld(B.World));
		TestEqual(TEXT("Reselecting one world is idempotent"), Debug.GetSessionHistory().Num(), 2);
		TestTrue(TEXT("Select first debug world"), Debug.SelectWorld(A.World));
		USimpleQuestBlueprintLibrary::ResetQuestState(B.World);
		TestNotNull(TEXT("Second game restarts"), Graph.Start(B));
	}

	TestTrue(TEXT("The overlay remains on the surviving world"), Debug.QueryNodeState(*Selected) == EQuestNodeDebugState::Live);
	if (!TestTrue(TEXT("First activation survives second world's shutdown"), Graph.Get(A) == First && First->GetCurrentElements() == 2)) return false;
	TestTrue(TEXT("Third action completes original placement"), Complete(A, *Graph.Source.Graph, TEXT("First"), Solved));
	TestNull(TEXT("No additional activation"), Graph.Get(A));
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolutionOwnerTest, "SimpleQuest.Runtime.Terminal.ExternalResolution", QuestCompilePublicationTests::Flags)
bool FQuestResolutionOwnerTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const FQuestWorld Game;
	TStrongObjectPtr<UCountingQuestObjective> Old(Graph.Start(Game));
	if (!Old) return false;
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	const auto Completed = FQuestTagComposer::ResolveStateFactTag(Graph.Tag, EQuestStateLeaf::Completed);
	if (!Completed.IsValid()) return false;
	TStrongObjectPtr<UQuestEditingStartObserver> Added(NewObject<UQuestEditingStartObserver>());
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeRawMessage<FWorldStateFactAddedEvent>(
		Completed, Added.Get(), &UQuestEditingStartObserver::CountFeedback);
	TArray<int32> Counts;
	const auto Watch = Facts->OnAnyFactChanged.AddLambda([&] { Counts.Add(Facts->GetFactValue(Completed)); });
	ON_SCOPE_EXIT { Facts->OnAnyFactChanged.Remove(Watch); };
	USimpleQuestBlueprintLibrary::ResolveQuest(Game.World, Graph.Tag, Solved);
	TestTrue(TEXT("Subscriber sees the first completion"), Counts == TArray<int32>{1});
	TestEqual(TEXT("Completion became present"), Added->TriggerFeedback, 1);
	TestNull(TEXT("External outcome retires the objective"), Graph.Get(Game));
	// Simulate an old async response on the actual retired object.
	if (!CompleteInstance(Old.Get(), Solved)) return false;
	TestEqual(TEXT("Only external resolution recorded"), State->GetResolutionCount(Graph.Tag), 1);
	USimpleQuestBlueprintLibrary::ResolveQuest(Game.World, Graph.Tag, Solved, true);
	TestEqual(TEXT("Explicit override adds one record"), State->GetResolutionCount(Graph.Tag), 2);
	TestEqual(TEXT("Completion projection counts both records"), Facts->GetFactValue(Completed), 2);
	TestTrue(TEXT("Subscriber observes both committed counts once"), Counts == TArray<int32>({1, 2}));
	TestEqual(TEXT("No second presence event"), Added->TriggerFeedback, 1);
	TestNull(TEXT("Override does not restart the objective"), Graph.Get(Game));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestImmediateCycleTest, "SimpleQuest.Runtime.Terminal.ImmediateCycle", QuestCompilePublicationTests::Flags)
bool FQuestImmediateCycleTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	auto& Root = *Source.Graph->QuestlineEdGraph;
	auto* A = AddNode<UQuestlineNode_AddFact>(Root);
	auto* B = AddNode<UQuestlineNode_AddFact>(Root);
	if (!Wire(EntryOf(Root), TEXT("Entered"), A, TEXT("Enter")) || !Wire(A, TEXT("Forward"), B, TEXT("Enter"))) return false;
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Finite path compiles"), Compiler.Compile(Source.Graph))) return false;
	const auto Before = Source.Graph->GetCompiledNodes();
	// Loaded or imported assets can bypass the interactive schema.
	B->FindPinChecked(TEXT("Forward"))->MakeLinkTo(A->FindPinChecked(TEXT("Enter")));
	AddExpectedMessagePlain(TEXT("Unconditional forward cycle"), EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("Unconditional cycle breaks compilation"), Compiler.Compile(Source.Graph));
	TestTrue(TEXT("Previous definition is intact"), Before.OrderIndependentCompareEqual(Source.Graph->GetCompiledNodes()));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNegatedWaitTest, "SimpleQuest.Runtime.Wait.NegatedCompletion", QuestCompilePublicationTests::Flags)
bool FQuestNegatedWaitTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	auto& Root = *Source.Graph->QuestlineEdGraph;
	auto* First = StartFirst(*Source.Graph);
	if (!First) return false;
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	First->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	First->RefreshOutcomePins();
	First->PrerequisiteGateMode = EPrerequisiteGateMode::GatesCompletion;
	auto* Fact = AddNode<UQuestlineNode_PrerequisiteFactTag>(Root);
	Fact->FactTag = Solved;
	auto* Not = AddNode<UQuestlineNode_PrerequisiteNot>(Root);
	auto* Exit = AddNode<UQuestlineNode_Exit>(Root);
	Exit->OutcomeTag = Solved;
	if (!Wire(Fact, TEXT("Exit"), Not, TEXT("Condition_0")) || !Wire(Not, TEXT("PrereqOut"), First, TEXT("Prerequisites"))
		|| !Wire(First, Solved.GetTagName(), Exit, TEXT("Outcome"))) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Source.Graph)) return false;
	const FQuestWorld Game;
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	const auto Identity = Source.Graph->GetIdentityTag();
	Facts->AddFact(Solved);
	Facts->AddFact(Solved);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
	if (!TestTrue(TEXT("Step can be played before the condition becomes true"), Complete(Game,*Source.Graph,TEXT("First"),Solved))) return false;
	Facts->RemoveFact(Solved);
	TestEqual(TEXT("One reference remains"), State->GetResolutionCount(Identity), 0);
	Facts->RemoveFact(Solved);
	TestEqual(TEXT("Final removal resumes immediately"), State->GetResolutionCount(Identity), 1);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRestoreVersionContract, "SimpleQuest.Save.Schema.ActivePlacement", QuestCompilePublicationTests::Flags)
bool FQuestRestoreVersionContract::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Graph(FGuid(0x6E9444F5, 0x55724082, 0x9187BA38, 0x03AF2CC9));
	if (!Graph.Build()) return false;
	{
		const auto File = FPaths::ProjectDir() / TEXT("Scripts/Fixtures/HardQuest-v2.sav");
		TArray<uint8> Original, After;
		if (!FFileHelper::LoadFileToArray(Original, *File)) return false;
		auto* Loaded = UGameplayStatics::LoadGameFromMemory(Original);
		auto* Field = Loaded ? FindFProperty<FStructProperty>(Loaded->GetClass(), TEXT("Snapshot")) : nullptr;
		if (!Field || Field->Struct != FSimpleQuestSaveSnapshot::StaticStruct()) return false;
		const FQuestWorld Archived;
		const auto& Snapshot = *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Loaded);
		if (Snapshot.Version != 2 || !RestoreChecked(*this, Archived.World, Snapshot)) return false;
		TestTrue(TEXT("Archived v2 progress"), Graph.Get(Archived) && Graph.Get(Archived)->GetCurrentElements() == 2);
		auto Filtered = Snapshot;
		for (auto& Pair : Filtered.ObjectiveStates) Pair.Value.bHasState = false;
		const FQuestWorld Next;
		TestTrue(TEXT("v2 filtered progress survives"), RestoreChecked(*this, Next.World, Filtered)
			&& Graph.Get(Next) && Graph.Get(Next)->GetCurrentElements() == 2);
		TestTrue(TEXT("Historical file unchanged"), FFileHelper::LoadFileToArray(After,*File) && Original == After);
	}
	const FQuestWorld Game;
	auto* First = Graph.Start(Game);
	if (!First) return false;
	First->SetCurrentElements(2);
	const auto Saved = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
	TestEqual(TEXT("New saves use placement input schema v3"), Saved.Version, 3);
	for (int32 Count : {0, 2})
	{
		auto Legacy = Saved;
		Legacy.RequiredPlacements.Reset();
		Legacy.Version = 1;
		for (auto& Pair : Legacy.ObjectiveStates)
		{
			Pair.Value.bHasState = false;
			Pair.Value.CurrentElements = Count;
		}
		const FQuestWorld Previous;
		if (!RestoreChecked(*this, Previous.World, Legacy)) return false;
		auto* Loaded = Graph.Get(Previous);
		TestTrue(TEXT("v1 filtered counter resumes"), Loaded && Loaded->GetCurrentElements() == Count && Loaded->GetMaxElements() == 3);
		auto Written = USimpleQuestBlueprintLibrary::CaptureQuestState(Previous.World);
		const FQuestWorld Again;
		TestTrue(TEXT("Rewritten progress resumes"), RestoreChecked(*this, Again.World, Written) &&
			Graph.Get(Again) && Graph.Get(Again)->GetCurrentElements() == Count);
		for (const auto& Pair : Legacy.ObjectiveStates) TestFalse(TEXT("Input not mutated"), Pair.Value.bHasState);
	}
	{
		auto Ambiguous = Saved;
		for (auto& Pair : Ambiguous.ObjectiveStates) Pair.Value.bHasState = false;
		const FQuestWorld Previous;
		auto* Live = Graph.Start(Previous);
		TestFalse(TEXT("Missing v3 marker refused"), USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Previous.World, Ambiguous));
		FSimpleQuestSaveSnapshot Refused;
		TestTrue(TEXT("Ambiguous state cannot be overwritten"),
			USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Previous.World, Refused) != EQuestSnapshotCaptureResult::Captured);
		TestTrue(TEXT("Refusal keeps previous instance"), Graph.Get(Previous) == Live);
		TestTrue(TEXT("Valid retry restores the original count"), RestoreChecked(*this, Previous.World, Saved) &&
			Graph.Get(Previous) && Graph.Get(Previous)->GetCurrentElements() == 2);
	}
	const auto HoldA = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(Game.World, Graph.Tag, TEXT("A"), true);
	const auto HoldB = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(Game.World, Graph.Tag, TEXT("B"), true);
	FSimpleQuestSaveSnapshot Strict;
	for (const auto& Hold : {HoldA, HoldB})
	{
		TestEqual(TEXT("Strict capture preserves holds"), USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Strict), EQuestSnapshotCaptureResult::Busy);
		TestEqual(TEXT("Busy does not leave a writable result"), Strict.Version, FSimpleQuestSaveSnapshot::InvalidVersion);
		USimpleQuestBlueprintLibrary::ReleaseQuestAdvancement(Game.World, Hold);
	}
	TestEqual(TEXT("Release allows strict capture"), USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Strict), EQuestSnapshotCaptureResult::Captured);
	TestTrue(TEXT("Capture preserves the exact activation"), First == Graph.Get(Game) && First->GetCurrentElements() == 2);
	auto Unknown = Saved;
	Unknown.Version = 99;
	TestFalse(TEXT("Future version refused before replacement"), USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Game.World, Unknown));
	TestTrue(TEXT("Refusal leaves original activation"), Graph.Get(Game) == First);
	for (const bool Extended : {false, true})
	{
		auto Legacy = Saved;
		Legacy.Version = 1;
		if (Extended) for (const auto& Work : Legacy.RequiredPlacements) Legacy.RequiredSteps.Add(Work.Key, Work.Value.Route);
		Legacy.RequiredPlacements.Reset();
		const FQuestWorld Previous;
		USimpleQuestBlueprintLibrary::RestoreQuestState(Previous.World, Legacy);
		FString Reason;
		TestTrue(TEXT("Earlier reader contract restores scoped progress"), Graph.Get(Previous) && Graph.Get(Previous)->GetCurrentElements() == 2
			&& USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(Previous.World, Reason));
	}
	const FQuestWorld Other;
	// HQ-PHASE. A synchronous subscriber must see pending work before the first notification.
	auto* StateDuringLoad = Other.Instance->GetSubsystem<UQuestStateSubsystem>();
	bool Notified = false;
	bool Premature = false;
	const auto Listener = StateDuringLoad->OnAnyRegistryChanged.AddLambda([&]
	{
		Notified = true;
		FString During;
		Premature |= USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(Other.World, During);
	});
	USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Other.World, Saved, false);
	StateDuringLoad->OnAnyRegistryChanged.Remove(Listener);
	TestTrue(TEXT("Restore not complete inside registry notifications"), Notified && !Premature);
	USimpleQuestBlueprintLibrary::RestoreQuestGraphs(Other.World);
	if (!TestTrue(TEXT("Restore in another session resumes 2/3"), Graph.Get(Other) && Graph.Get(Other)->GetCurrentElements() == 2)) return false;
	// Simulate a shipped replacement under the old routing name, without asking
	// the authoring compiler to approve an identity collision.
	auto* Published = Graph.Source.Graph->GetCompiledNodes().FindRef(Graph.Tag.GetTagName()).Get();
	auto* Guid = FindFProperty<FStructProperty>(Published->GetClass(), TEXT("QuestContentGuid"));
	if (!TestNotNull(TEXT("Placement identity on disk"), Guid)) return false;
	*Guid->ContainerPtrToValuePtr<FGuid>(Published) = FGuid::NewGuid();
	const FQuestWorld Changed;
	USimpleQuestBlueprintLibrary::RestoreQuestState(Changed.World, Saved);
	FSimpleQuestSaveSnapshot Lossy;
	TestTrue(TEXT("Missing original placement blocks a lossy save"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Changed.World, Lossy) != EQuestSnapshotCaptureResult::Captured);
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestMultiPrereqTest, "SimpleQuest.Compile.Topology.SingleCondition", QuestCompilePublicationTests::Flags)
bool FQuestMultiPrereqTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	auto& Root = *Source.Graph->QuestlineEdGraph;
	auto* First = StartFirst(*Source.Graph);
	if (!First) return false;
	auto* A = AddNode<UQuestlineNode_PrerequisiteFactTag>(Root);
	auto* B = AddNode<UQuestlineNode_PrerequisiteFactTag>(Root);
	A->FactTag = B->FactTag = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	if (!Wire(A, TEXT("Exit"), First, TEXT("Prerequisites"))) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Source.Graph)) return false;
	const auto Published = Source.Graph->GetCompiledNodes();
	TestFalse(TEXT("Interactive schema refuses a second wire"), Wire(B, TEXT("Exit"), First, TEXT("Prerequisites")));
	B->FindPinChecked(TEXT("Exit"))->MakeLinkTo(First->FindPinChecked(TEXT("Prerequisites")));
	AddExpectedMessagePlain(TEXT("Multiple prerequisite sources"), EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("Serialized assets have the same constraints"), Compiler.Compile(Source.Graph));
	TestTrue(TEXT("Reject before publication"), Published.OrderIndependentCompareEqual(Source.Graph->GetCompiledNodes()));
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPolicyLifetimeTest, "SimpleQuest.Compile.Topology.Extension", QuestCompilePublicationTests::Flags)
bool FQuestPolicyLifetimeTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	struct FProbePolicy final : FQuestlineGraphTraversalPolicy
	{
		explicit FProbePolicy(int32& Visits, const UEdGraphNode*& Hidden) : Count(Visits), Excluded(Hidden) {}
		virtual bool IsContentNode(const UEdGraphNode* Node) const override
		{
			++Count;
			return Node != Excluded && FQuestlineGraphTraversalPolicy::IsContentNode(Node);
		}
		int32& Count;
		const UEdGraphNode*& Excluded;
	};
	auto& Module = ISimpleQuestEditorModule::Get();
	FQuestlineGraphCompiler OpenCompiler;
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	int32 Visits = 0;
	const UEdGraphNode* Excluded = nullptr;
	{
		Module.RegisterTraversalPolicyFactory(FQuestTraversalFactory::CreateLambda(
			[&Visits, &Excluded]() -> TUniquePtr<FQuestlineGraphTraversalPolicy> { return MakeUnique<FProbePolicy>(Visits, Excluded); }));
		ON_SCOPE_EXIT { Module.UnregisterTraversalPolicyFactory(); };
		if (!StartFirst(*Source.Graph)) return false;
		// Wiring the entry already calls the policy. Compile group destinations
		// as well so the compiler must classify a real content node itself.
		FGameplayTag Group;
		const FString Name = FQuestTagComposer::ActivationGroupNamespace + UniqueName();
		const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"), {{Group, *Name}});
		auto& Graph = *Source.Graph->QuestlineEdGraph;
		auto* Listener = AddNode<UQuestlineNode_ActivationGroupExit>(Graph);
		Listener->SetGroupTag(Group);
		TArray<UQuestlineNode_Step*> Steps;
		Graph.GetNodesOfClass(Steps);
		if (Steps.Num() != 2 || !Wire(Listener, TEXT("Exit"), Steps[1], TEXT("Activate"))) return false;
		auto* Policy = &Module.GetTraversalPolicy();
		const int32 BeforeCompile = Visits;
		TestTrue(TEXT("Compile using already open compiler"), OpenCompiler.Compile(Source.Graph));
		TestTrue(TEXT("Compilation reached registered classification"), Visits > BeforeCompile);
		TestTrue(TEXT("One policy per configuration"), Policy == &Module.GetTraversalPolicy());
		const auto CanEnter = [&]
		{
			return Graph.GetSchema()->CanCreateConnection(EntryOf(Graph)->FindPinChecked(TEXT("Entered")),
				Steps[1]->FindPinChecked(TEXT("Activate"))).Response != CONNECT_RESPONSE_DISALLOW;
		};
		const auto TerminalCount = [&]
		{
			TSet<const UEdGraphPin*> Terminals;
			TSet<const UEdGraphNode*> Visited;
			Policy->CollectActivationTerminals(Listener->FindPinChecked(TEXT("Exit")), Terminals, Visited);
			return Terminals.Num();
		};
		TestTrue(TEXT("A normal step accepts an entry"), CanEnter());
		TestEqual(TEXT("The group reaches the normal terminal"), TerminalCount(), 1);
		Excluded = Steps[1];
		TestFalse(TEXT("The open graph observes changed connection policy"), CanEnter());
		TestEqual(TEXT("The same policy excludes the terminal"), TerminalCount(), 0);
		Excluded = nullptr;
	}
	const int32 End = Visits;
	TestTrue(TEXT("Open compiler returns to stock rules"), OpenCompiler.Compile(Source.Graph));
	TestEqual(TEXT("Removed factory has no further callbacks"), Visits, End);
	return !HasAnyErrors();
}


// -QuestProbe=Write:<guid> and Read:<guid> exercise the very same contract across editor processes.
// A normal run keeps the bytes in memory and still uses two independent game instances.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResumeAfterExit, "SimpleQuest.Save.Schema.Continuation", QuestCompilePublicationTests::Flags)
bool FQuestResumeAfterExit::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FString Arg, Mode, Token;
	FGuid Key = FGuid::NewGuid();
	if (FParse::Value(FCommandLine::Get(), TEXT("QuestProbe="), Arg) &&
		(!Arg.Split(TEXT(":"), &Mode, &Token) || (Mode != TEXT("Write") && Mode != TEXT("Read"))
			|| !FGuid::ParseExact(Token, EGuidFormats::Digits, Key))) return false;
	const FString Path = FPaths::ProjectSavedDir() / TEXT("Automation") / (TEXT("Continuation_") + Key.ToString() + TEXT(".sav"));
	FCountingGraph Graph(Key);
	if (!Graph.Build()) return false;
	const auto Outcome = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto Finish = [&](const FQuestWorld& Game)
	{
		auto* Objective = Graph.Get(Game);
		if (!TestTrue(TEXT("Two actions before the final one"), Objective && Objective->GetCurrentElements() == 2)) return false;
		if (!CompleteInstance(Objective, Outcome)) return false;
		return TestEqual(TEXT("Exactly one resolution"), Game.Instance->GetSubsystem<UQuestStateSubsystem>()->GetResolutionCount(Graph.Tag), 1);
	};
	auto* Type = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveGame"));
	const auto* Field = Type ? FindFProperty<FStructProperty>(Type, TEXT("Snapshot")) : nullptr;
	if (!TestTrue(TEXT("The sample uses the public snapshot type"), Field && Field->Struct == FSimpleQuestSaveSnapshot::StaticStruct())) return false;
	TArray<uint8> Bytes;
	if (Mode != TEXT("Read"))
	{
		const FQuestWorld Game;
		auto* Objective = Graph.Start(Game);
		if (!Objective) return false;
		Objective->SetCurrentElements(2);
		auto* Save = UGameplayStatics::CreateSaveGameObject(Type);
		if (!Save) return false;
		auto& Data = *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Save);
		if (USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Data) != EQuestSnapshotCaptureResult::Captured ||
			!UGameplayStatics::SaveGameToMemory(Save, Bytes) || !Finish(Game)) return false;
		if (Mode == TEXT("Write")) return FFileHelper::SaveArrayToFile(Bytes, *Path, &IFileManager::Get(), FILEWRITE_NoReplaceExisting);
	}
	else if (!FFileHelper::LoadFileToArray(Bytes, *Path)) return false;
	auto* Loaded = UGameplayStatics::LoadGameFromMemory(Bytes);
	if (!TestTrue(TEXT("A real SaveGame was deserialized"), Loaded && Loaded->IsA(Type))) return false;
	const FQuestWorld Resumed;
	const auto& Snapshot = *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Loaded);
	for (int32 Repeat = 0; Repeat < 2; ++Repeat)
	{
		USimpleQuestBlueprintLibrary::RestoreQuestState(Resumed.World, Snapshot);
		FString Reason;
		if (!USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(Resumed.World, Reason))
		{
			AddError(TEXT("Checkpoint did not settle: ") + Reason);
			return false;
		}
		if (!Finish(Resumed)) return false;
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStartOwnershipTest, "SimpleQuest.Ownership.StartReservation", QuestCompilePublicationTests::Flags)
bool FQuestStartOwnershipTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Setup;
	if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass(), false)) return false;
	const FQuestWorld Game;
	API::StartQuestline(Game.World, Setup.Source.Graph);
	const auto Tag = StepTag(*Setup.Source.Graph, TEXT("First"));
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	API::DeactivateQuest(Game.World, Tag);
	const int32 Entries = State->GetEntryCount(Tag);
	const int32 Starts = UQuestEditingObjectiveProbe::Activations;
	const auto Removed = FQuestTagComposer::ResolveStateFactTag(Tag, EQuestStateLeaf::Deactivated);
	TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	bool bReentered = false;
	Observer->FirstStart = [&] { bReentered = true; API::ActivateQuest(Game.World, Tag); };
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Removed, Observer.Get(),
		&UQuestEditingStartObserver::ObserveFactRemoved, FSignalRoutingDefaults::ExactOnly);
	API::ActivateQuest(Game.World, Tag);
	TestTrue(TEXT("The observer really tried the same start"), bReentered);
	TestEqual(TEXT("One arrival"), State->GetEntryCount(Tag) - Entries, 1);
	TestEqual(TEXT("One objective"), UQuestEditingObjectiveProbe::Activations - Starts, 1);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestOwnershipRoundTripTest, "SimpleQuest.Ownership.RoundTrip", QuestCompilePublicationTests::Flags)
bool FQuestOwnershipRoundTripTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FPlacementGraphs Layout;
	if (!Layout.Build(true)) return false;
	auto& [Child, Left, Right] = Layout;
	const FQuestWorld Game;
	const TArray<UQuestlineGraph*> Roots{Child.Graph, Left.Graph, Right.Graph};
	const TArray<FGameplayTag> Tags{StepTag(*Child.Graph, TEXT("First")), StepTag(*Left.Graph, TEXT("Placement.First")),
		StepTag(*Right.Graph, TEXT("Placement.First"))};
	for (int32 Index = 0; Index < Roots.Num(); ++Index)
	{
		FQuestObjectiveActivationParams Input;
		Input.Config.NumElementsRequired = 31 + Index;
		API::StartQuestline(Game.World, Roots[Index], Input);
	}
	const auto Check = [&](const FQuestWorld& Session)
	{
		for (int32 Index = 0; Index < Roots.Num(); ++Index)
		{
			auto* Current = Cast<UQuestEditingObjectiveProbe>(API::GetActiveObjectiveForTag(Session.World, Tags[Index]));
			if (TestNotNull(TEXT("Live placement"), Current))
			{
				TestEqual(TEXT("Exact placement"), Current->GetOwningStepTag(), Tags[Index]);
				TestEqual(TEXT("Each placement owns its input"), Current->ReceivedCount, 31 + Index);
			}
		}
	};
	Check(Game);
	if (!TestTrue(TEXT("One group key names multiple owners"),
		Game.Instance->GetSubsystem<UQuestStateSubsystem>()->ResolveCanonicalTags(Tags[0]).Num() > 1)) return false;
	API::ResetQuestRunState(Game.World, Tags[0]);
	Check(Game);
	const auto Data = API::CaptureQuestState(Game.World);
	const FQuestWorld Next;
	if (!RestoreChecked(*this, Next.World, Data)) return false;
	Check(Next);
	auto* Before = API::GetActiveObjectiveForTag(Next.World, Tags[0]);
	API::RestoreQuestline(Next.World, Child.Graph);
	TestTrue(TEXT("Repeated attachment keeps the same instance"), Before && Before == API::GetActiveObjectiveForTag(Next.World, Tags[0]));
	const auto Recaptured = API::CaptureQuestState(Next.World);
	TestEqual(TEXT("Repeated attachment preserves all obligations"), Recaptured.RequiredPlacements.Num(), 3);
	const FQuestWorld Again;
	if (RestoreChecked(*this, Again.World, Recaptured)) Check(Again);
	API::EndQuestlineRun(Next.World, Child.Graph);
	TestNull(TEXT("The stopped placement cannot borrow a linked target"), API::GetActiveObjectiveForTag(Next.World, Tags[0]));
	TestNotNull(TEXT("Independent sibling survives"), API::GetActiveObjectiveForTag(Next.World, Tags[1]));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestSignalOwnership, "SimpleQuest.Ownership.SignalDelivery", QuestCompilePublicationTests::Flags)
bool FQuestSignalOwnership::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	for (bool Replace : {false,true})
	{
		const FQuestWorld Game;
		auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
		TStrongObjectPtr<UQuestEditingStartObserver> First(NewObject<UQuestEditingStartObserver>()), Second(NewObject<UQuestEditingStartObserver>());
		if (Replace) First->FirstStart = [&] { API::ResetQuestState(Game.World); };
		for (auto* Receiver : {First.Get(), Second.Get()})
			Signals->SubscribeMessage(Graph.Tag, Receiver, &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
		Graph.Start(Game);
		TestEqual(TEXT("First delivery"), First->Starts, 1);
		TestEqual(TEXT("The next recipient must still belong to this session"), Second->Starts, Replace ? 0 : 1);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestReplayOwnership, "SimpleQuest.Ownership.LateObserver", QuestCompilePublicationTests::Flags)
bool FQuestReplayOwnership::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	for (bool Async : {false, true})
	for (bool Cancel : {false,true})
	{
		const FQuestWorld Game;
		if (!Graph.Start(Game)) return false;
		AActor* Owner = Game.World->SpawnActor<AActor>();
		auto* Observer = NewObject<UQuestObserverComponent>(Owner);
		FObservedQuestEventSettings Settings;
		Settings.bObserveActivated = true;
		Observer->AddObservedTag(Graph.Tag, Settings);
		TStrongObjectPtr<UQuestEditingStartObserver> Events(NewObject<UQuestEditingStartObserver>());
		bool SawActivation = false;
		Events->FirstStart = [&]
		{
			SawActivation = true;
			if (Cancel) USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Graph.Tag);
		};
		if (Async)
		{
			TStrongObjectPtr<UQuestLifecycleObserver> Watch(NewObject<UQuestLifecycleObserver>());
			Watch->InitFromFactory(Game.World, Graph.Tag, static_cast<int32>(EQuestEventTypes::Activated)
				| static_cast<int32>(EQuestEventTypes::Started), FSignalRoutingDefaults::ExactOnly);
			Watch->OnActivated.AddDynamic(Events.Get(), &UQuestEditingStartObserver::OnObservedActivation);
			Watch->OnStarted.AddDynamic(Events.Get(), &UQuestEditingStartObserver::OnObservedStart);
			Watch->Activate();
			Game.World->GetTimerManager().Tick(0.01f);
			Watch->Cancel();
		}
		else
		{
			Observer->OnQuestActivated.AddDynamic(Events.Get(), &UQuestEditingStartObserver::OnObservedActivation);
			Observer->OnQuestStarted.AddDynamic(Events.Get(), &UQuestEditingStartObserver::OnObservedStart);
			Owner->AddInstanceComponent(Observer);
			Observer->RegisterComponent();
			if (!Observer->HasBeenInitialized()) static_cast<UActorComponent*>(Observer)->InitializeComponent();
			if (!Owner->HasActorBegunPlay()) Owner->DispatchBeginPlay();
			Game.World->GetTimerManager().Tick(0.01f);
		}
		TestTrue(TEXT("Catch-up ran"), SawActivation);
		TestEqual(TEXT("No stale Started after cancellation"), Events->Starts, Cancel ? 0 : 1);
		TestTrue(TEXT("Live state agrees"), (Graph.Get(Game) != nullptr) != Cancel);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestContributionOwnership, "SimpleQuest.Ownership.Contributions", QuestCompilePublicationTests::Flags)
bool FQuestContributionOwnership::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const FQuestWorld Game;
	if (!Graph.Start(Game)) return false;
	const auto Live = FQuestTagComposer::ResolveStateFactTag(Graph.Tag, EQuestStateLeaf::Live);
	const auto Plain = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	auto Snapshot = API::CaptureQuestState(Game.World);
	if (!TestEqual(TEXT("Single writer"), Snapshot.WorldFacts.FindRef(Live), 1)) return false;
	Facts->AddFact(Live);
	TestEqual(TEXT("No public write of a derived fact"), Facts->GetFactValue(Live), 1);
	Facts->ClearFact(Live);
	TestTrue(TEXT("The owner alone can revoke it"), Facts->HasFact(Live));
	Facts->RestoreFacts({{Plain, 2}});
	TestTrue(TEXT("Bulk update preserves the derived state"), Facts->HasFact(Live));
	TestEqual(TEXT("Ordinary data is writable"), Facts->GetFactValue(Plain), 2);
	for (int32 Count : {0, 2})
	{
		const FQuestWorld Fresh;
		Snapshot.WorldFacts.Add(Live, Count);
		API::RestoreQuestState(Fresh.World, Snapshot);
		FString Reason;
		TestFalse(TEXT("Missing and extra contributions both prevent readiness"), API::IsQuestRestoreComplete(Fresh.World, Reason));
		TestFalse(TEXT("Readiness failure explains the mismatch"), Reason.IsEmpty());
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRevokedAuthorityTest, "SimpleQuest.Ownership.Revocation", QuestCompilePublicationTests::Flags)
bool FQuestRevokedAuthorityTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A, B;
	if (!A.Build(UQuestEditingObjectiveProbe::StaticClass()) || !B.Build()) return false;
	const FQuestWorld Game;
	auto* Step = Cast<UQuestEditingObjectiveProbe>(A.Start(Game));
	if (!Step) return false;
	TStrongObjectPtr<UQuestEditingObjectiveProbe> Retained(Step);
	bool Cleanup = false;
	Step->OnInterruptedDeactivation = [&] { Cleanup = true; B.Start(Game); };
	Step->SetCurrentElements(1);
	if (!TestEqual(TEXT("Control sets live progress before interruption"), Step->GetCurrentElements(), 1)) return false;
	FSimpleQuestObjectiveSaveState Forged = Step->CaptureObjectiveState();
	Forged.CurrentElements = 2;
	Step->RestoreObjectiveState(Forged);
	TestEqual(TEXT("A foreign restore cannot edit the running objective"), Step->GetCurrentElements(), 1);
	Step->DispatchTryCompleteObjective({});
	TestEqual(TEXT("A direct trigger reaches the live objective"), Step->Triggers, 1);
	Step->SetCurrentElements(1);
	API::DeactivateQuest(Game.World, A.Tag);
	TestTrue(TEXT("Author cleanup was called"), Cleanup);
	TestNull(TEXT("Cleanup cannot issue gameplay commands"), B.Get(Game));
	Step->DispatchTryCompleteObjective({});
	TestEqual(TEXT("Keeping a UObject alive does not keep its authority"), Step->Triggers, 1);
	Step->SetCurrentElements(0);
	TestEqual(TEXT("An old progress callback cannot edit retired state"), Step->GetCurrentElements(), 1);
	Step->RestoreObjectiveState(Forged);
	TestEqual(TEXT("Retired state cannot be rewritten by a load callback"), Step->GetCurrentElements(), 1);
	for (FName Field : {FName(TEXT("CurrentElements")), FName(TEXT("MaxElements"))})
	{
		const auto* Property = FindFProperty<FIntProperty>(UCountingQuestObjective::StaticClass(), Field);
		TestTrue(TEXT("Legacy Blueprint progress setters remain usable"),
			Property && Property->HasAllPropertyFlags(CPF_BlueprintVisible) && !Property->HasAnyPropertyFlags(CPF_BlueprintReadOnly));
	}
	TestNotNull(TEXT("A fresh gameplay command works"), B.Start(Game));
	// The old public game-adapter path remains valid outside the revoked callback.
	API::ResetQuestState(Game.World);
	TestNull(TEXT("Public reset releases the original run"), B.Get(Game));
	TestNotNull(TEXT("Public Reset + Start reaches a replacement"), A.Start(Game));
	TestNull(TEXT("The previous activation did not resume"), B.Get(Game));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestMissingProgressTest, "SimpleQuest.Ownership.RequiredProgress", QuestCompilePublicationTests::Flags)
bool FQuestMissingProgressTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const FQuestWorld Game;
	auto* Objective = Graph.Start(Game);
	if (!Objective) return false;
	Objective->SetCurrentElements(2);
	auto Data = API::CaptureQuestState(Game.World);
	if (!TestEqual(TEXT("Progress present"), Data.ObjectiveStates.Num(), 1)) return false;
	const FQuestWorld Healthy;
	if (!RestoreChecked(*this, Healthy.World, Data)) return false;
	TestTrue(TEXT("Control restores 2/3"), Graph.Get(Healthy) && Graph.Get(Healthy)->GetCurrentElements() == 2);
	// A v3 record is not admissible unless its exact placement declares the work.
	// Every failure must precede replacing the live world, including surplus records.
	for (int32 Kind = 0; Kind != 4; ++Kind)
	{
		auto Candidate = Data;
		const auto Key = FGuid::NewGuid();
		switch (Kind)
		{
		case 0: Candidate.DeferredActivations.Add(Key); break;
		case 1: Candidate.DeferredEntryQueues.Add(Key); break;
		case 2: Candidate.DeferredCompletions.Add(Key); break;
		case 3: Candidate.ObjectiveStates.Add(Key); break;
		}
		const FQuestWorld Active;
		auto* Original = Graph.Start(Active);
		if (!Original) return false;
		Original->SetCurrentElements(1);
		const auto Message = FString::Printf(TEXT("Surplus work kind %d rejected before commit"), Kind);
		TestFalse(Message, API::TryApplyQuestSnapshot(Active.World, Candidate, false));
		TestTrue(Message + TEXT(" preserves owner"), Graph.Get(Active) == Original && Original->GetCurrentElements() == 1);
	}
	Data.ObjectiveStates.Reset();
	const FQuestWorld Broken;
	API::RestoreQuestState(Broken.World, Data);
	FString Reason;
	TestFalse(TEXT("A live counting objective cannot silently resume at zero"), API::IsQuestRestoreComplete(Broken.World, Reason));
	TestFalse(TEXT("Failure identifies the missing progress"), Reason.IsEmpty());
	FCountingGraph Previous;
	if (!Previous.Build()) return false;
	auto* Live = Previous.Start(Game);
	if (!Live) return false;
	Live->SetCurrentElements(1);
	TestFalse(TEXT("Reject incomplete data before replacing an active session"), API::TryApplyQuestSnapshot(Game.World, Data, false));
	TestTrue(TEXT("Rejecting a damaged slot preserves the previous objective and progress"),
		Previous.Get(Game) == Live && Live->GetCurrentElements() == 1);
	return !HasAnyErrors();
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestReplyLifetimeTest, "SimpleQuest.Ownership.ReplyLifetime", QuestCompilePublicationTests::Flags)
bool FQuestReplyLifetimeTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	SetReplay(*Graph.Source.Graph, true);
	if (!Graph.Build()) return false;
	const FQuestWorld Game, Other;
	auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
	auto* Foreign = Other.Instance->GetSubsystem<UQuestManagerSubsystem>();
	for (const bool bReset : {false, true})
	{
		if (!TestNotNull(TEXT("First activation"), Graph.Start(Game))) return false;
		const auto Old = Manager->PrepareCancellation(Graph.Tag);
		if (!TestTrue(TEXT("An activation owns a cancellation"), Old.IsValid())) return false;
		if (bReset) API::ResetQuestState(Game.World);
		else API::EndQuestlineRun(Game.World, Graph.Source.Graph);
		auto* Replacement = Graph.Start(Game);
		if (!TestNotNull(TEXT("Replacement activation"), Replacement)) return false;
		TestFalse(TEXT("Stale reply"), Manager->SubmitReply(Old));
		auto Fresh = Manager->PrepareCancellation(Graph.Tag);
		TestFalse(TEXT("Other game instance"), Foreign->SubmitReply(Fresh));
		TestTrue(TEXT("The current activation survives"), Graph.Get(Game) == Replacement);
		TestTrue(TEXT("Fresh reply accepted"), Manager->SubmitReply(Fresh));
		TestFalse(TEXT("Duplicate reply refused"), Manager->SubmitReply(Fresh));
		TestNull(TEXT("Only fresh reply cancelled the target"), Graph.Get(Game));
		API::ResetQuestState(Game.World);
	}
	return !HasAnyErrors();
}

// T03. Real node/terminal paths, not just the underlying dispatch API.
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestTriggerRebuildTest, "SimpleQuest.Ownership.TriggerProjection", QuestCompilePublicationTests::Flags)
bool FQuestTriggerRebuildTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	const FQuestWorld Game;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	auto* Trigger = SpawnTrigger(*Game.World, FGameplayTagContainer(Graph.Tag));
	FSimpleQuestSaveSnapshot Empty, Live;
	if (API::TryCaptureWithoutAdvancing(Game.World, Empty) != EQuestSnapshotCaptureResult::Captured || !Graph.Start(Game)) return false;
	TestTrue(TEXT("A normal start installs the handles"), Trigger->IsWatchingActivePlacement(Graph.Tag));
	if (API::TryCaptureWithoutAdvancing(Game.World, Live) != EQuestSnapshotCaptureResult::Captured) return false;
	for (int32 Index = 0; Index < 2; ++Index)
	{
		API::RestoreQuestState(Game.World, Empty);
		TestFalse(TEXT("An old subscription cannot survive replacement"), Trigger->IsWatchingActivePlacement(Graph.Tag));
		API::RestoreQuestState(Game.World, Live);
		TestTrue(TEXT("The trigger tracks the restored placement"), Trigger->IsWatchingActivePlacement(Graph.Tag));
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestMissingOwnerTest, "SimpleQuest.Ownership.MissingOwner", QuestCompilePublicationTests::Flags)
bool FQuestMissingOwnerTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const FQuestWorld Game;
	if (!Graph.Start(Game)) return false;
	FSimpleQuestSaveSnapshot Saved, Probe;
	if (API::TryCaptureWithoutAdvancing(Game.World, Saved) != EQuestSnapshotCaptureResult::Captured) return false;
	if (!TestEqual(TEXT("Saved active work"), Saved.RequiredPlacements.Num(), 1)) return false;
	Saved.RequiredPlacements.Reset();
	Saved.RequiredSteps.Reset();
	Saved.ObjectiveStates.Reset();
	API::RestoreQuestState(Game.World, Saved);
	TestTrue(TEXT("Live facts without any responsible placement block capture"),
		API::TryCaptureWithoutAdvancing(Game.World, Probe) != EQuestSnapshotCaptureResult::Captured);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestForeignHoldTest, "SimpleQuest.Ownership.HoldAuthority", QuestCompilePublicationTests::Flags)
bool FQuestForeignHoldTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const FQuestWorld First, Second;
	const auto Mine = API::HoldQuestAdvancement(First.World, Graph.Tag, TEXT("First"), true);
	const auto Theirs = API::HoldQuestAdvancement(Second.World, Graph.Tag, TEXT("Second"), true);
	if (!Mine.IsValid() || !Theirs.IsValid()) return false;
	auto* Other = Second.Instance->GetSubsystem<UQuestManagerSubsystem>();
	API::ReleaseQuestAdvancement(Second.World, Mine);
	TestTrue(TEXT("A hold belongs to the issuing game"), Other->HasOutstandingAdvancement());
	API::ReleaseQuestAdvancement(First.World, Mine);
	API::ReleaseQuestAdvancement(Second.World, Theirs);
	TestFalse(TEXT("Each owner can release its own hold"), Other->HasOutstandingAdvancement());
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRevocationDirectTest, "SimpleQuest.Ownership.DirectCommandsInCleanup", QuestCompilePublicationTests::Flags)
bool FQuestRevocationDirectTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A, B;
	if (!A.Build(UQuestEditingObjectiveProbe::StaticClass()) || !B.Build()) return false;
	const FQuestWorld Game;
	auto* Objective = Cast<UQuestEditingObjectiveProbe>(A.Start(Game));
	auto* Other = B.Start(Game);
	if (!Objective || !Other) return false;
	bool Cleanup = false;
	Objective->OnInterruptedDeactivation = [&]
	{
		Cleanup = true;
		API::EndQuestlineRun(Game.World, B.Source.Graph);
		const auto Hold = API::HoldQuestAdvancement(Game.World, B.Tag, TEXT("Retired"), true);
		TestFalse(TEXT("Retired objective cannot allocate new work"), Hold.IsValid());
	};
	API::DeactivateQuest(Game.World, A.Tag);
	TestTrue(TEXT("Ran cleanup"), Cleanup);
	TestTrue(TEXT("Retirement cannot terminate another run"), B.Get(Game) == Other);
	return !HasAnyErrors();
}

// T05. A successful comparison of two empty exit arrays is not evidence.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestExitVerification, "SimpleQuest.Compile.VerificationOwners", QuestCompilePublicationTests::Flags)
bool FQuestExitVerification::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	auto& Graph = *Source.Graph->QuestlineEdGraph;
	auto* Step = StartFirst(*Source.Graph);
	Step->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	Step->RefreshOutcomePins();
	auto* Fact = AddNode<UQuestlineNode_PrerequisiteFactTag>(Graph);
	Fact->FactTag = Solved;
	auto* Gate = AddNode<UQuestlineNode_PrereqGate>(Graph);
	if (!Wire(Step, Solved.GetTagName(), Gate, TEXT("Enter")) || !Wire(Fact, TEXT("Exit"), Gate, TEXT("Prerequisites"))) return false;
	for (auto* Node : {static_cast<UEdGraphNode*>(Step), static_cast<UEdGraphNode*>(Gate)})
	{
		auto* End = AddNode<UQuestlineNode_Exit>(Graph);
		End->OutcomeTag = Solved;
		if (!Wire(Node, Node == Step ? TEXT("Any Outcome") : TEXT("Forward"), End, TEXT("Outcome"))) return false;
	}
	AssignMissingPlacementIds(*Source.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Source.Graph)) return false;
	const auto Root = Source.Graph->GetIdentityTag();
	const bool Dirty = Source.Package->IsDirty();
	const auto Check = [&](UQuestlineGraph* Model)
	{
		int32 Any = 0, Forward = 0, Named = 0;
		for (const auto& Pair : Model->GetCompiledNodes())
		{
			auto* Node = Pair.Value.Get();
			const auto CheckExit = [&](const FQuestGraphResolution& Exit)
			{
				TestTrue(TEXT("Independent owner and outcome"), Exit.GraphTag == Root && Exit.OutcomeTag == Solved && Exit.PlacementTagName == Root.GetTagName());
			};
			for (const auto& Exit : Node->GetResolvedGraphsOnAnyOutcome()) { ++Any; CheckExit(Exit); }
			for (const auto& Exit : Node->GetResolvedGraphsOnForward()) { ++Forward; CheckExit(Exit); }
			if (const auto* Path = Node->GetNextNodesByPath().Find(Solved.GetTagName())) Named += Path->NodeTags.Num();
		}
		TestEqual(TEXT("One unconditional exit"), Any, 1);
		TestEqual(TEXT("One conditional exit"), Forward, 1);
		TestEqual(TEXT("One named gate edge"), Named, 1);
	};
	Check(Source.Graph);
	int32 Count = 0;
	const auto Copy = QuestGraphStaging::Copy(*Source.Graph);
	if (!Copy || !Compiler.CompileForVerification(*Copy, *Source.Graph)) return false;
	Check(Copy.Get());
	const auto Clean = RenderQuestCompiledModel(*Copy, Count);
	for (const auto& Pair : Copy->GetCompiledNodes())
	{
		auto& Exits = const_cast<TArray<FQuestGraphResolution>&>(Pair.Value->GetResolvedGraphsOnForward());
		if (Exits.Num() == 1) Exits[0].PlacementTagName = TEXT("WrongOwner");
	}
	const auto Corrupt = RenderQuestCompiledModel(*Copy, Count);
	TestTrue(TEXT("Field-specific owner mismatch"), Clean != Corrupt && Corrupt.ContainsByPredicate([](const FString& Row)
		{ return Row.Contains(TEXT("ResolvedGraphsOnForward")) && Row.Contains(TEXT("WrongOwner")); }));
	if (!Compiler.CompileForVerification(*Copy, *Source.Graph)) return false;
	TestTrue(TEXT("Repeat rebuilds the real exit"), Clean == RenderQuestCompiledModel(*Copy, Count));
	TestEqual(TEXT("Inspection preserved author"), Source.Package->IsDirty(), Dirty);

	// Each placement has its own address but resolves the same authored graph.
	QuestTestFixtures::FCompileFixture Parent(*(TEXT("/Temp/") + UniqueName()));
	Parent.Graph->SetQuestlineID(UniqueName());
	auto& ParentGraph = *Parent.Graph->QuestlineEdGraph;
	for (const TCHAR* Label : {TEXT("Left"), TEXT("Right")})
	{
		auto* Link = AddNode<UQuestlineNode_LinkedQuestline>(ParentGraph);
		Link->NodeLabel = FText::FromString(Label);
		Link->LinkedGraph = Source.Graph;
		Link->RebuildOutcomePinsFromLinkedGraph();
		if (!Wire(EntryOf(ParentGraph), TEXT("Entered"), Link, TEXT("Activate"))) return false;
		AssignMissingPlacementIds(*Parent.Graph);
		if (FCString::Strcmp(Label, TEXT("Left")) == 0 && !Compiler.Compile(Parent.Graph)) return false;
	}
	// The root and the referenced asset exist, but the second placement is new.
	const auto Missing = FName(*(Parent.Graph->GetIdentityTag().ToString() + TEXT(".Right.First")));
	const auto Draft = QuestGraphStaging::Copy(*Parent.Graph);
	if (!Draft || !Compiler.CompileForVerification(*Draft, *Parent.Graph)) return false;
	TestTrue(TEXT("Known registered root is insufficient to claim full verification"),
		Draft->GetCompiledNodes().Contains(Missing) && Compiler.VerifiedByNameOnly());
	TestFalse(TEXT("Verification did not publish draft names"), FGameplayTag::RequestGameplayTag(Missing, false).IsValid());
	if (!Compiler.Compile(Parent.Graph)) return false;
	const auto Nested = QuestGraphStaging::Copy(*Parent.Graph);
	if (!Nested || !Compiler.CompileForVerification(*Nested, *Parent.Graph)) return false;
	for (const auto* Model : {Parent.Graph, Nested.Get(), Draft.Get()})
	{
		for (const TCHAR* Label : {TEXT("Left"), TEXT("Right")})
		{
			const auto Placement = Parent.Graph->GetIdentityTag().ToString() + TEXT(".") + Label;
			const auto* Node = Model->GetCompiledNodes().FindRef(FName(*(Placement + TEXT(".First")))).Get();
			if (!TestNotNull(TEXT("Known placed node"), Node)) return false;
			const auto& Routes = Node->GetResolvedGraphsOnAnyOutcome();
			const auto* StepNode = Cast<UQuestStep>(Node);
			const auto* Container = Cast<UQuest>(Model->GetCompiledNodes().FindRef(FName(*Placement)).Get());
			if (!StepNode || !Container) return false;
			const auto Key = FGameplayTag::RequestGameplayTag(FName(*(Placement + TEXT(".First"))));
			const auto Ancestor = FGameplayTag::RequestGameplayTag(FName(*Placement));
			TestEqual(TEXT("Contextual step"), Node->GetContextualTag(), Key);
			TestTrue(TEXT("Alias of the authored component"), Node->GetAssetScopedAliasTags().Contains(
				FGameplayTag::RequestGameplayTag(FName(*(Root.ToString() + TEXT(".First"))))));
			TestTrue(TEXT("Ancestor of the placement"), StepNode->GetAncestorContainerTags().Contains(Ancestor));
			TestTrue(TEXT("Container owns the placed step"), Container->GetInnerStepTags().Contains(Key));
			TestTrue(TEXT("Entry can reach it"), Container->GetReachableStepsForEntry({}, NAME_None).Contains(Key));
			const auto* DefaultPin = Container->GetReachableStepsByActivatePin().Find(NAME_None);
			TestTrue(TEXT("Default pin can reach it"), DefaultPin && DefaultPin->StepTags.Contains(Key));
			TestTrue(TEXT("Placed exit resolves to authored child at the expected address"), Routes.Num() == 1 &&
				Routes[0].PlacementTagName == FName(*Placement) && Routes[0].GraphTag == Root && Routes[0].OutcomeTag == Solved);
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompositeExtension, "SimpleQuest.Ownership.CompositeObjective", QuestCompilePublicationTests::Flags)
bool FQuestCompositeExtension::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using FProbe = UQuestEditingObjectiveProbe;
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	for (bool All : {true,false})
	for (bool Reverse : {true,false})
	{
		FCountingGraph Graph;
		const FQuestWorld Game;
		if (!Graph.Build(FProbe::StaticClass())) return false;
		auto* Root = Cast<FProbe>(Graph.Start(Game));
		if (!Root) return false;
		int32 Parts = 0, Finishes = 0;
		Root->OnPart = [&]
		{
			if (++Parts == (All ? 2 : 1))
			{
				++Finishes;
				Root->SetCurrentElements(2);
				Root->CompleteByAddingProgress(Solved);
			}
		};
		const auto CreatePart = [&]()
		{
			auto* Part = NewObject<FProbe>(Root);
			FQuestObjectiveAuthoredConfig Config;
			Config.NumElementsRequired = 3;
			Part->DispatchOnObjectiveActivated(Config, {}, Graph.Tag);
			Part->OnQuestObjectiveComplete.AddDynamic(Root, &FProbe::PartFinished);
			Part->SetCurrentElements(2);
			Part->OnTriggered = [=] { Part->CompleteByAddingProgress(Solved); };
			TestEqual(TEXT("Live child owns its progress"), Part->GetCurrentElements(), 2);
			return Part;
		};
		auto* A = CreatePart();
		auto* B = CreatePart();
		if (Reverse) Swap(A,B);
		A->DispatchTryCompleteObjective({});
		TestEqual(TEXT("Child receives its own trigger"), A->Triggers, 1);
		TestEqual(TEXT("Parent decides when it is done"), Finishes, All ? 0 : 1);
		B->DispatchTryCompleteObjective({});
		TestEqual(TEXT("Only live children finish"), Parts, All ? 2 : 1);
		TestEqual(TEXT("Parent resolves exactly once"), Finishes, 1);
	}
	// A composite can forward interruption itself or leave it to the framework.
	for (bool Forward : {true, false})
	{
		FCountingGraph Graph;
		const FQuestWorld Game;
		if (!Graph.Build(FProbe::StaticClass())) return false;
		auto* Root = Cast<FProbe>(Graph.Start(Game));
		if (!Root) return false;
		TStrongObjectPtr<FProbe> Child(NewObject<FProbe>(Root));
		Child->DispatchOnObjectiveActivated({}, {}, Graph.Tag);
		TStrongObjectPtr<FProbe> Leaf(NewObject<FProbe>(Child.Get()));
		Leaf->DispatchOnObjectiveActivated({}, {}, Graph.Tag);
		const TWeakObjectPtr<FProbe> WeakLeaf(Leaf.Get());
		auto* Target = Game.World->SpawnActor<AActor>();
		if (!Target) return false;
		Target->SetActorHiddenInGame(true);
		TStrongObjectPtr<FProbe> Effect(NewObject<FProbe>());
		Effect->ApplyTarget = [](UObject* Object, bool Enabled) { CastChecked<AActor>(Object)->SetActorHiddenInGame(!Enabled); };
		Game.Instance->GetSubsystem<UQuestStateSubsystem>()->OnQuestTargetVisibility.AddDynamic(Effect.Get(), &FProbe::RecordTarget);
		Leaf->SetTarget(Target, true);
		TestFalse(TEXT("Grandchild acquired the visible target"), Target->IsHidden());
		int32 LeafStops = 0;
		Leaf->OnInterruptedDeactivation = [&] { ++LeafStops; };
		TStrongObjectPtr<FProbe> Publisher(NewObject<FProbe>());
		Publisher->OnEnableTarget.AddDynamic(Child.Get(), &FProbe::RecordTarget);
		Publisher->SetTarget(Game.World, true);
		Child->OnInterruptedDeactivation = [&]
		{
			Publisher->OnEnableTarget.RemoveDynamic(Child.Get(), &FProbe::RecordTarget);
			Child->DispatchOnObjectiveDeactivated(EQuestObjectiveDeactivationReason::Interrupted);
			TestTrue(TEXT("Re-entry preserves the cleanup context"), Child->GetOwningStepTag() == Graph.Tag &&
				Child->GetDeactivationReason() == EQuestObjectiveDeactivationReason::Interrupted);
		};
		Root->OnEnableTarget.AddDynamic(Root, &FProbe::RecordTarget);
		Root->OnInterruptedDeactivation = [&]
		{
			Child->DispatchTryCompleteObjective({});
			// The extension owns the only reference to a grandchild. It can drop it during cleanup.
			Leaf.Reset();
			CollectGarbage(RF_NoFlags);
			if (Forward) Child->DispatchOnObjectiveDeactivated(Root->GetDeactivationReason());
			Root->SetTarget(Game.World, false);
		};
		USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Graph.Tag);
		Publisher->SetTarget(Game.World, true);
		Root->SetTarget(Game.World, false);
		TestEqual(TEXT("Grandchild survives until its own cleanup"), LeafStops, 1);
		TestTrue(TEXT("Grandchild interrupted exactly once"), WeakLeaf.IsValid() &&
			WeakLeaf->Interruptions == 1 && WeakLeaf->CompletionHooks == 0);
		TestTrue(TEXT("Grandchild released the actor"), Target->IsHidden());
		TestEqual(TEXT("One actual visibility pair"), Effect->TargetTransitions, TArray<bool>{true, false});
		TestEqual(TEXT("Child stops once"), Child->Interruptions, 1);
		TestEqual(TEXT("Child unsubscribed from the publisher"), Child->TargetTransitions, TArray<bool>{true});
		TestEqual(TEXT("Gameplay already revoked during parent cleanup"), Child->Triggers, 0);
		TestEqual(TEXT("Explicit local disable only during cleanup"), Root->TargetTransitions, TArray<bool>{false});
		CollectGarbage(RF_NoFlags);
		TestFalse(TEXT("The cleanup does not retain parts"), WeakLeaf.IsValid());
	}
	// The child completes first. Its cleanup may overlap its parent's or be forwarded later.
	using EReason = EQuestObjectiveDeactivationReason;
	enum class EOrder { InsideChild, Forwarded, Automatic };
	for (const EOrder Order : {EOrder::InsideChild, EOrder::Forwarded, EOrder::Automatic})
	{
		FCountingGraph Graph;
		const FQuestWorld Game;
		if (!Graph.Build(FProbe::StaticClass())) return false;
		auto* Root = Cast<FProbe>(Graph.Start(Game));
		if (!Root) return false;
		TStrongObjectPtr<FProbe> Child(NewObject<FProbe>(Root));
		FQuestObjectiveAuthoredConfig One;
		One.NumElementsRequired = 1;
		Child->DispatchOnObjectiveActivated(One, {}, Graph.Tag);
		TStrongObjectPtr<FProbe> Leaf(NewObject<FProbe>(Child.Get()));
		Leaf->DispatchOnObjectiveActivated({}, {}, Graph.Tag);
		TStrongObjectPtr<FProbe> Sibling(NewObject<FProbe>(Root));
		Sibling->DispatchOnObjectiveActivated(One, {}, Graph.Tag);
		Child->OnCompletedDeactivation = [&]
		{
			if (Order == EOrder::InsideChild)
			{
				Root->SetCurrentElements(2);
				Root->CompleteByAddingProgress(Solved);
				TestTrue(TEXT("Nested completion retired the tree before forwarding"),
					Root->CompletionHooks == 1 && Root->IsReleased() && Child->IsReleased() && Leaf->IsReleased());
			}
			Leaf->DispatchOnObjectiveDeactivated(Child->GetDeactivationReason());
		};
		Root->OnCompletedDeactivation = [&] { USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Graph.Source.Graph); };
		if (Order == EOrder::Forwarded)
			Root->OnInterruptedDeactivation = [&] { Child->DispatchOnObjectiveDeactivated(EReason::Completed); };
		Child->CompleteByAddingProgress(Solved);
		if (!TestTrue(TEXT("The part committed its result first"), Child->HasCompleted())) return false;
		if (Order == EOrder::InsideChild) Child->DispatchOnObjectiveDeactivated(EReason::Completed);
		else USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Graph.Tag);
		TestEqual(TEXT("Parent cleanup preserves a completed part's reason"), Child->CompletionHooks, 1);
		TestEqual(TEXT("A nested stop preserves the pending handoff to the leaf"), Leaf->CompletionHooks, 1);
		TestEqual(TEXT("Only parent interruption stops the unfinished sibling"), Sibling->Interruptions, Order == EOrder::InsideChild ? 0 : 1);
		TestEqual(TEXT("No fabricated sibling completion"), Sibling->CompletionHooks, 0);
		TestEqual(TEXT("No spurious interruption"), Child->Interruptions + Leaf->Interruptions, 0);
	}
	// A delayed reply may keep a child alive across a replacement and GC.
	for (bool Restore : {false, true})
	{
		FCountingGraph Graph;
		const FQuestWorld Game;
		if (!Graph.Build(FProbe::StaticClass())) return false;
		auto* Root = Graph.Start(Game);
		if (!Root) return false;
		const auto Snapshot = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
		TStrongObjectPtr<FProbe> Child(NewObject<FProbe>(Root));
		FQuestObjectiveAuthoredConfig Config;
		Config.NumElementsRequired = 3;
		Child->DispatchOnObjectiveActivated(Config, {}, Graph.Tag);
		Child->SetCurrentElements(2);
		Child->OnEnableTarget.AddDynamic(Child.Get(), &FProbe::RecordTarget);
		Child->SetTarget(Game.World, true);
		Child->OnTriggered = [&]
		{
			if (Restore)
			{
				TestTrue(TEXT("Nested restore accepted"), USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Game.World, Snapshot));
				USimpleQuestBlueprintLibrary::RestoreQuestGraphs(Game.World);
				FString Failure;
				TestFalse(TEXT("Replacement waits for the old callback to unwind"),
					USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(Game.World, Failure));
			}
			else
			{
				USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
				Graph.Start(Game);
			}
			Child->CompleteByAddingProgress(Solved);
		};
		Child->DispatchTryCompleteObjective({});
		FString Failure;
		if (Restore) TestTrue(TEXT("Ready after unwind"), USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(Game.World, Failure));
		CollectGarbage(RF_NoFlags);
		Child->DispatchTryCompleteObjective({});
		Child->SetTarget(Game.World, true);
		TestEqual(TEXT("Cancelled child only releases its target"), Child->TargetTransitions, TArray<bool>{true, false});
		TestTrue(TEXT("Late child cannot progress"), Child->Triggers == 1 && Child->GetCurrentElements() == 2);
		auto* NewRoot = Cast<FProbe>(Graph.Get(Game));
		if (!TestTrue(TEXT("Replacement retained"), NewRoot && NewRoot != Root && !NewRoot->HasCompleted())) return false;
		NewRoot->DispatchTryCompleteObjective({});
		TestEqual(TEXT("Replacement still receives input"), NewRoot->Triggers, 1);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestExtensionRegistration, "SimpleQuest.Ownership.MixedRegistration", QuestCompilePublicationTests::Flags)
bool FQuestExtensionRegistration::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	for (bool ExternalFirst : {true, false})
	{
		const FQuestWorld Game;
		FCountingGraph Graph;
		if (!Graph.Build()) return false;
		auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		auto* External = NewObject<UCountingQuestObjective>(Game.World->SpawnActor<AActor>());
		if (ExternalFirst) State->RegisterActiveObjective(External,{Graph.Tag});
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Graph.Source.Graph);
		auto* Live = State->GetObjectiveAtPlacement(Graph.Tag);
		if (!Live) return false;
		if (!ExternalFirst) State->RegisterActiveObjective(External,{Graph.Tag});
		TestTrue(TEXT("Public lookup follows registration order"), Graph.Get(Game) == (ExternalFirst ? Live : External));
		State->UnregisterActiveObjective(External);
		TestTrue(TEXT("Removal never revives displaced registrations"), Graph.Get(Game) == (ExternalFirst ? Live : nullptr));
		TestTrue(TEXT("Step retains its exact activation"), State->GetObjectiveAtPlacement(Graph.Tag) == Live);
	}
	return !HasAnyErrors();
}

// T02. Two distinct activations may highlight the same actor or class.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestTargetLeaseTest, "SimpleQuest.Ownership.TargetLifetime", QuestCompilePublicationTests::Flags)
bool FQuestTargetLeaseTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	{
		const FQuestWorld Game;
		auto* Target = Game.World->SpawnActor<AActor>();
		auto* Owner = NewObject<UQuestEditingObjectiveProbe>(Target);
		auto* Early = NewObject<UQuestEditingObjectiveProbe>(Target);
		auto* Late = NewObject<UQuestEditingObjectiveProbe>(Target);
		Owner->OnEnableTarget.AddDynamic(Early, &UQuestEditingObjectiveProbe::RecordTarget);
		Owner->SetTarget(Target, true);
		Owner->OnEnableTarget.RemoveDynamic(Early, &UQuestEditingObjectiveProbe::RecordTarget);
		Owner->OnEnableTarget.AddDynamic(Late, &UQuestEditingObjectiveProbe::RecordTarget);
		Owner->SetTarget(Target, false);
		TestEqual(TEXT("Removed handler stays removed"), Early->TargetTransitions, TArray<bool>{true});
		TestEqual(TEXT("Replacement receives release"), Late->TargetTransitions, TArray<bool>{false});
	}
	// T05. The original self-bound observer can expire before the last owner releases.
	for (bool WithHUD : {false, true})
	{
		const FQuestWorld Game;
		auto* Target = Game.World->SpawnActor<AActor>();
		TStrongObjectPtr<UQuestEditingObjectiveProbe> First(NewObject<UQuestEditingObjectiveProbe>(Target));
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Last(NewObject<UQuestEditingObjectiveProbe>(Target));
		TStrongObjectPtr<UQuestEditingObjectiveProbe> HUD(NewObject<UQuestEditingObjectiveProbe>());
		auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		Target->SetActorHiddenInGame(true);
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Effect(NewObject<UQuestEditingObjectiveProbe>());
		Effect->ApplyTarget = [](UObject* Object, bool Enabled) { CastChecked<AActor>(Object)->SetActorHiddenInGame(!Enabled); };
		State->OnQuestTargetVisibility.AddDynamic(Effect.Get(), &UQuestEditingObjectiveProbe::RecordTarget);
		if (WithHUD) State->OnQuestTargetVisibility.AddDynamic(HUD.Get(), &UQuestEditingObjectiveProbe::RecordTarget);
		for (auto* Owner : {First.Get(), Last.Get()})
		{
			Owner->OnEnableTarget.AddDynamic(Owner, &UQuestEditingObjectiveProbe::RecordTarget);
			Owner->SetTarget(Target, true);
		}
		First->SetTarget(Target, false);
		TestEqual(TEXT("One initial enable"), Effect->TargetTransitions, TArray<bool>{true});
		TestEqual(TEXT("First receives local pair"), First->TargetTransitions, TArray<bool>{true, false});
		TestEqual(TEXT("Second receives its own enable"), Last->TargetTransitions, TArray<bool>{true});
		TWeakObjectPtr<UQuestEditingObjectiveProbe> Released(First.Get());
		First.Reset();
		CollectGarbage(RF_NoFlags);
		TestFalse(TEXT("A lease cannot retain a retired owner"), Released.IsValid());
		TestFalse(TEXT("The shared actor remains visible across GC"), Target->IsHidden());
		Last->SetTarget(Target, false);
		TestTrue(TEXT("The last release hides the actor even with an independent observer"), Target->IsHidden());
		if (WithHUD) TestEqual(TEXT("Observer receives exactly one pair"), HUD->TargetTransitions, TArray<bool>{true, false});
		TestEqual(TEXT("Live owner disables after original observer expires"), Last->TargetTransitions, TArray<bool>{true,false});
		TestEqual(TEXT("One physical pair across GC"), Effect->TargetTransitions, TArray<bool>{true,false});
		Effect->OnTargetReleased = [&] { Last->SetTarget(Target,true); };
		Last->SetTarget(Target,true);
		Last->SetTarget(Target,false);
		TestFalse(TEXT("Reacquisition in release wins"), Target->IsHidden());
		Last->SetTarget(Target,false);
		TestTrue(TEXT("Reacquired owner releases"), Target->IsHidden());
	}
	enum class EClaims { Single, SharedObserver, DistinctObservers, SilentFirst, SilentLast };
	for (const auto Claims : {EClaims::Single, EClaims::SharedObserver, EClaims::DistinctObservers, EClaims::SilentFirst, EClaims::SilentLast})
	for (bool ByClass : {false, true})
	for (bool Reverse : {false, true})
	{
		FCountingGraph A, B;
		if (!A.Build(UQuestEditingObjectiveProbe::StaticClass()) || !B.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
		const FQuestWorld Game;
		UObject* Target = ByClass ? static_cast<UObject*>(AActor::StaticClass()) : Game.World->SpawnActor<AActor>();
		const bool Shared = Claims != EClaims::Single;
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Sink(NewObject<UQuestEditingObjectiveProbe>());
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Peer(NewObject<UQuestEditingObjectiveProbe>());
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Effect(NewObject<UQuestEditingObjectiveProbe>());
		Game.Instance->GetSubsystem<UQuestStateSubsystem>()->OnQuestTargetVisibility.AddDynamic(
			Effect.Get(), &UQuestEditingObjectiveProbe::RecordTarget);
		const auto Begin = [&](FCountingGraph& Graph)
		{
			auto* Owner = Cast<UQuestEditingObjectiveProbe>(Graph.Start(Game));
			if (Owner)
			{
				auto* Observer = Claims == EClaims::DistinctObservers && &Graph == &B ? Peer.Get() : Sink.Get();
				const bool Silent = (Claims == EClaims::SilentFirst && &Graph == &A) || (Claims == EClaims::SilentLast && &Graph == &B);
				if (!Silent) Owner->OnEnableTarget.AddDynamic(Observer, &UQuestEditingObjectiveProbe::RecordTarget);
				if (!Silent) Owner->OnInterruptedDeactivation = [=] { Owner->SetTarget(Target, false); };
				Owner->SetTarget(Target, true);
			}
			return Owner;
		};
		auto* First = Begin(A);
		auto* Other = Shared ? Begin(B) : nullptr;
		if (!First || !Target || (Shared && !Other)) return false;
		TestEqual(TEXT("One physical enable"), Effect->TargetTransitions, TArray<bool>{true});
		const bool OtherFirst = Shared && Reverse;
		API::DeactivateQuest(Game.World, OtherFirst ? B.Tag : A.Tag);
		auto* Retired = OtherFirst ? Other : First;
		TestEqual(TEXT("One interrupt"), Retired->Interruptions, 1);
		Retired->SetTarget(Target, false);
		Retired->SetTarget(Target, true);
		if (Shared)
		{
			TestEqual(TEXT("A surviving owner keeps its highlight"), Effect->TargetTransitions, TArray<bool>{true});
			API::DeactivateQuest(Game.World, OtherFirst ? A.Tag : B.Tag);
		}
		TestTrue(TEXT("Actual target, including classes"), Sink->LastTarget == Target);
		TestEqual(TEXT("Exactly one disable on final teardown"), Effect->TargetTransitions, TArray<bool>{true, false});
		TestEqual(TEXT("Every local registration receives its pair"), Sink->TargetTransitions,
			Claims == EClaims::SharedObserver ? TArray<bool>{true,true,false,false} : TArray<bool>{true,false});
		TestEqual(TEXT("Distinct listeners receive independent pairs"), Peer->TargetTransitions,
			Claims == EClaims::DistinctObservers ? TArray<bool>{true,false} : TArray<bool>{});
	}
	// An author can replace the run from a completion hook. Both runs drive the same HUD.
	for (bool InterruptPart : {false, true})
	{
		FCountingGraph Graph;
		const FQuestWorld Game;
		using FProbe = UQuestEditingObjectiveProbe;
		if (!Graph.Build(FProbe::StaticClass())) return false;
		TStrongObjectPtr<FProbe> Old(Cast<FProbe>(Graph.Start(Game)));
		TStrongObjectPtr<FProbe> HUD(NewObject<FProbe>());
		if (!Old) return false;
		TStrongObjectPtr<FProbe> Child(NewObject<FProbe>(Old.Get()));
		Child->DispatchOnObjectiveActivated({}, {}, Graph.Tag);
		int32 ChildStops = 0;
		Child->OnEnableTarget.AddDynamic(HUD.Get(), &FProbe::RecordTarget);
		const auto StopPart = [&]
		{
			++ChildStops;
			Child->SetTarget(Game.World, false);
			Child->DispatchTryCompleteObjective({});
			API::DeactivateQuest(Game.World, Graph.Tag);
		};
		Child->OnCompletedDeactivation = StopPart;
		Child->OnInterruptedDeactivation = StopPart;
		Old->OnEnableTarget.AddDynamic(HUD.Get(), &FProbe::RecordTarget);
		Old->SetTarget(Game.World, true);
		Old->OnCompletedDeactivation = [&]
		{
			API::ResetQuestState(Game.World);
			auto* Current = Cast<FProbe>(Graph.Start(Game));
			if (!TestTrue(TEXT("Replaced during completion"), Current && Current != Old.Get() && Old->IsReleased())) return;
			Current->OnEnableTarget.AddDynamic(HUD.Get(), &FProbe::RecordTarget);
			Current->SetTarget(Game.World, true);
			Child->DispatchOnObjectiveDeactivated(InterruptPart ?
				EQuestObjectiveDeactivationReason::Interrupted : Old->GetDeactivationReason());
			TestTrue(TEXT("Retired child cannot end the replacement"), Graph.Get(Game) == Current);
			TestEqual(TEXT("Retired child cannot consume a trigger"), Child->Triggers, 0);
			Old->SetTarget(Game.World, false);
		};
		Old->SetCurrentElements(2);
		Old->CompleteByAddingProgress(FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")));
		TestEqual(TEXT("Forwarded reason is preserved exactly once"), Child->CompletionHooks, InterruptPart ? 0 : 1);
		TestEqual(TEXT("Only an explicit interruption cancels the part"), Child->Interruptions, InterruptPart ? 1 : 0);
		TestEqual(TEXT("Parent can finish forwarding cleanup after replacement"), ChildStops, 1);
		TestEqual(TEXT("Old callback cannot hide the replacement"), HUD->TargetTransitions, TArray<bool>{true, false, true});
	}
	// Completing a step keeps its objective alive until the end of the frame.
	FCountingGraph Replay;
	SetReplay(*Replay.Source.Graph, true);
	if (!Replay.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
	const FQuestWorld Game;
	auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
	TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Replay.Tag, Observer.Get(),
		&UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	auto* First = Cast<UQuestEditingObjectiveProbe>(Replay.Start(Game));
	if (!First) return false;
	TStrongObjectPtr<UQuestEditingObjectiveProbe> Listener(NewObject<UQuestEditingObjectiveProbe>());
	First->OnEnableTarget.AddDynamic(Listener.Get(), &UQuestEditingObjectiveProbe::RecordTarget);
	First->SetTarget(Game.World, true);
	bool Cancelled = false;
	Listener->OnTargetReleased = [&] { Cancelled = Manager->SubmitReply(Observer->LastStarted.Cancellation); };
	First->SetCurrentElements(2);
	if (!First->CompleteByAddingProgress(FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")))) return false;
	const auto Before = UQuestEditingObjectiveProbe::Activations;
	API::ActivateQuest(Game.World, Replay.Tag, {}, false);
	Listener->OnTargetReleased = nullptr;
	TestEqual(TEXT("A second start was issued in the same frame"), Observer->Starts, 2);
	TestTrue(TEXT("Accepted the new activation's own cancellation"), Cancelled);
	TestEqual(TEXT("Release callback ran for the actual target"), Listener->TargetTransitions, TArray<bool>{true, false});
	TestEqual(TEXT("Cancelled activation does not invoke author code"), UQuestEditingObjectiveProbe::Activations, Before);
	TestFalse(TEXT("No live fact after cancellation"), API::IsQuestLive(Game.World, Replay.Tag));
	TestNull(TEXT("No objective after accepted cancellation"), Replay.Get(Game));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRuleCycleTest, "SimpleQuest.Ownership.RuleCycle", QuestCompilePublicationTests::Flags)
bool FQuestRuleCycleTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph A, B;
	if (!A.Build() || !B.Build()) return false;
	FGameplayTag Left, Right, External;
	const FString Prefix = TEXT("SimpleQuest.Automation.") + UniqueName();
	const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"),
		{{Left, *(Prefix + TEXT(".Left"))}, {Right, *(Prefix + TEXT(".Right"))}, {External, *(Prefix + TEXT(".Input"))}});
	// Simulate independently cooked definitions. Neither asset alone contains a cycle.
	auto Install = [](UQuestlineGraph& Definition, FGameplayTag Output, FGameplayTag Input)
	{
		auto* Rule = NewObject<UQuestPrereqRuleNode>(&Definition);
		*FindFProperty<FStructProperty>(Rule->GetClass(), TEXT("GroupTag"))->ContainerPtrToValuePtr<FGameplayTag>(Rule) = Output;
		auto& Expression = *FindFProperty<FStructProperty>(Rule->GetClass(), TEXT("Expression"))->ContainerPtrToValuePtr<FPrerequisiteExpression>(Rule);
		Expression.RootIndex = Expression.AddFactLeaf(Input);
		using FNodes = TMap<FName, TObjectPtr<UQuestNodeBase>>;
		auto* Nodes = FindFProperty<FMapProperty>(Definition.GetClass(), TEXT("CompiledNodes"))->ContainerPtrToValuePtr<FNodes>(&Definition);
		Nodes->Add(Output.GetTagName(), Rule);
	};
	Install(*A.Source.Graph, Left, Right);
	Install(*B.Source.Graph, Right, Left);
	const FQuestWorld Game;
	if (!TestNotNull(TEXT("First dependency is acyclic"), A.Start(Game))) return false;
	TestNull(TEXT("A cross-root cycle is rejected before its first live step"), B.Start(Game));
	TestNotNull(TEXT("A rejected graph leaves the first root live"), A.Get(Game));
	Install(*B.Source.Graph, Right, External);
	const FQuestWorld Fresh;
	if (!A.Start(Fresh) || !B.Start(Fresh)) return false;
	auto* Facts = Fresh.Instance->GetSubsystem<UWorldStateSubsystem>();
	Facts->AddFact(External);
	TestTrue(TEXT("Acyclic rules still propagate"), Facts->HasFact(Left));
	Facts->RemoveFact(External);
	TestFalse(TEXT("Removing an input withdraws the derived fact"), Facts->HasFact(Left));
	return !HasAnyErrors();
}

namespace QuestBoundaryProbes
{
	template<typename T> constexpr bool CanActivate = requires(T& Value) { Value.Activate(FGameplayTag{}); };
	template<typename T> constexpr bool CanInjectOutcome = requires(T& Value) { Value.OnQuestObjectiveComplete.Broadcast(FGameplayTag{}, NAME_None); };
	template<typename T> constexpr bool CanInterrupt = requires(T& Value) { Value.MarkReleased(); };
	template<typename T> constexpr bool CanRewriteActivation = requires(T& Value) { Value.ReceivedRuntimeContext = FQuestObjectiveRuntimeContext{}; };
	template<typename T> constexpr bool CanReplace = requires(T& Value) { Value.ReplaceRegistry(FSimpleQuestSaveSnapshot{}); };
	template<typename T> constexpr bool CanReplaceHolds = requires(T& Value) { Value.ActiveHolds.Reset(); };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestOwnerAccessTest, "SimpleQuest.Ownership.Access", QuestCompilePublicationTests::Flags)
bool FQuestOwnerAccessTest::RunTest(const FString&)
{
	using namespace QuestBoundaryProbes;
	// Original SimpleQuest permits these C++ expressions. Verify the actual ownership
	// boundary below instead of relying on the access specifier for enforcement.
	TestTrue(TEXT("The extension API supports activation"), CanActivate<UQuestNodeBase> && CanActivate<UQuestStep>);
	TestTrue(TEXT("Public completion notifications remain available"), CanInjectOutcome<UQuestObjective>);
	TestTrue(TEXT("A caller can release its objective"), CanInterrupt<UQuestObjective>);
	TestTrue(TEXT("Runtime input remains writable by trusted extensions"), CanRewriteActivation<UQuestStep>);
	TestFalse(TEXT("Registry writes are private"), CanReplace<UQuestStateSubsystem>);
	TestFalse(TEXT("Holds are private"), CanReplaceHolds<UQuestManagerSubsystem>);

	using namespace QuestCompilePublicationTests;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const FQuestWorld Game;
	auto* Objective = Graph.Start(Game);
	if (!TestNotNull(TEXT("Control objective"), Objective)) return false;
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	Objective->OnQuestObjectiveComplete.Broadcast(Solved, NAME_None);
	if (!TestTrue(TEXT("Public notification cannot forge the manager's outcome"),
		Graph.Get(Game) == Objective && State->GetResolutionCount(Graph.Tag) == 0)) return false;
	Objective->OnQuestObjectiveComplete.Clear();
	CastChecked<UQuestStep>(Objective->GetOuter())->OnNodeCompleted.Unbind();
	if (!CompleteInstance(Objective, Solved)) return false;
	TestEqual(TEXT("Extension bindings cannot displace the real completion"), State->GetResolutionCount(Graph.Tag), 1);

	FCountingGraph Legacy;
	if (!Legacy.Build()) return false;
	auto* Started = Legacy.Start(Game);
	if (!TestNotNull(TEXT("Second native step"), Started)) return false;
	auto* Emitter = CastChecked<UQuestStep>(Started->GetOuter());
	Emitter->OnNodeCompleted.ExecuteIfBound(Emitter, Solved, Solved.GetTagName());
	TestEqual(TEXT("The original native node output still reaches the manager"), State->GetResolutionCount(Legacy.Tag), 1);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPendingFactTest, "SimpleQuest.Ownership.IndependentProjection", QuestCompilePublicationTests::Flags)
bool FQuestPendingFactTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	// Simulate a separate module reserving the namespace before quests initialize.
	// Filter by this game's outer so another PIE instance is never a participant.
	using API = USimpleQuestBlueprintLibrary;
	const auto Shared = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	{
		TStrongObjectPtr<UGameInstance> Contender(NewObject<UGameInstance>(GEngine));
		FGuid Other;
		const auto Reservation = FCoreUObjectDelegates::OnObjectConstructed.AddLambda(
			[Outer = Contender.Get(), &Other](UObject* Object)
			{
				if (!IsInGameThread() || !Object || Object->GetOuter() != Outer) return;
				if (auto* Facts = Cast<UWorldStateSubsystem>(Object))
					Other = Facts->ReserveProjection(FQuestTagComposer::StateNamespace);
			});
		AddExpectedError(TEXT("for quests. A world writer already owns an overlapping namespace."), EAutomationExpectedErrorFlags::Contains, 1);
		Contender->InitializeStandalone();
		FCoreUObjectDelegates::OnObjectConstructed.Remove(Reservation);
		auto* Context = Contender->GetWorld();
		ON_SCOPE_EXIT
		{
			Contender->Shutdown();
			GEngine->DestroyWorldContext(Context);
			Context->DestroyWorld(false);
		};
		auto* Registry = Contender->GetSubsystem<UQuestStateSubsystem>();
		auto* Facts = Contender->GetSubsystem<UWorldStateSubsystem>();
		if (!TestTrue(TEXT("The other module registered first"), Other.IsValid() && Registry && Facts)) return false;
		Facts->AddFact(Shared);
		const auto Session = Registry->GetSessionGeneration();
		int32 Changes = 0;
		const auto Watch = Facts->OnAnyFactChanged.AddLambda([&Changes] { ++Changes; });
		API::ResetQuestState(Context);
		TestFalse(TEXT("A failed reservation refuses Apply"), API::TryApplyQuestSnapshot(Context, FSimpleQuestSaveSnapshot{}));
		Facts->OnAnyFactChanged.Remove(Watch);
		TestEqual(TEXT("No session replacement"), Registry->GetSessionGeneration(), Session);
		TestEqual(TEXT("No changes were published"), Changes, 0);
		TestEqual(TEXT("Shared progress survives both requests"), Facts->GetFactValue(Shared), 1);
	}

	const FQuestWorld Game;
	auto* World = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	const FString Prefix = TEXT("SimpleQuest.Automation.") + UniqueName() + TEXT(".");
	FGameplayTag Tag;
	const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"), {{Tag, *(Prefix + TEXT("Live"))}});
	const auto Writer = World->ReserveProjection(Prefix);
	if (!Writer.IsValid()) return false;
	TStrongObjectPtr<UQuestEditingStartObserver> Listener(NewObject<UQuestEditingStartObserver>());
	bool Observed = false;
	Listener->FirstStart = [&] { Observed = true; };
	Signals->SubscribeMessage(Tag, Listener.Get(), &UQuestEditingStartObserver::ObserveFact, FSignalRoutingDefaults::ExactOnly);
	{
		UWorldStateSubsystem::FProjectionBatch Commit(World, Writer);
		World->CommitProjection(Writer, {Tag}, 1);
		World->RestoreFacts({});
		TestFalse(TEXT("No early publication"), Observed);
	}
	TestTrue(TEXT("Unrelated restore preserves the value"), World->HasFact(Tag));
	TestTrue(TEXT("Unrelated restore also preserves its delivery"), Observed);
	for (const auto& Conflict : {Prefix, Prefix + TEXT("Child."), FString(TEXT("SimpleQuest.Automation."))})
	{
		World->RestoreFacts({{Shared, 2}});
		const auto FailedWriter = World->ReserveProjection(Conflict);
		TestFalse(TEXT("Conflicting registration is rejected"), FailedWriter.IsValid());
		for (const auto Rejected : {FailedWriter, FGuid::NewGuid()})
		{
			World->RestoreProjection(Rejected, {});
			TestEqual(TEXT("A rejected writer cannot clear shared progress"), World->GetFactValue(Shared), 2);
			World->RestoreSnapshot(Rejected, {{Shared, 5}});
			TestEqual(TEXT("A rejected writer cannot replace the shared snapshot"), World->GetFactValue(Shared), 2);
			TestEqual(TEXT("The registered owner's contribution survives"), World->GetFactValue(Tag), 1);
		}
	}
	World->RestoreFacts({});
	TestFalse(TEXT("The shared restore API still owns shared facts"), World->HasFact(Shared));
	World->AddFact(Shared);
	FSimpleQuestSaveSnapshot Checkpoint;
	if (!TestEqual(TEXT("Capture with independent writers"), USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Checkpoint),
		EQuestSnapshotCaptureResult::Captured)) return false;
	USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
	TestTrue(TEXT("Quest reset preserves both neighbours"), World->HasFact(Shared) && World->HasFact(Tag));
	World->ClearFact(Shared);
	World->CommitProjection(Writer, {Tag}, 1);
	if (!RestoreChecked(*this, Game.World, Checkpoint)) return false;
	TestTrue(TEXT("Load replaces shared facts but preserves the other writer's current contribution"),
		World->GetFactValue(Shared) == 1 && World->GetFactValue(Tag) == 2);
	return !HasAnyErrors();
}

// T07. A quest reset does not own shared facts or a different producer's in-flight event.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestFactOwnershipTest, "SimpleQuest.Ownership.FactDelivery", QuestCompilePublicationTests::Flags)
bool FQuestFactOwnershipTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	const auto Shared = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const auto Owned = FQuestTagComposer::ResolveStateFactTag(Graph.Tag, EQuestStateLeaf::Blocked);
	if (!Owned.IsValid()) return false;
	for (bool External : {false,true})
	for (bool Remove : {false,true})
	for (bool Reverse : {false,true})
	{
		const FQuestWorld Game;
		auto* World = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
		const auto Tag = External ? Shared : Owned;
		const auto Add = [&] { if (External) World->AddFact(Tag); else API::SetQuestBlocked(Game.World, Graph.Tag, {}, false); };
		if (Remove) Add();
		TStrongObjectPtr<UQuestEditingStartObserver> A(NewObject<UQuestEditingStartObserver>()), B(NewObject<UQuestEditingStartObserver>());
		int32 Delivered[2] = {};
		for (int32 Index : {0,1})
		{
			auto* Sink = (Index == int32(Reverse)) ? A.Get() : B.Get();
			Sink->FirstStart = [&,Index]
			{
				++Delivered[Index];
				if (Index == 0) API::ResetQuestState(Game.World);
			};
			if (Remove) Signals->SubscribeMessage(Tag, Sink, &UQuestEditingStartObserver::ObserveFactRemoved, FSignalRoutingDefaults::ExactOnly);
			else Signals->SubscribeMessage(Tag, Sink, &UQuestEditingStartObserver::ObserveFact, FSignalRoutingDefaults::ExactOnly);
		}
		if (!Remove) Add();
		else if (External) World->RemoveFact(Tag);
		else API::ClearQuestBlocked(Game.World, Graph.Tag);
		TestEqual(TEXT("First listener resets the session"), Delivered[0], 1);
		TestEqual(TEXT("Only delivery for the replaced owner stops"), Delivered[1], External ? 1 : 0);
		TestEqual(TEXT("Reset keeps unrelated data"), World->HasFact(Shared), External && !Remove);
	}
	const FQuestWorld Game;
	auto* World = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	const auto Base = TEXT("SimpleQuest.Automation.") + UniqueName();
	FGameplayTag A, A2, B, Common;
	const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"), {
		{A, *(Base+TEXT(".First.One"))},{A2, *(Base+TEXT(".First.Two"))},
		{B, *(Base+TEXT(".Second.One"))},{Common, *(Base+TEXT(".Common"))}});
	const auto Owner = World->ReserveProjection(Base + TEXT(".First."));
	const auto Other = World->ReserveProjection(Base + TEXT(".Second."));
	World->CommitProjection(Owner, {A,A2}, 1);
	World->CommitProjection(Other, {B}, 1);
	World->AddFact(Common);
	TStrongObjectPtr<UQuestEditingStartObserver> Sink(NewObject<UQuestEditingStartObserver>());
	const auto RootTag = A.RequestDirectParent().RequestDirectParent();
	auto Handle = Signals->SubscribeMessage(RootTag, Sink.Get(), &UQuestEditingStartObserver::ObserveFact);
	TArray<FGameplayTag> Seen;
	World->ReplayFacts(RootTag, FSignalRoutingDefaults::HierarchicalSubscribe, Handle, [&](FGameplayTag Key)
	{
		Seen.Add(Key);
		if (Seen.Num() == 1) World->RestoreProjection(Owner, {{A,2},{A2,2}});
	});
	TestTrue(TEXT("Replay skips replaced keys but keeps all independent keys"),
		Seen.Num() && Seen.Contains(B) && Seen.Contains(Common) && Seen.Num() == ((Seen[0] == A || Seen[0] == A2) ? 3 : 2));
	TestEqual(TEXT("Other writer preserved"), World->GetFactValue(B), 1);
	TestEqual(TEXT("Unreserved fact preserved"), World->GetFactValue(Common), 1);
	Seen.Reset();
	World->ReplayFacts(RootTag, FSignalRoutingDefaults::HierarchicalSubscribe, Handle, [&](FGameplayTag Key)
	{
		Seen.Add(Key);
		Signals->UnsubscribeFromChannel(RootTag, Sink.Get());
	});
	TestEqual(TEXT("Unsubscribed replay stops"), Seen.Num(), 1);
	World->RestoreFacts({});
	TestTrue(TEXT("Full shared load respects projections"), !World->HasFact(Common) && World->HasFact(B) && World->HasFact(A));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestReplyModelTest, "SimpleQuest.Ownership.ReplyTrace", QuestCompilePublicationTests::Flags)
bool FQuestReplyModelTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A, B;
	SetReplay(*A.Source.Graph,true);
	SetReplay(*B.Source.Graph,true);
	if (!A.Build() || !B.Build()) return false;
	const FQuestWorld Game;
	const TStrongObjectPtr<UWorld> PinnedWorld(Game.World);
	const TStrongObjectPtr<UQuestlineGraph> RootA(A.Source.Graph), RootB(B.Source.Graph);
	auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
	auto* Function = Manager->FindFunction(TEXT("SubmitReply"));
	if (!Function || !Function->HasAnyFunctionFlags(FUNC_BlueprintCallable)) return false;
	const auto* Argument = FindFProperty<FStructProperty>(Function, TEXT("Ticket"));
	const auto* Result = CastField<FBoolProperty>(Function->GetReturnProperty());
	if (!Argument || !Result) return false;
	const auto ReturnBP = [&](const FQuestCommandTicket& Reply)
	{
		FStructOnScope Params(Function);
		*Argument->ContainerPtrToValuePtr<FQuestCommandTicket>(Params.GetStructMemory()) = Reply;
		Manager->ProcessEvent(Function, Params.GetStructMemory());
		return Result->GetPropertyValue_InContainer(Params.GetStructMemory());
	};

	// Tiny independent model. Each actor gets an outstanding answer. An end revokes one, a reset revokes both.
	for (int32 Mask = 0; Mask != 8; ++Mask)
	{
		API::ResetQuestState(Game.World);
		if (!A.Start(Game) || !B.Start(Game)) return false;
		const FQuestCommandTicket Replies[] = {Manager->PrepareCancellation(A.Tag), Manager->PrepareCancellation(B.Tag)};
		const bool Reset = (Mask & 4) != 0;
		if (Reset) API::ResetQuestState(Game.World);
		else
		{
			if (Mask & 1) API::EndQuestlineRun(Game.World, A.Source.Graph);
			if (Mask & 2) API::EndQuestlineRun(Game.World, B.Source.Graph);
		}
		const bool Replaced[] = {Reset || (Mask & 1), Reset || (Mask & 2)};
		if (Replaced[0] && !A.Start(Game)) return false;
		if (Replaced[1] && !B.Start(Game)) return false;
		if (Mask == 7) CollectGarbage(RF_NoFlags);
		const int32 First = Reset ? 1 : 0;
		for (const int32 Index : {First, 1-First})
		{
			TestEqual(TEXT("BP answer matches its original activation"), ReturnBP(Replies[Index]), !Replaced[Index]);
			TestFalse(TEXT("No replay through C++"), Manager->SubmitReply(Replies[Index]));
		}
		TestEqual(TEXT("A matches the reference model"), A.Get(Game) != nullptr, Replaced[0]);
		TestEqual(TEXT("B matches the reference model"), B.Get(Game) != nullptr, Replaced[1]);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCommandOriginTest, "SimpleQuest.Ownership.GameAdapter", QuestCompilePublicationTests::Flags)
bool FQuestCommandOriginTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A, B;
	if (!A.Build() || !B.Build()) return false;
	const FQuestWorld Game;
	auto* Caller = Game.World->SpawnActor<AActor>();
	const TStrongObjectPtr<UQuestEditingStartObserver> Listener(NewObject<UQuestEditingStartObserver>());
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(A.Tag, Listener.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	if (!A.Start(Game) || !Caller || !Listener->Starts) return false;
	const auto OldReply = Listener->LastStarted;
	auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
	const auto RetiredStart = Manager->PrepareRestart(B.Source.Graph);
	if (!TestTrue(TEXT("A restart was actually issued"), RetiredStart.IsValid())) return false;
	bool Replied = false;
	Game.World->GetTimerManager().SetTimerForNextTick([&]
	{
		API::DeactivateQuest(Game.World, A.Tag, OldReply);
		TestFalse(TEXT("Deferred start belongs to the previous session"), Manager->SubmitReply(RetiredStart));
		Replied = true;
	});
	API::ResetQuestState(Game.World);
	auto* NewObjective = A.Start(Game);
	if (!NewObjective) return false;
	NewObjective->SetCurrentElements(2);
	Game.World->GetTimerManager().Tick(0.01f);
	TestTrue(TEXT("The delayed callback ran"), Replied);
	TestTrue(TEXT("A delayed reply cannot cancel the replacement at 2/3"),
		A.Get(Game) == NewObjective && NewObjective->GetCurrentElements() == 2);
	TestNull(TEXT("Retired work cannot start the neighboring graph"), B.Get(Game));
	const auto Live = Listener->LastStarted;
	API::DeactivateQuest(Caller, B.Tag, Live);
	TestTrue(TEXT("Wrong addressee does not consume a reply"), A.Get(Game) == NewObjective);
	API::DeactivateQuest(Caller, A.Tag, Live);
	TestNull(TEXT("A listener can return the current request"), A.Get(Game));
	TestFalse(TEXT("The same reply is spent"), Game.Instance->GetSubsystem<UQuestManagerSubsystem>()->SubmitReply(Live.Cancellation));

	// T01. A new request has the same semantics from a game actor, a new BP or its child.
	API::StartQuestline(Caller, B.Source.Graph);
	TestNotNull(TEXT("An ordinary actor can start a new graph"), B.Get(Game));
	API::SetQuestBlocked(Game.World, B.Tag, {}, false);
	TestTrue(TEXT("Initially blocked for the public channel"), API::IsQuestBlocked(Game.World, B.Tag));
	Game.Instance->GetSubsystem<USignalSubsystem>()->PublishMessage(
		FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.ClearBlockRequest")), FQuestClearBlockRequestEvent(B.Tag));
	TestFalse(TEXT("A fresh SimpleCore request still works"), API::IsQuestBlocked(Game.World, B.Tag));
	UClass* Parent = AActor::StaticClass();
	for (int32 Index = 0; Index != 2; ++Index)
	{
		const auto Name = FName(*(TEXT("BP_Input_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
		auto* BP = FKismetEditorUtilities::CreateBlueprint(Parent, CreatePackage(*(TEXT("/Temp/") + Name.ToString())), Name, BPTYPE_Normal);
		if (!BP || !BP->GeneratedClass) return false;
		Parent = BP->GeneratedClass.Get();
		auto* Button = Game.World->SpawnActor<AActor>(Parent);
		if (!Button) return false;
		API::SetQuestBlocked(Game.World, B.Tag, {}, false);
		TestTrue(TEXT("World sets block"), API::IsQuestBlocked(Button, B.Tag));
		API::ClearQuestBlocked(Button, B.Tag);
		TestFalse(TEXT("New Blueprint clears the same block without configuration"), API::IsQuestBlocked(Game.World, B.Tag));
		API::ClearQuestBlocked(Game.World, B.Tag);
	}
	API::DeactivateQuest(Game.World, B.Tag);
	TestNull(TEXT("Fresh game input still works"), B.Get(Game));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestTargetPartitionTest, "SimpleQuest.Ownership.TargetPartition", QuestCompilePublicationTests::Flags)
bool FQuestTargetPartitionTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	auto* First = StartFirst(*Graph.Source.Graph);
	if (!First) return false;
	First->ObjectiveClass = UInteractAllTargetsObjective::StaticClass();
	AssignMissingPlacementIds(*Graph.Source.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Graph.Source.Graph)) return false;
	const auto Tag = StepTag(*Graph.Source.Graph, TEXT("First"));
	const FQuestWorld Game;
	// Both BeginPlay registrations need to run in the same timer pass.
	auto* A = SpawnTrigger(*Game.World, FGameplayTagContainer(Tag), false);
	auto* B = SpawnTrigger(*Game.World, FGameplayTagContainer(Tag));
	if (!TestEqual(TEXT("Both map actors registered"), API::GetActiveTriggersForTag(Game.World, Tag).Num(), 2)) return false;
	API::StartQuestline(Game.World, Graph.Source.Graph);
	auto* Objective = Cast<UInteractAllTargetsObjective>(API::GetActiveObjectiveForTag(Game.World, Tag));
	if (!TestNotNull(TEXT("Two participants installed"), Objective)) return false;
	FSimpleQuestObjectiveSaveState State;
	TestFalse(TEXT("A missing schema cannot prove progress"), Objective->AcceptsProgress(State));
	State.bHasState = true;
	State.TargetSchema = 1;
	State.PendingTargets.Add(FSoftObjectPath(A->GetOwner()));
	TestFalse(TEXT("A missing participant is a refusal"), Objective->AcceptsProgress(State));
	State.SatisfiedTargets.Add(FSoftObjectPath(B->GetOwner()));
	TestTrue(TEXT("Each actor in exactly one partition"), Objective->AcceptsProgress(State));
	State.SatisfiedTargets.Append(State.PendingTargets);
	TestFalse(TEXT("Conflicting partitions are refused"), Objective->AcceptsProgress(State));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPreflightDefinitionTest, "SimpleQuest.Ownership.DefinitionChange", QuestCompilePublicationTests::Flags)
bool FQuestPreflightDefinitionTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A, B;
	if (!A.Build() || !B.Build()) return false;
	const FQuestWorld Writer;
	auto* Old = B.Start(Writer);
	if (!Old) return false;
	Old->SetCurrentElements(2);
	const auto Save = API::CaptureQuestState(Writer.World);
	if (!TestEqual(TEXT("B recorded one placement"), Save.RequiredPlacements.Num(), 1)) return false;
	const FQuestWorld Reader;
	auto* Live = A.Start(Reader);
	if (!Live) return false;
	Live->SetCurrentElements(1);
	const auto* State = Reader.Instance->GetSubsystem<UQuestStateSubsystem>();
	const auto Entries = State->GetEntryCount(A.Tag);
	if (!TestTrue(TEXT("A has a history to protect"), Entries > 0)) return false;
	auto* Published = B.Source.Graph->GetCompiledNodes().FindRef(B.Tag.GetTagName()).Get();
	if (!Published) return false;
	auto* Field = FindFProperty<FSoftClassProperty>(Published->GetClass(), TEXT("QuestObjective"));
	if (!Field) return false;
	auto& Type = *Field->ContainerPtrToValuePtr<TSoftClassPtr<UQuestObjective>>(Published);
	const auto Original = Type;
	for (auto* Replacement : {UQuestEditingObjectiveProbe::StaticClass(), static_cast<UClass*>(nullptr)})
	{
		Type = Replacement;
		API::RestoreQuestState(Reader.World, Save);
		FString Failure;
		TestFalse(TEXT("Incompatible objective rejected"), API::IsQuestRestoreComplete(Reader.World, Failure));
		TestTrue(TEXT("Report identifies B and placement"), Failure.Contains(B.Source.Graph->GetPathName()) &&
			Failure.Contains(Save.RequiredPlacements.CreateConstIterator().Key().ToString()));
		TestTrue(TEXT("Same A, with prior progress"), A.Get(Reader) == Live && Live->GetCurrentElements() == 1);
		TestEqual(TEXT("A retains its history"), State->GetEntryCount(A.Tag), Entries);
		TestEqual(TEXT("B history was never installed"), State->GetEntryCount(B.Tag), 0);
	}
	Type = Original;
	if (!RestoreChecked(*this, Reader.World, Save)) return false;
	TestTrue(TEXT("Compatible B replaces A and recovers 2/3"), !A.Get(Reader) && B.Get(Reader) && B.Get(Reader)->GetCurrentElements() == 2);
	return !HasAnyErrors();
}

#endif
