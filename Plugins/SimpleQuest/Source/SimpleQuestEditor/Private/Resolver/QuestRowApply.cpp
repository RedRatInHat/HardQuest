// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Resolver/QuestRowApply.h"
#include "Resolver/QuestRowPlanner.h"

#include "DataTableEditorUtils.h"
#include "Engine/DataTable.h"
#include "Resolver/QuestDataBundle.h"
#include "Resolver/QuestRowRestore.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"


void ApplyQuestRowPlan(UDataTable& Destination, const FQuestInPlacePlan& Plan, FQuestApplyResult& OutResult)
{
	const UScriptStruct* RowStruct = Destination.GetRowStruct();
	if (!RowStruct || !Plan.Refusals.IsEmpty() || !Plan.AmbiguousKeys.IsEmpty())
	{
		OutResult.bRefused = true;
		return;
	}

	// Decode the whole batch before opening a transaction on the asset. A failed conversion
	// or a changed destination cannot leave earlier rows or partially built arrays behind.
	if (!QuestRowTargetUnchanged(Destination, Plan))
	{
		OutResult.bRefused = true;
		OutResult.Skipped.Add(TEXT("Reviewed row inputs changed. Please review the new plan."));
		return;
	}
	struct FWrite
	{
		FName Name;
		TUniquePtr<FStructOnScope> Row;
		bool bCreate;
		int32 Count;
	};
	TArray<FWrite> Writes;
	TMap<FString, FProperty*> Fields;
	BuildQuestPropertyIndexByAuthoredName(RowStruct, Fields);
	const auto& Rows = Destination.GetRowMap();
	for (const FQuestNodePlanEntry& Entry : Plan.Entries)
	{
		const bool bCreate = Entry.Action == EQuestNodePlanAction::Create;
		if (!bCreate && (Entry.Action != EQuestNodePlanAction::Update || Entry.Changes.IsEmpty())) continue;
		const FName Name = Entry.DestinationRowName.IsNone() ? FName(*Entry.Key) : Entry.DestinationRowName;
		const uint8* Existing = Rows.FindRef(Name);
		if (bCreate == (Existing != nullptr))
		{
			OutResult.Skipped.Add(FString::Printf(TEXT("Row '%s' changed since preview. Re-plan the write."), *Entry.Key));
			OutResult.bRefused = true;
			return;
		}
		auto Row = MakeUnique<FStructOnScope>(RowStruct);
		uint8* Memory = Row->GetStructMemory();
		if (Existing) RowStruct->CopyScriptStruct(Memory, Existing);
		for (const FQuestPropertyChange& Change : Entry.Changes)
		{
			const FProperty* Field = Fields.FindRef(Change.Property);
			if (!Field || !RestoreQuestCell(Field, Field->ContainerPtrToValuePtr<void>(Memory), Change.IncomingValue))
			{
				OutResult.Skipped.Add(FString::Printf(TEXT("Cannot apply '%s' on row '%s'."), *Change.Property, *Entry.Key));
				OutResult.bRefused = true;
				return;
			}
		}
		Writes.Add(FWrite{Name, MoveTemp(Row), bCreate, Entry.Changes.Num()});
	}

	if (Writes.IsEmpty()) return;
	Destination.Modify(false);
	for (const FWrite& Write : Writes)
	{
		if (Write.bCreate)
		{
			Destination.AddRow(Write.Name, Write.Row->GetStructMemory(), RowStruct);
			++OutResult.EntitiesCreated;
		}
		else
		{
			RowStruct->CopyScriptStruct(Rows.FindChecked(Write.Name), Write.Row->GetStructMemory());
		}
		OutResult.PropertiesWritten += Write.Count;
	}
	Destination.HandleDataTableChanged(NAME_None);
	FDataTableEditorUtils::BroadcastPostChange(&Destination, FDataTableEditorUtils::EDataTableChangeInfo::RowList);
}
