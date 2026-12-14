// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/AutomationTest.h"
#include "Modules/ModuleManager.h"
#include "UObject/SavePackage.h"
#include "UObject/StructOnScope.h"
#include "Quests/Types/SimpleQuestSaveSnapshot.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Misc/PackageName.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "EdGraphSchema_K2.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_CallDelegate.h"
#include "QuestReceipt.h"
#include "K2Node_VariableSet.h"
#include "K2Node_CallFunction.h"
#include "Objectives/CountingQuestObjective.h"
#include "Components/QuestRewardRecipientComponent.h"

// The editor validates saved assets on a later tick. Keep the test mount alive for that tick.
class FQuestCompatibilityModule : public IModuleInterface
{
public:
	const FString Root = TEXT("/QuestConsumer/");
	FString Directory;

	void StartupModule() override
	{
		Directory = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("QuestConsumer/"));
		IFileManager::Get().MakeDirectory(*Directory, true);
		FPackageName::RegisterMountPoint(Root, Directory);
	}
	void ShutdownModule() override { FPackageName::UnRegisterMountPoint(Root, Directory); }
};

IMPLEMENT_MODULE(FQuestCompatibilityModule, QuestCompatibility)

namespace QuestCompatibility
{
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLegacyBlueprint, "Compatibility.Quest.Blueprint",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FLegacyBlueprint::RunTest(const FString&)
{
	const auto& Mount = FModuleManager::GetModuleChecked<FQuestCompatibilityModule>(TEXT("QuestCompatibility"));
	const auto& Root = Mount.Root;
	const auto& Directory = Mount.Directory;
	const FName Function(TEXT("UpdateQuest"));
	const FString Name = TEXT("BP_Consumer");
	const FString Filename = Directory / (Name + TEXT(".uasset"));
	UBlueprint* Asset = nullptr;
	const bool bWrite = FParse::Param(FCommandLine::Get(), TEXT("WriteQuestCompatibilityFixtures"));
	if (!TestTrue(TEXT("Fixtures must already exist for a reader and must never be replaced by a writer"),
		FPaths::FileExists(Filename) != bWrite)) return false;
	if (bWrite)
	{
		auto* Package = CreatePackage(*(Root + Name));
		Asset = FKismetEditorUtilities::CreateBlueprint(UCountingQuestObjective::StaticClass(), Package, *Name, BPTYPE_Normal,
			UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass());
		if (!Asset) return false;
		auto* Graph = FBlueprintEditorUtils::CreateNewGraph(Asset, Function, UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
		FBlueprintEditorUtils::AddFunctionGraph<UClass>(Asset, Graph, true, nullptr);
		TArray<UK2Node_FunctionEntry*> Entries;
		Graph->GetNodesOfClass(Entries);
		if (Entries.Num() != 1) return false;
		auto* Output = Entries[0]->FindPinChecked(UEdGraphSchema_K2::PN_Then);
		for (FName Field : {FName(TEXT("MaxElements")), FName(TEXT("CurrentElements"))})
		{
			FGraphNodeCreator<UK2Node_VariableSet> Creator(*Graph);
			auto* Set = Creator.CreateNode();
			Set->VariableReference.SetSelfMember(Field);
			Creator.Finalize();
			auto* Input = Set->FindPin(Field, EGPD_Input);
			if (!Input) return false;
			Input->DefaultValue = Field == TEXT("MaxElements") ? TEXT("7") : TEXT("3");
			Output->MakeLinkTo(Set->GetExecPin());
			Output = Set->GetThenPin();
		}
		FGraphNodeCreator<UK2Node_CallFunction> Creator(*Graph);
		auto* Setter = Creator.CreateNode();
		Setter->FunctionReference.SetSelfMember(TEXT("SetCurrentElements"));
		Creator.Finalize();
		Output->MakeLinkTo(Setter->GetExecPin());
		Setter->FindPinChecked(TEXT("NewAmount"))->DefaultValue = TEXT("4");
		// Keep the function names, nodes, pins and their serialized signature from the original writer.
		const auto Operation = [&](FName CallName, FName Api, FName Argument)
		{
			auto* Body = FBlueprintEditorUtils::CreateNewGraph(Asset, CallName, UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
			FBlueprintEditorUtils::AddFunctionGraph<UClass>(Asset, Body, true, nullptr);
			TArray<UK2Node_FunctionEntry*> Starts;
			Body->GetNodesOfClass(Starts);
			if (Starts.Num() != 1) return false;
			FGraphNodeCreator<UK2Node_CallFunction> Call(*Body);
			auto* Node = Call.CreateNode();
			Node->FunctionReference.SetSelfMember(Api);
			Call.Finalize();
			auto* Pin = Node->FindPin(Argument, EGPD_Input);
			if (!Pin) return false;
			auto Type = Pin->PinType;
			Type.bIsReference = Type.bIsConst = false;
			auto* Value = Starts[0]->CreateUserDefinedPin(TEXT("Payload"), Type, EGPD_Output);
			if (!Value) return false;
			Starts[0]->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(Node->GetExecPin());
			Value->MakeLinkTo(Pin);
			return true;
		};
		if (!Operation(TEXT("ConsumeLegacyProgress"), TEXT("AddProgress"), TEXT("InContext")) ||
			!Operation(TEXT("ConsumeLegacyRestore"), TEXT("RestoreObjectiveState"), TEXT("State"))) return false;
		// Construct a normal Call Event Dispatcher node using the original delegate property.
		auto* Dispatch = FBlueprintEditorUtils::CreateNewGraph(Asset, TEXT("BroadcastReward"), UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
		FBlueprintEditorUtils::AddFunctionGraph<UClass>(Asset, Dispatch, true, nullptr);
		TArray<UK2Node_FunctionEntry*> Starts;
		Dispatch->GetNodesOfClass(Starts);
		auto* Owner = UQuestRewardRecipientComponent::StaticClass();
		const auto* Dispatcher = FindFProperty<FMulticastDelegateProperty>(Owner, TEXT("OnRewardGranted"));
		if (Starts.Num() != 1 || !Dispatcher) return false;
		FGraphNodeCreator<UK2Node_CallDelegate> Broadcast(*Dispatch);
		auto* Node = Broadcast.CreateNode();
		Node->SetFromProperty(Dispatcher, false, Owner);
		Broadcast.Finalize();
		auto* Target = Node->FindPinChecked(UEdGraphSchema_K2::PN_Self);
		auto* Receiver = Starts[0]->CreateUserDefinedPin(TEXT("Receiver"), Target->PinType, EGPD_Output);
		if (!Receiver) return false;
		Receiver->MakeLinkTo(Target);
		Starts[0]->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(Node->FindPinChecked(UEdGraphSchema_K2::PN_Execute));
		FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Asset);
		FKismetEditorUtilities::CompileBlueprint(Asset);
		if (Asset->Status == BS_Error) return false;
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Standalone | RF_Public;
		Args.SaveFlags = SAVE_NoError;
		if (!UPackage::SavePackage(Package, Asset, *Filename, Args)) return false;
	}
	else
	{
		Asset = LoadObject<UBlueprint>(nullptr, *(Root + Name + TEXT(".") + Name));
		if (!TestNotNull(TEXT("Open the original consumer package"), Asset)) return false;
		FKismetEditorUtilities::CompileBlueprint(Asset);
	}
	if (!Asset->GeneratedClass || Asset->Status == BS_Error) return false;
	auto* Objective = NewObject<UCountingQuestObjective>(GetTransientPackage(), Asset->GeneratedClass);
	auto* Update = Objective->FindFunction(Function);
	if (!Update || Update->ParmsSize != 0) return false;
	Objective->ProcessEvent(Update, nullptr);
	TestEqual(TEXT("BP assigned the count limit"), Objective->GetMaxElements(), 7);
	TestEqual(TEXT("BP executed the setter"), Objective->GetCurrentElements(), 4);
	const auto Execute = [&](FName Method, const auto& Value)
	{
		auto* Body = Objective->FindFunction(Method);
		if (!Body) return false;
		const auto* Param = FindFProperty<FStructProperty>(Body, TEXT("Payload"));
		using Input = std::decay_t<decltype(Value)>;
		if (!Param || Param->Struct != Input::StaticStruct()) return false;
		FStructOnScope Arguments(Body);
		*Param->ContainerPtrToValuePtr<Input>(Arguments.GetStructMemory()) = Value;
		Objective->ProcessEvent(Body, Arguments.GetStructMemory());
		return true;
	};
	if (!TestTrue(TEXT("Call AddProgress through the saved graph"), Execute(TEXT("ConsumeLegacyProgress"), FQuestObjectiveTriggerContext{}))) return false;
	TestEqual(TEXT("BP incremented the existing count"), Objective->GetCurrentElements(), 5);
	FSimpleQuestObjectiveSaveState Previous;
	Previous.bHasState = true;
	Previous.CurrentElements = 2;
	if (!TestTrue(TEXT("Call restore on a detached consumer"), Execute(TEXT("ConsumeLegacyRestore"), Previous))) return false;
	TestEqual(TEXT("BP read the saved count"), Objective->GetCurrentElements(), 2);
	for (FName Api : {FName(TEXT("SetCurrentElements")), FName(TEXT("AddProgress")), FName(TEXT("RestoreObjectiveState"))})
	{
		const UFunction* Method = Objective->FindFunction(Api);
		TestTrue(Api.ToString(), Method && Method->HasAnyFunctionFlags(FUNC_BlueprintCallable) && !Method->HasMetaData(TEXT("BlueprintProtected")));
	}
	const auto* Event = FindFProperty<FMulticastDelegateProperty>(UQuestRewardRecipientComponent::StaticClass(), TEXT("OnRewardGranted"));
	TestTrue(TEXT("Reward delegate is callable and assignable"), Event && Event->HasAllPropertyFlags(CPF_BlueprintCallable | CPF_BlueprintAssignable));
	auto* Dispatch = Objective->FindFunction(TEXT("BroadcastReward"));
	const auto* Receiver = Dispatch ? FindFProperty<FObjectProperty>(Dispatch, TEXT("Receiver")) : nullptr;
	if (!Receiver || Receiver->PropertyClass != UQuestRewardRecipientComponent::StaticClass()) return false;
	auto* Target = NewObject<UQuestRewardRecipientComponent>();
	auto* Receipt = NewObject<UCompatibilityReceipt>();
	Target->OnRewardGranted.AddDynamic(Receipt, &UCompatibilityReceipt::Receive);
	FStructOnScope Params(Dispatch);
	Receiver->SetObjectPropertyValue_InContainer(Params.GetStructMemory(), Target);
	Objective->ProcessEvent(Dispatch, Params.GetStructMemory());
	TestEqual(TEXT("The original Blueprint dispatcher notifies the external subscriber once"), Receipt->Calls, 1);
	return !HasAnyErrors();
}
}
