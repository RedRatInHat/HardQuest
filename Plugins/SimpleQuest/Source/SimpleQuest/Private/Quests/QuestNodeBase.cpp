// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/QuestNodeBase.h"
#include "Misc/ScopeExit.h"
#include "GameplayTagsManager.h"
#include "SimpleQuestLog.h"
#include "Quests/Types/PrereqLeafSubscription.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Events/QuestResolutionRecordedEvent.h"
#include "Events/QuestEntryRecordedEvent.h"
#include "Subsystems/QuestManagerSubsystem.h"


UWorld* UQuestNodeBase::GetWorld() const
{
    return CachedGameInstance.IsValid() ? CachedGameInstance->GetWorld() : nullptr;
}

void UQuestNodeBase::Activate(FGameplayTag InContextualTag)
{
    // Prerequisite bypass - a caller asked to activate ignoring prereqs (a deliberate jump / unlock / replay press).
    // Consume the one-shot flag and, crucially, cancel any deferral this instance is still holding from an earlier
    // armed activation. Without the cancel, that lingering subscription would fire a SECOND ActivateInternal later
    // when the skipped prereq belatedly satisfies (player jumps ahead, then finishes the chapter they skipped).
    if (bBypassPrerequisitesOnce)
    {
        bBypassPrerequisitesOnce = false;
        ExecuteActivation(InContextualTag);
        return;
    }

    if (EvaluateActivationPrerequisites() == EPrereqTriState::Satisfied)
    {
        ExecuteActivation(InContextualTag);
        return;
    }
    
    // Reached ONLY when a non-Always PrerequisiteExpression currently evaluates false - the sole reason an
    // activation defers rather than going Live. Named at Verbose so a "nothing happened on activate" symptom
    // (with no authored prereq in view - e.g. a compiler-injected chapter-chain gate) surfaces the responsible node.
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestNodeBase::Activate : '%s' deferring - prerequisite unsatisfied (bBypassPrerequisites would force it Live)"),
        *InContextualTag.ToString());
    
    DeferActivation(InContextualTag);
    // Refusal observers can synchronously cancel this attempt or satisfy its prerequisites.
    OnNodeActivationRefused.ExecuteIfBound(this, InContextualTag);
}

void UQuestNodeBase::ExecuteActivation(FGameplayTag InContextualTag)
{
    const UGameInstance* Instance = CachedGameInstance.Get();
    UQuestManagerSubsystem* Manager = Instance ? Instance->GetSubsystem<UQuestManagerSubsystem>() : nullptr;
    const FQuestStateChange Updating(Manager);
    // Track the synchronous call path only. Sibling paths and later ticks are independent.
    static thread_local TArray<const UQuestNodeBase*> Path;
    if (Path.Num() >= 192 || (ForwardsImmediately() && Path.Contains(this)))
    {
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("Synchronous transition stopped at %s (%s), depth %d"),
            *GetQuestGuid().ToString(), *GetName(), Path.Num());
        return;
    }
    Path.Add(this);
    ON_SCOPE_EXIT { Path.Pop(EAllowShrinking::No); };
    const TGuardValue<FQuestRunToken> Run(ExecutingRun, Manager ? Manager->CaptureRun(Manager->GetRunRoot(*this)) : FQuestRunToken{});
    CancelDeferredActivation();
    const FQuestObjectiveRuntimeContext Context = PendingActivationContext;
    TGuardValue<const FQuestObjectiveRuntimeContext*> ActiveContext(ExecutingActivation, &Context);
    ActivateInternal(InContextualTag);
}

TArray<FQuestObjectiveRuntimeContext> UQuestNodeBase::DrainPendingActivations()
{
    TArray<FQuestObjectiveRuntimeContext> Accepted;
    Swap(Accepted, PendingActivations);
    if (Accepted.IsEmpty()) Accepted.Add(PendingActivationContext);
    PendingActivationContext = {};
    return Accepted;
}

