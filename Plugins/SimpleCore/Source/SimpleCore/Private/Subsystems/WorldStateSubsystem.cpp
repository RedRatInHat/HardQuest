// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Subsystems/WorldStateSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "Utilities/SimpleCoreLog.h"


void UWorldStateSubsystem::AddFact(const FGameplayTag Tag, const EFactBroadcastMode BroadcastMode)
{
	if (!Tag.IsValid() || WriterFor(Tag).IsValid()) return;

	const int32 NewCount = ++WorldFacts.FindOrAdd(Tag);
	const bool bShouldBroadcast = BroadcastMode == EFactBroadcastMode::Always || (BroadcastMode == EFactBroadcastMode::BoundaryOnly && NewCount == 1);
	if (bShouldBroadcast)
	{
		if (USignalSubsystem* Signals = GetGameInstance()->GetSubsystem<USignalSubsystem>())
		{
			for (auto& Active : PublishedDuringReplay) Active.Add(Tag);
			Signals->PublishMessage(Tag, FWorldStateFactAddedEvent(Tag));
		}
	}
	UE_LOG(LogSimpleCore, Verbose, TEXT("WorldState::AddFact: '%s' count=%d broadcast=%s"),
		*Tag.ToString(),
		NewCount,
		bShouldBroadcast ? TEXT("yes") : TEXT("no"));

	// Inspection-surface broadcast: fires on every AddFact regardless of per-tag broadcast mode (subscribers
	// care about count mutations even when they don't cross the 0/1 boundary).
	OnAnyFactChanged.Broadcast();
}

void UWorldStateSubsystem::RemoveFact(const FGameplayTag Tag, const EFactBroadcastMode BroadcastMode)
{
	RemoveFactContributions(Tag, 1, BroadcastMode);
}

void UWorldStateSubsystem::RemoveFactContributions(FGameplayTag Tag, int32 Amount, EFactBroadcastMode BroadcastMode)
{
	if (WriterFor(Tag).IsValid()) return;
	int32* Count = WorldFacts.Find(Tag);
	if (!Count || *Count <= 0 || Amount <= 0) return;

	const int32 Remaining = FMath::Max(0, *Count - Amount);
	const bool bReachedZero = Remaining == 0;
	if (bReachedZero) WorldFacts.Remove(Tag);
	else *Count = Remaining;

	const bool bShouldBroadcast = BroadcastMode == EFactBroadcastMode::Always || (BroadcastMode == EFactBroadcastMode::BoundaryOnly && bReachedZero);
	if (bShouldBroadcast)
	{
		if (USignalSubsystem* Signals = GetGameInstance()->GetSubsystem<USignalSubsystem>())
		{
			Signals->PublishMessage(Tag, FWorldStateFactRemovedEvent(Tag));
		}
	}
	UE_LOG(LogSimpleCore, Verbose, TEXT("WorldState::RemoveFact: '%s' remaining=%d broadcast=%s"),
		*Tag.ToString(),
		Remaining,
		bShouldBroadcast ? TEXT("yes") : TEXT("no"));

	OnAnyFactChanged.Broadcast();
}

void UWorldStateSubsystem::ClearFact(const FGameplayTag Tag, const bool bSuppressBroadcast)
{
	if (WriterFor(Tag).IsValid() || !WorldFacts.Contains(Tag)) return;

	WorldFacts.Remove(Tag);
	UE_LOG(LogSimpleCore, Verbose, TEXT("WorldState::ClearFact: '%s' broadcast=%s"),
		*Tag.ToString(),
		bSuppressBroadcast ? TEXT("no") : TEXT("yes"));

	if (!bSuppressBroadcast)
	{
		if (USignalSubsystem* Signals = GetGameInstance()->GetSubsystem<USignalSubsystem>())
		{
			Signals->PublishMessage(Tag, FWorldStateFactRemovedEvent(Tag));
		}
	}

	OnAnyFactChanged.Broadcast();
}

