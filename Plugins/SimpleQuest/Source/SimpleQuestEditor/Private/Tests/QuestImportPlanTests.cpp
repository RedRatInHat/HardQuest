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

#include "Tests/QuestPublicationTestSupport.h"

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

class FQuestLegacyRewardEdits : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Format);
};

bool FQuestLegacyRewardEdits::RunVariant(const FString& Format)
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

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestLegacyRewardEdits_JSON, FQuestLegacyRewardEdits, "SimpleQuest.Resolver.Apply.LegacyRewardEdits.JSON", QuestCompilePublicationTests::Flags)
bool FQuestLegacyRewardEdits_JSON::RunTest(const FString&)
{
	return RunVariant(TEXT("JSON"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestLegacyRewardEdits_TSV, FQuestLegacyRewardEdits, "SimpleQuest.Resolver.Apply.LegacyRewardEdits.TSV", QuestCompilePublicationTests::Flags)
bool FQuestLegacyRewardEdits_TSV::RunTest(const FString&)
{
	return RunVariant(TEXT("TSV"));
}

class FQuestApplySameNamedModifiers : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Format);
};

bool FQuestApplySameNamedModifiers::RunVariant(const FString& Format)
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

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestApplySameNamedModifiers_JSON, FQuestApplySameNamedModifiers, "SimpleQuest.Resolver.Apply.SameNamedBlueprintModifiers.JSON", QuestCompilePublicationTests::Flags)
bool FQuestApplySameNamedModifiers_JSON::RunTest(const FString&)
{
	return RunVariant(TEXT("JSON"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestApplySameNamedModifiers_TSV, FQuestApplySameNamedModifiers, "SimpleQuest.Resolver.Apply.SameNamedBlueprintModifiers.TSV", QuestCompilePublicationTests::Flags)
bool FQuestApplySameNamedModifiers_TSV::RunTest(const FString&)
{
	return RunVariant(TEXT("TSV"));
}

#endif