void UQuestNodeBase::ForwardPendingActivations()
{
    const UGameInstance* Instance = CachedGameInstance.Get();
    const auto* Manager = Instance ? Instance->GetSubsystem<UQuestManagerSubsystem>() : nullptr;
    for (const auto& Attempt : DrainPendingActivations())
    {
        if (Manager && !Manager->IsCurrentRun(ExecutingRun)) return;
        TGuardValue<const FQuestObjectiveRuntimeContext*> Context(ExecutingActivation, &Attempt);
        ForwardActivation();
    }
}

EPrereqTriState UQuestNodeBase::EvaluateActivationPrerequisites() const
{
    if (PrerequisiteExpression.IsAlways()) return EPrereqTriState::Satisfied;
    UGameInstance* Instance = CachedGameInstance.Get();
    if (!Instance) return EPrereqTriState::Unsatisfied;
    const auto* State = Instance->GetSubsystem<UQuestStateSubsystem>();
    const auto* WorldState = Instance->GetSubsystem<UWorldStateSubsystem>();
    const auto* Manager = Instance->GetSubsystem<UQuestManagerSubsystem>();
    const auto IsSourceHeld = [Manager](FGameplayTag Source) { return Manager && Manager->IsQuestAdvancementHeld(Source); };
    return PrerequisiteExpression.EvaluateWithHolds(WorldState, State, IsSourceHeld);
}

void UQuestNodeBase::ActivateInternal(FGameplayTag InContextualTag)
{
    OnNodeStarted.ExecuteIfBound(this, InContextualTag);
}

void UQuestNodeBase::DeactivateInternal(FGameplayTag InContextualTag)
{
    // Cancel any deferred prereq subscriptions that are still live
    CancelDeferredActivation();
    if (QueuesActivations()) PendingActivationContext = {};
    PendingActivations.Reset();
}

bool UQuestNodeBase::IsActivationCurrent() const
{
    const UGameInstance* Instance = CachedGameInstance.Get();
    const auto* Manager = Instance ? Instance->GetSubsystem<UQuestManagerSubsystem>() : nullptr;
    return !Manager || Manager->IsCurrentRun(ExecutingRun);
}

void UQuestNodeBase::ForwardActivation()
{
    if (!IsActivationCurrent()) return;
    OnNodeForwardActivated.ExecuteIfBound(this);
}

void UQuestNodeBase::ResetTransientState()
{
    // Handles reference a SignalSubsystem from the previous PIE session - now dead. Clearing the map without
    // unsubscribing is safe: the owning subsystem is gone, there's nothing left to unsubscribe from.
    PrereqSubscriptionHandles.Reset();
    ++PrerequisiteWaitSerial;
    DeferredContextualTag = FGameplayTag::EmptyTag;
    bWasGiverGated = false;
    bBypassPrerequisitesOnce = false;
    PendingActivationContext = FQuestObjectiveRuntimeContext{};
    PendingActivations.Reset();
}

bool UQuestNodeBase::CancelDeferredActivation()
{
    DeferredContextualTag = FGameplayTag::EmptyTag;
    if (!IsAwaitingPrerequisite()) return false;

    ++PrerequisiteWaitSerial;
    const int32 Channels = PrereqSubscriptionHandles.Num();
    USignalSubsystem* Signals = CachedGameInstance.IsValid() ? CachedGameInstance->GetSubsystem<USignalSubsystem>() : nullptr;
    FPrereqLeafSubscription::UnsubscribeAll(Signals, PrereqSubscriptionHandles);

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestNodeBase::CancelDeferredActivation : '%s' disarmed - released %d prerequisite channel(s)"),
        GetContextualTag().IsValid() ? *GetContextualTag().ToString() : *GetName(),
        Channels);
    return true;
}

void UQuestNodeBase::EndRun()
{
    CancelDeferredActivation();
    bWasGiverGated = false;
    bBypassPrerequisitesOnce = false;
    PendingActivationContext = FQuestObjectiveRuntimeContext{};
    PendingActivations.Reset();
}

