// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/AutomationTest.h"
#include "ISimpleQuestEditorModule.h"
#include "Resolver/ISimpleQuestDataFormat.h"
#include "Resolver/QuestDataFormatRegistry.h"
#include "Resolver/QuestInPlacePlan.h"
#include "Graph/QuestlineGraphSchema.h"
#include "Nodes/QuestlineNode_Step.h"
#include "Objectives/CountingQuestObjective.h"
#include "Quests/QuestlineGraph.h"

namespace QuestCompatibility
{
// A private envelope that neither stock provider can read directly.
struct FEnvelope final : ISimpleQuestDataFormat
{
	FString FormatName() const override { return TEXT("ExternalEnvelope"); }
	bool WriteBundle(const FQuestDataBundle& Bundle, TMap<FString, FString>& Files) override
	{
		auto Format = FQuestDataFormatRegistry::Get().Create(TEXT("JSON"));
		if (!Format || !Format->WriteBundle(Bundle, Files)) return false;
		for (auto& Pair : Files) Pair.Value = TEXT("Q1:") + Pair.Value;
		return !Files.IsEmpty();
	}
	bool ReadBundle(const TMap<FString, FString>& Files, FQuestDataBundle& Bundle) override
	{
		auto Format = FQuestDataFormatRegistry::Get().Create(TEXT("JSON"));
		auto Body = Files;
		for (auto& Pair : Body) if (!Pair.Value.RemoveFromStart(TEXT("Q1:"))) return false;
		return Format && Format->ReadBundle(Body, Bundle);
	}
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FConsumerFormat, "Compatibility.Quest.Format",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FConsumerFormat::RunTest(const FString&)
{
	auto& Registry = FQuestDataFormatRegistry::Get();
	const FString Name = FEnvelope().FormatName();
	if (!Registry.IsRegistered(Name))
		Registry.RegisterFormat(Name, FQuestDataFormatFactoryDelegate::CreateLambda(
			[]() -> TUniquePtr<ISimpleQuestDataFormat> { return MakeUnique<FEnvelope>(); }));
	auto& Module = ISimpleQuestEditorModule::Get();
	const FString Id = TEXT("Consumer_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	auto* Graph = NewObject<UQuestlineGraph>(CreatePackage(*(TEXT("/Temp/") + Id)), TEXT("QL_External"));
	Graph->SetQuestlineID(Id);
	auto* Canvas = NewObject<UEdGraph>(Graph);
	Graph->QuestlineEdGraph = Canvas;
	Canvas->Schema = UQuestlineGraphSchema::StaticClass();
	Canvas->GetSchema()->CreateDefaultNodesForGraph(*Canvas);
	auto* Step = NewObject<UQuestlineNode_Step>(Canvas);
	Step->CreateNewGuid();
	// Preserve the invariant-text reproducer on both sides. JSON stores a source string
	// with optional localization keys and cannot round-trip the invariant flag.
	const bool bInvariant = FParse::Param(FCommandLine::Get(), TEXT("ProbeInvariantText"));
	Step->NodeLabel = bInvariant ? INVTEXT("Original") : NSLOCTEXT("Consumer", "Label", "Original");
	Step->DisplayName = bInvariant ? INVTEXT("Before") : NSLOCTEXT("Consumer", "Display", "Before");
	Step->ObjectiveClass = UCountingQuestObjective::StaticClass();
	Step->AllocateDefaultPins();
	Canvas->AddNode(Step, false, false);
	for (UEdGraphNode* Node : Canvas->Nodes)
		if (auto* QuestNode = Cast<UQuestlineNodeBase>(Node)) QuestNode->QuestGuid = FGuid::NewGuid();

	TMap<FString, FString> Files;
	TArray<FString> Warnings;
	FString Error;
	if (!Module.ExportQuestline(Graph, Name, nullptr, Files, Warnings, Error) || Files.IsEmpty())
	{
		AddError(TEXT("Export with an external format failed. ") + Error);
		return false;
	}
	for (const auto& Pair : Files) TestTrue(TEXT("Export used the custom format"), Pair.Value.StartsWith(TEXT("Q1:")));
	const FText Original = Step->DisplayName;
	for (const bool bEdited : {true, false})
	{
		Step->DisplayName = bEdited ? INVTEXT("After") : Original;
		FQuestInPlacePlan Plan;
		if (!Module.PlanInPlaceImport(Files, Name, Graph, nullptr, false, Plan, Error))
		{
			AddError(TEXT("Plan using the external envelope failed. ") + Error);
			return false;
		}
		for (const auto& Entry : Plan.Entries)
			for (const auto& Change : Entry.Changes)
				AddInfo(FString::Printf(TEXT("Preview %d %s from '%s' to '%s'"), bEdited, *Change.Property, *Change.CurrentText, *Change.IncomingText));
		TestEqual(TEXT("The plan detects only the edited step"), Plan.ChangedNodeCount(), bEdited ? 1 : 0);
		TestEqual(TEXT("Planning leaves the target alone"), Step->DisplayName.ToString(), FString(bEdited ? TEXT("After") : TEXT("Before")));
	}
	return !HasAnyErrors();
}
}