bool UWorldStateSubsystem::HasFact(const FGameplayTag Tag) const
{
	const int32* Count = WorldFacts.Find(Tag);
	return Count && *Count > 0;
}

int32 UWorldStateSubsystem::GetFactValue(const FGameplayTag Tag) const
{
	const int32* Count = WorldFacts.Find(Tag);
	return Count ? *Count : 0;
}

void UWorldStateSubsystem::ReplayFacts(FGameplayTag Channel, ESignalRoutingMode Routing,
	FDelegateHandle Handle, TFunctionRef<void(FGameplayTag)> Deliver)
{
	auto* Signals = GetGameInstance()->GetSubsystem<USignalSubsystem>();
	if (!Signals || !Signals->IsSubscribed(Channel, Handle)) return;
	TArray<FGameplayTag> Snapshot;
	GetFactsMatching(Channel, Routing, Snapshot);
	if (Snapshot.IsEmpty()) return;
	PublishedDuringReplay.AddDefaulted();
	const uint64 Generation = LoadGeneration;
	for (FGameplayTag Tag : Snapshot)
	{
		if (Generation != LoadGeneration || !Signals->IsSubscribed(Channel, Handle)) break;
		if (HasFact(Tag) && !PublishedDuringReplay.Last().Contains(Tag)) Deliver(Tag);
	}
	PublishedDuringReplay.Pop(EAllowShrinking::No);
}

void UWorldStateSubsystem::GetFactsMatching(const FGameplayTag Channel, const ESignalRoutingMode Routing, TArray<FGameplayTag>& OutFacts) const
{
	OutFacts.Reset();
	if (!Channel.IsValid()) return;

	// Match the bus's own delivery rule so catch-up covers exactly what a live publish would have reached: an exact
	// subscriber hears only its own tag, a descendants subscriber also hears everything beneath it. MatchesTag is
	// true when the fact IS the channel or sits under it.
	const bool bIncludeDescendants = FSignalRoutingDefaults::IncludesDescendants(Routing);
	for (const TPair<FGameplayTag, int32>& Fact : WorldFacts)
	{
		if (Fact.Value <= 0) continue;
		if (bIncludeDescendants ? Fact.Key.MatchesTag(Channel) : Fact.Key == Channel)
		{
			OutFacts.Add(Fact.Key);
		}
	}

	// TMap iteration order is not stable, so an unsorted replay would vary between runs of the same scenario and
	// hide ordering bugs until somebody else found them. Sorting costs nothing at this size and makes catch-up
	// reproducible.
	OutFacts.Sort([](const FGameplayTag& A, const FGameplayTag& B) { return A.GetTagName().LexicalLess(B.GetTagName()); });

	UE_LOG(LogSimpleCore, Verbose, TEXT("WorldState::GetFactsMatching: channel='%s' routing=%s matched %d fact(s)"),
		*Channel.ToString(),
		bIncludeDescendants ? TEXT("descendants") : TEXT("exact"),
		OutFacts.Num());
}

void UWorldStateSubsystem::RestoreFacts(const TMap<FGameplayTag, int32>& InFacts)
{
	RestoreProjection({}, InFacts);
}

FGuid UWorldStateSubsystem::WriterFor(FGameplayTag Key) const
{
	if (!Key.IsValid()) return {};
	const auto Name = Key.ToString();
	for (const auto& Pair : Projections)
		if (Name.StartsWith(Pair.Key)) return Pair.Value;
	return {};
}

FGuid UWorldStateSubsystem::ReserveProjection(const FString& Prefix)
{
	if (Prefix.IsEmpty()) return {};
	for (const auto& Pair : Projections)
		if (Prefix.StartsWith(Pair.Key) || Pair.Key.StartsWith(Prefix)) return {};
	return Projections.Add(Prefix, FGuid::NewGuid());
}