void UQuestNodeBase::DeferActivation(FGameplayTag InContextualTag)
{
    // Cancel any prior deferred subscriptions before re-subscribing. Re-defer means "the cascade is asking us to
    // wait on prereqs again - latest takes precedence." Without this, the subscribe helper's MergeSlot overwrites
    // tracked handles in PrereqSubscriptionHandles with the new ones, orphaning the originals (still firing in the
    // SignalSubsystem, no longer tracked here, can't be cleaned up via UnsubscribeAll). The orphan would call
    // OnPrereq*Handler on future fact events, hitting TryActivateDeferred with a cleared DeferredContextualTag and
    // producing a spurious ActivateInternal(EmptyTag) → spurious Forward. Mirrors DeactivateInternal's cleanup idiom.
    USignalSubsystem* Signals = CachedGameInstance.IsValid() ? CachedGameInstance->GetSubsystem<USignalSubsystem>() : nullptr;
    FPrereqLeafSubscription::UnsubscribeAll(Signals, PrereqSubscriptionHandles);

    DeferredContextualTag = InContextualTag;
    // A publish can still hold a copy of a previous binding after we cancel or start a new wait.
    const uint64 WaitSerial = ++PrerequisiteWaitSerial;
    if (UseSymmetricPrereqSubscription())
    {
        // Symmetric path: Fact leaves get the Removed handler too, so NOT(Fact) wakes when the fact is removed.
        // Path / Resolution / Entry / Outcome leaves are append-only by registry shape - no corresponding "removed"
        // channel exists for them, so the symmetric overload degenerates to monotonic for those leaf kinds.
        FPrereqLeafSubscription::SubscribeLeavesForReevaluation(
            PrerequisiteExpression,
            this,
            &UQuestNodeBase::OnPrereqFactAdded,
            &UQuestNodeBase::OnPrereqFactRemoved,
            &UQuestNodeBase::OnPrereqResolutionRecorded,
            &UQuestNodeBase::OnPrereqEntryRecorded,
            PrereqSubscriptionHandles, WaitSerial);
    }
    else
    {
        FPrereqLeafSubscription::SubscribeLeavesForReevaluation(
            PrerequisiteExpression,
            this,
            &UQuestNodeBase::OnPrereqFactAdded,
            &UQuestNodeBase::OnPrereqResolutionRecorded,
            &UQuestNodeBase::OnPrereqEntryRecorded,
            PrereqSubscriptionHandles, WaitSerial);
    }
}

void UQuestNodeBase::OnPrereqFactAdded(FGameplayTag Channel, const FWorldStateFactAddedEvent& Event, uint64 WaitSerial)
{
    if (WaitSerial != PrerequisiteWaitSerial) return;
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("OnPrereqFactAdded: subscriber='%s' wokeOnChannel='%s' eventFactTag='%s'"),
    DeferredContextualTag.IsValid() ? *DeferredContextualTag.ToString() : TEXT("(utility)"),
    *Channel.ToString(),
    *Event.StateTag.ToString());

    TryActivateDeferred();
}

void UQuestNodeBase::OnPrereqFactRemoved(FGameplayTag Channel, const FWorldStateFactRemovedEvent& Event, uint64 WaitSerial)
{
    if (WaitSerial != PrerequisiteWaitSerial) return;
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("OnPrereqFactRemoved: subscriber='%s' wokeOnChannel='%s' eventFactTag='%s'"),
    DeferredContextualTag.IsValid() ? *DeferredContextualTag.ToString() : TEXT("(utility)"),
    *Channel.ToString(),
    *Event.StateTag.ToString());
    TryActivateDeferred();
}

void UQuestNodeBase::OnPrereqResolutionRecorded(FGameplayTag Channel, const FQuestResolutionRecordedEvent& Event, uint64 WaitSerial)
{
    if (WaitSerial != PrerequisiteWaitSerial) return;
    UE_LOG(LogSimpleQuestActivation, Verbose,
        TEXT("OnPrereqResolutionRecorded: subscriber='%s' wokeOnChannel='%s' eventQuestTag='%s' eventGuid=%s"),
        DeferredContextualTag.IsValid() ? *DeferredContextualTag.ToString() : TEXT("(utility)"),
        *Channel.ToString(),
        *Event.GetQuestTag().ToString(),
        Event.OriginatingEventID.IsValid() ? *Event.OriginatingEventID.AuthoredNodeGuid.ToString(EGuidFormats::Short) : TEXT("(invalid)"));
    TryActivateDeferred();
}

void UQuestNodeBase::OnPrereqEntryRecorded(FGameplayTag Channel, const FQuestEntryRecordedEvent& Event, uint64 WaitSerial)
{
    if (WaitSerial != PrerequisiteWaitSerial) return;
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("OnPrereqEntryRecorded: subscriber='%s' wokeOnChannel='%s' eventQuestTag='%s'"),
        DeferredContextualTag.IsValid() ? *DeferredContextualTag.ToString() : TEXT("(utility)"),
        *Channel.ToString(),
        *Event.GetQuestTag().ToString());
    TryActivateDeferred();
}

void UQuestNodeBase::TryActivateDeferred()
{
    if (!CachedGameInstance.IsValid()) return;

    const bool bSatisfied = EvaluateActivationPrerequisites() == EPrereqTriState::Satisfied;
    UE_LOG(LogSimpleQuestActivation, Verbose,
        TEXT("TryActivateDeferred: subscriber='%s' expression %s - handles=%d"),
        DeferredContextualTag.IsValid() ? *DeferredContextualTag.ToString() : TEXT("(utility)"),
        bSatisfied ? TEXT("SATISFIED, will activate") : TEXT("UNSATISFIED, staying deferred"),
        PrereqSubscriptionHandles.Num());

    if (!bSatisfied)
    {
        OnNodeActivationRefused.ExecuteIfBound(this, DeferredContextualTag);
        return;
    }

    ExecuteActivation(DeferredContextualTag);
}

void UQuestNodeBase::ResolveContextualTag(FName TagName)
{
    ContextualTag = UGameplayTagsManager::Get().RequestGameplayTag(TagName, false);
    NodeInfo.QuestTag = ContextualTag;
    if (!ContextualTag.IsValid())
    {
        UE_LOG(LogSimpleQuestActivation, Warning,
            TEXT("ResolveContextualTag: '%s' is not registered in the runtime tag manager - stale compiled node, skipping. ")
            TEXT("Recompile the owning questline to refresh; if the problem persists, use Stale Quest Tags (Window → Developer Tools → Debug)."),
            *TagName.ToString());
        return;
    }
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ResolveContextualTag: %s → DisplayName='%s'"), *ContextualTag.ToString(), *NodeInfo.DisplayName.ToString());
}

void UQuestNodeBase::ResolveAssetScopedAliasTags(const TArray<FName>& TagNames)
{
    AssetScopedAliasTags.Reset();
    AssetScopedAliasTags.Reserve(TagNames.Num());

    UGameplayTagsManager& Manager = UGameplayTagsManager::Get();
    for (const FName& TagName : TagNames)
    {
        const FGameplayTag Resolved = Manager.RequestGameplayTag(TagName, false);
        if (!Resolved.IsValid())
        {
            UE_LOG(LogSimpleQuestActivation, Warning,
                TEXT("ResolveAssetScopedAliasTags: '%s' is not registered in the runtime tag manager - stale compiled alias, skipping. ")
                TEXT("Recompile the owning questline to refresh; if the problem persists, use Stale Quest Tags (Window → Developer Tools → Debug)."),
                *TagName.ToString());
            continue;
        }
        AssetScopedAliasTags.Add(Resolved);
    }

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ResolveAssetScopedAliasTags: %d alias(es) resolved for '%s'"),
        AssetScopedAliasTags.Num(),
        *ContextualTag.ToString());
}

FQuestPrereqStatus UQuestNodeBase::GetPrerequisiteStatus(const UWorldStateSubsystem* WorldState, const UQuestStateSubsystem* QuestState) const
{
    return PrerequisiteExpression.EvaluateWithLeafStatus(WorldState, QuestState);
}

const TArray<FName>* UQuestNodeBase::GetNextNodesForPath(FName PathIdentity) const
{
    const FQuestPathNodeList* List = NextNodesByPath.Find(PathIdentity);
    return List ? &List->NodeTags : nullptr;
}