void UWorldStateSubsystem::RestoreProjection(FGuid Writer, const TMap<FGameplayTag, int32>& Snapshot)
{
	if (Writer.IsValid() && !Projections.FindKey(Writer)) return;
	auto Candidate = WorldFacts;
	auto CanReplace = [&](FGameplayTag Tag)
	{
		const auto Owner = WriterFor(Tag);
		return !Owner.IsValid() || Owner == Writer;
	};
	for (auto It = Candidate.CreateIterator(); It; ++It)
		if (CanReplace(It.Key())) It.RemoveCurrent();
	for (const auto& Pair : Snapshot)
		if (CanReplace(Pair.Key)) Candidate.Add(Pair.Key, Pair.Value);
	++LoadGeneration;
	if (Writer.IsValid())
	{
		++ProjectionGenerations.FindOrAdd(Writer);
		PendingProjections.Remove(Writer);
	}
	WorldFacts = MoveTemp(Candidate);
	OnAnyFactChanged.Broadcast();
}

void UWorldStateSubsystem::CommitProjection(FGuid Writer, const TArray<FGameplayTag>& Tags, int32 Delta)
{
	if (!Writer.IsValid() || !Delta) return;
	for (const auto Tag : Tags)
		if (WriterFor(Tag) != Writer) return;

	// Commit all perspectives before the first callback. A nested change can
	// supersede a notification, but cannot leave a partially installed alias.
	const auto Generation = ProjectionGenerations.FindRef(Writer);
	FPendingProjection Immediate;
	auto* Batch = PendingProjections.Find(Writer);
	auto& Changes = Batch ? *Batch : Immediate;
	for (const auto Tag : Tags)
	{
		const int32 Before = WorldFacts.FindRef(Tag);
		const int32 After = FMath::Max(0, Before + Delta);
		if (After) WorldFacts.Add(Tag, After);
		else WorldFacts.Remove(Tag);
		if ((Before == 0) != (After == 0) && !Changes.Before.Contains(Tag))
		{
			Changes.Before.Add(Tag, Before > 0);
			Changes.Order.Add(Tag);
		}
	}
	if (!Batch) PublishProjection(Writer, Changes, Generation);
}

UWorldStateSubsystem::FProjectionBatch::FProjectionBatch(UWorldStateSubsystem* Owner, FGuid Key)
{
	if (!Owner || !Key.IsValid() || !Owner->Projections.FindKey(Key)) return;
	State = Owner;
	Writer = Key;
	Generation = State->ProjectionGenerations.FindRef(Writer);
	++State->PendingProjections.FindOrAdd(Writer).Depth;
}

UWorldStateSubsystem::FProjectionBatch::~FProjectionBatch()
{
	Finish();
}

void UWorldStateSubsystem::FProjectionBatch::Finish()
{
	auto* Owner = State;
	State = nullptr;
	if (!Owner || Generation != Owner->ProjectionGenerations.FindRef(Writer)) return;
	auto* Batch = Owner->PendingProjections.Find(Writer);
	if (!Batch || --Batch->Depth != 0) return;
	auto Changes = MoveTemp(*Batch);
	Owner->PendingProjections.Remove(Writer);
	if (!Changes.Order.IsEmpty()) Owner->PublishProjection(Writer, Changes, Generation);
}

void UWorldStateSubsystem::PublishProjection(FGuid Writer, const FPendingProjection& Pending, uint64 Generation)
{
	if (auto* Signals = GetGameInstance()->GetSubsystem<USignalSubsystem>())
	{
		for (const auto Tag : Pending.Order)
		{
			if (Generation != ProjectionGenerations.FindRef(Writer)) return;
			if (HasFact(Tag) == Pending.Before.FindChecked(Tag)) continue;
			if (HasFact(Tag))
			{
				for (auto& Active : PublishedDuringReplay) Active.Add(Tag);
				Signals->PublishMessage(Tag, FWorldStateFactAddedEvent(Tag));
			}
			else Signals->PublishMessage(Tag, FWorldStateFactRemovedEvent(Tag));
		}
	}
	if (Generation == ProjectionGenerations.FindRef(Writer)) OnAnyFactChanged.Broadcast();
}
