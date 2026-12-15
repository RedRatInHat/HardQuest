// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT


#include "Objectives/QuestObjective.h"
#include "Quests/QuestStep.h"
#include "Engine/GameInstance.h"
#include "GameplayTagContainer.h"
#include "SimpleQuestLog.h"
#include "Quests/Types/QuestObjectiveActivationParams.h"
#include "Quests/Types/QuestOutcomeTags.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/SignalSubsystem.h"


void UQuestObjective::TryCompleteObjective_Implementation(const FQuestObjectiveTriggerContext& InContext)
{
	/*----------------------------------------------------------------------------------------------------------------*
	 * Set fields on an FQuestObjectiveTriggerContext and pass it to CompleteObjectiveWithOutcome.
	 * Common fields:
	 *   InContext can be forwarded directly for pass-through, or build a new one:
	 *   FQuestObjectiveTriggerContext OutContext;
	 *   OutContext.TriggeredActor = InContext.TriggeredActor;
	 *   OutContext.Instigator = InContext.Instigator;
	 * Game-specific extension - any desired struct type, such as example user-defined struct FMyKillData:
	 *   OutContext.CustomData = FInstancedStruct::Make<FMyKillData>(Target->GetFName(), DamageType, ...);
	 *----------------------------------------------------------------------------------------------------------------*/

	UE_LOG(LogSimpleQuestActivation, Warning, TEXT("Called parent UQuestObjective::TryCompleteObjective. Override this event to provide quest completion logic."));
}

void UQuestObjective::OnObjectiveActivated_Implementation(const FQuestObjectiveAuthoredConfig& Authored, const FQuestObjectiveRuntimeContext& Runtime)
{
	// Default composition: authored target classes; authored actors unioned with the caller's runtime actors.
	// Subclasses override to compose differently - they have both halves with full provenance.
	TargetClasses = Authored.TargetClasses;
	TargetActors = Authored.TargetActors;
	TargetActors.Append(Runtime.IncomingParams.Config.TargetActors);
}

void UQuestObjective::DispatchOnObjectiveActivated(const FQuestObjectiveAuthoredConfig& Authored, const FQuestObjectiveRuntimeContext& Runtime, FGameplayTag InOwningStepTag)
{
	// Detached objects are also used for authoring previews. A live step initializes its instance once.
	if (bIsReleased || bHasCompleted || OwningStepTag.IsValid()) return;
	OwningStepTag = InOwningStepTag;
	OnObjectiveActivated(Authored, Runtime);
}

UQuestStep* UQuestObjective::LiveOwner() const
{
	auto* Step = GetTypedOuter<UQuestStep>();
	return Step && Step->GetLiveObjective() == this ? Step : nullptr;
}

bool UQuestObjective::CanWriteProgress() const
{
	if (bIsReleased || bHasCompleted) return false;
	const auto* Step = GetTypedOuter<UQuestStep>();
	return !Step || Step->GetLiveObjective() == this;
}

void UQuestObjective::Deliver(FDeliveryKey, const FQuestObjectiveTriggerContext& Trigger)
{
	ExecuteTrigger(Trigger);
}

void UQuestObjective::Deliver(FDeliveryKey, const FSimpleQuestObjectiveSaveState& Progress)
{
	if (!CanWriteProgress()) return;
	const TGuardValue<bool> Scope(bRestoringProgress, true);
	RestoreObjectiveState(Progress);
}

bool UQuestObjective::ConsumeRestore()
{
	if (!CanWriteProgress()) return false;
	if (!GetTypedOuter<UQuestStep>()) return true;
	return std::exchange(bRestoringProgress, false);
}

void UQuestObjective::DispatchTryCompleteObjective(const FQuestObjectiveTriggerContext& InContext)
{
	if (!CanWriteProgress()) return;
	if (auto* Step = GetTypedOuter<UQuestStep>())
	{
		auto* GI = Step->GetWorld() ? Step->GetWorld()->GetGameInstance() : nullptr;
		if (auto* Manager = GI ? GI->GetSubsystem<UQuestManagerSubsystem>() : nullptr)
			Manager->TriggerObjective(*this, InContext);
		return;
	}
	ExecuteTrigger(InContext);
}

void UQuestObjective::ExecuteTrigger(const FQuestObjectiveTriggerContext& InContext)
{
	const auto Updating = GuardQuestStateChange();
	// Nested calls borrow the current context. The outer attempt owns the delayed response.
	if (!ActiveTrigger) LastTriggerContext = InContext;
	const TGuardValue<const FQuestObjectiveTriggerContext*> Attempt(ActiveTrigger, &InContext);
	TryCompleteObjective(InContext);
}

FQuestStateChange UQuestObjective::GuardQuestStateChange() const
{
	const UWorld* World = GetWorld();
	const UGameInstance* Instance = World ? World->GetGameInstance() : nullptr;
	return FQuestStateChange(Instance ? Instance->GetSubsystem<UQuestManagerSubsystem>() : nullptr);
}

FQuestObjectiveTriggerContext UQuestObjective::ResolveTriggerContext(const FQuestObjectiveTriggerContext& AdopterContext) const
{
	const FQuestObjectiveTriggerContext& Origin = ActiveTrigger ? *ActiveTrigger : LastTriggerContext;
	FQuestObjectiveTriggerContext Out = AdopterContext;
	if (!Out.TriggeredActor) Out.TriggeredActor = Origin.TriggeredActor;
	if (!Out.Instigator.IsValid()) Out.Instigator = Origin.Instigator;
	if (!Out.CustomData.IsValid()) Out.CustomData = Origin.CustomData;
	if (!Out.CustomTag.IsValid()) Out.CustomTag = Origin.CustomTag;
	if (Origin.OriginatingTriggerComponent.IsValid()) Out.OriginatingTriggerComponent = Origin.OriginatingTriggerComponent;
	return Out;
}

void UQuestObjective::DispatchOnObjectiveDeactivated(EQuestObjectiveDeactivationReason Reason)
{
	DeactivationReason = Reason;
	if (Reason == EQuestObjectiveDeactivationReason::Interrupted) MarkReleased();
	else OnObjectiveDeactivated();
	// Clear cached identity after the subclass override has had its last chance to read it - keeps GetOwningStepTag()
	// and GetDeactivationReason() honest after the Step releases this Objective.
	DeactivationReason = EQuestObjectiveDeactivationReason::Unspecified;
	OwningStepTag = FGameplayTag();
}

void UQuestObjective::RestoreObjectiveState_Implementation(const FSimpleQuestObjectiveSaveState& State)
{
}

FSimpleQuestObjectiveSaveState UQuestObjective::CaptureObjectiveState_Implementation() const
{
	return FSimpleQuestObjectiveSaveState{};
}

void UQuestObjective::OnObjectiveDeactivated_Implementation()
{
	UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestObjective::OnObjectiveDeactivated_Implementation - base no-op. Override in "
		"subclass to unsubscribe from external event sources, tear down UI handles, release timers, etc. (%s)"), *GetFullName());
}

TArray<FGameplayTag> UQuestObjective::GetPossibleOutcomes() const
{
	return {};
}

bool UQuestObjective::WarnIfReleased(const TCHAR* EntryPoint) const
{
	if (!bIsReleased) return false;

	UE_LOG(LogSimpleQuestActivation, Warning,
		TEXT("%s: '%s' was released by its owning Step, so nothing in the framework is listening any more. Work placed ")
		TEXT("after a Complete Objective node runs for the rest of that frame - this call arrived later, from a timer, a ")
		TEXT("Delay, or an async callback. Publish before yielding, or move the work into the next Step."),
		EntryPoint, *GetFullName());
	return true;
}

void UQuestObjective::CompleteObjectiveWithOutcome(FGameplayTag OutcomeTag, FName PathIdentity, const FQuestObjectiveTriggerContext& InCompletionContext, const FQuestObjectiveActivationParams& InForwardParams)
{
	// *** ONE COMPLETION PER ACTIVATION. *** Set before the broadcast, not after, so a re-entrant call from inside
	// the cascade is refused too. This is the same rule RefuseOverlappingExitAttribution enforces at compile time
	// for the graph - a single activation resolving twice breaks resolution history, Grant Once, and any
	// prerequisite that counts completions - stated here so Blueprint cannot do what the compiler forbids.
	if (bHasCompleted)
	{
		UE_LOG(LogSimpleQuestActivation, Warning,
			TEXT("CompleteObjectiveWithOutcome: '%s' has already completed; refusing a second completion with outcome '%s'. ")
			TEXT("A Step resolves once per activation. Work placed after a Complete Objective node is supported, but a ")
			TEXT("second completion is not - put mutually exclusive completions on separate branches instead."),
			*GetFullName(), *OutcomeTag.ToString());
		return;
	}

	// Any Outcome is a property of a WIRE, not a value a Step can end on. Completing with it resolves the Step on a
	// path nothing can match, so downstream prerequisites and OutcomeFilters silently never fire while the routing
	// still appears to work. Refused rather than warned: there is no legitimate use.
	if (OutcomeTag == TAG_Outcome_AnyOutcome)
	{
		UE_LOG(LogSimpleQuestActivation, Warning,
			TEXT("CompleteObjectiveWithOutcome: '%s' tried to complete with Any Outcome. Any Outcome describes a pin that ")
			TEXT("fires regardless of outcome - it is not an outcome. Pick one this Objective's class declares."),
			*GetFullName());
		return;
	}

	// A released Objective can still reach here with bHasCompleted false - it was interrupted rather than completed.
	// Refused rather than warned-and-continued like the pure publishes below: this one MUTATES state, and letting it
	// set bHasCompleted / CompletionContext on an Objective nobody is bound to resolves nothing while making a later
	// legitimate completion impossible.
	if (WarnIfReleased(TEXT("CompleteObjectiveWithOutcome"))) return;

	const auto Updating = GuardQuestStateChange();
	bHasCompleted = true;
	
	const FQuestObjectiveTriggerContext Effective = ResolveTriggerContext(InCompletionContext);
	CompletionContext = Effective;
	ForwardActivationParams = InForwardParams;
	
	// Carry the completer's attribution downstream when the caller supplied no forward params of its own, so rewards
	// (and any downstream node) see who/what completed this. Lineage (Origin*) is set by the chain, not here.
	if (!ForwardActivationParams.Instigator.IsValid()) ForwardActivationParams.Instigator = Effective.Instigator;
	if (!ForwardActivationParams.CustomData.IsValid()) ForwardActivationParams.CustomData = Effective.CustomData;
	if (!ForwardActivationParams.CustomTag.IsValid())  ForwardActivationParams.CustomTag  = Effective.CustomTag;
	
	// Auto-derive PathIdentity from OutcomeTag.GetTagName() when caller didn't supply one explicitly. Static K2
	// placements supply NAME_None and depend on this fallback for back-compat; dynamic K2 placements supply an
	// explicit PathIdentity from the node's authored PathName.
	const FName ResolvedPath = PathIdentity.IsNone() ? OutcomeTag.GetTagName() : PathIdentity;
	if (auto* Owner = LiveOwner()) Owner->OnObjectiveComplete(OutcomeTag, ResolvedPath);
	if (bIsReleased) return;
	OnQuestObjectiveComplete.Broadcast(OutcomeTag, ResolvedPath);

	// No forced teardown. The Step releases its reference at the end of THIS frame (UQuestStep::ScheduleCompletedObjectiveRelease) -
	// which is what keeps the rest of this execution chain working - and garbage collection takes the objective once
	// that last reference goes.
}

void UQuestObjective::ReportProgress(const FQuestObjectiveTriggerContext& ProgressContext)
{
	if (WarnIfReleased(TEXT("ReportProgress"))) return;
	const auto Updating = GuardQuestStateChange();
	const FQuestObjectiveTriggerContext Effective = ResolveTriggerContext(ProgressContext);
	UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ReportProgress: %d/%d - %s"), Effective.CurrentCount, Effective.RequiredCount, *GetFullName());
	if (auto* Owner = LiveOwner()) Owner->OnObjectiveProgress(Effective);
	if (bIsReleased) return;
	OnQuestObjectiveProgress.Broadcast(Effective);
}

void UQuestObjective::RefuseTrigger(FGameplayTag RefusalReason, const FQuestObjectiveTriggerContext& TriggerContext)
{
	if (WarnIfReleased(TEXT("RefuseTrigger"))) return;
	const FQuestObjectiveTriggerContext Effective = ResolveTriggerContext(TriggerContext);
	UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestObjective::RefuseTrigger : Reason=%s, TriggeredActor=%s - %s"),
		*RefusalReason.ToString(),
		Effective.TriggeredActor ? *Effective.TriggeredActor->GetName() : TEXT("(none)"),
		*GetFullName());
	if (auto* Owner = LiveOwner()) Owner->OnObjectiveRefused(RefusalReason, Effective);
	if (bIsReleased) return;
	OnQuestObjectiveRefused.Broadcast(RefusalReason, Effective);
}

void UQuestObjective::PublishTriggerDeactivation(FGameplayTag OutcomeTag, const FQuestObjectiveTriggerContext& FinalContext)
{
	if (WarnIfReleased(TEXT("PublishTriggerDeactivation"))) return;
	const FQuestObjectiveTriggerContext Effective = ResolveTriggerContext(FinalContext);
	UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestObjective::PublishTriggerDeactivation : Outcome=%s - %s"),
		*OutcomeTag.ToString(),
		*GetFullName());
	if (auto* Owner = LiveOwner()) Owner->OnObjectiveTriggerDeactivation(OutcomeTag, Effective);
	if (bIsReleased) return;
	OnQuestObjectiveTriggerDeactivation.Broadcast(OutcomeTag, Effective);
}

void UQuestObjective::PublishTriggerSatisfied(const FQuestObjectiveTriggerContext& TriggerContext)
{
	if (WarnIfReleased(TEXT("PublishTriggerSatisfied"))) return;
	const FQuestObjectiveTriggerContext Effective = ResolveTriggerContext(TriggerContext);
	UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestObjective::PublishTriggerSatisfied : actor=%s - %s"),
		Effective.TriggeredActor ? *Effective.TriggeredActor->GetName() : TEXT("null"),
		*GetFullName());
	if (auto* Owner = LiveOwner()) Owner->OnObjectiveTriggerSatisfied(Effective);
	if (bIsReleased) return;
	OnQuestObjectiveTriggerSatisfied.Broadcast(Effective);
}

void UQuestObjective::MarkReleased()
{
	if (bIsReleased) return;
	bIsReleased = true;
	const auto* GI = GetWorld() ? GetWorld()->GetGameInstance() : nullptr;
	auto* State = GI ? GI->GetSubsystem<UQuestStateSubsystem>() : nullptr;
	const auto Lifetime = State ? State->Delivery : nullptr;
	TOptional<TGuardValue<bool>> Cleanup;
	if (Lifetime) Cleanup.Emplace(Lifetime->bCleanupOnly, true);
	if (DeactivationReason == EQuestObjectiveDeactivationReason::Interrupted) OnObjectiveDeactivated();
	if (!State) return;
	// Remove first, then notify. A receiver may legitimately re-enter this code.
	TArray<TWeakObjectPtr<UObject>> Targets;
	for (auto It = State->TargetOwners.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid()) It.RemoveCurrent();
		else if (It.Value().Owners.Contains(this)) Targets.Add(It.Key());
	}
	for (const auto& Target : Targets) EnableTargetObject(Target.Get(), false);
}

void UQuestObjective::EnableTargetObject(UObject* Target, bool bIsTargetEnabled) const
{
	if (!IsValid(Target) || (bIsReleased && bIsTargetEnabled)) return;
	auto* GI = GetWorld() ? GetWorld()->GetGameInstance() : nullptr;
	auto* State = GI ? GI->GetSubsystem<UQuestStateSubsystem>() : nullptr;
	if (!State)
	{
		if (!bIsReleased) OnEnableTarget.Broadcast(Target, bIsTargetEnabled);
		return;
	}

	auto& Use = State->TargetOwners.FindOrAdd(Target);
	for (auto It = Use.Owners.CreateIterator(); It; ++It)
		if (!It->IsValid()) It.RemoveCurrent();
	if (bIsTargetEnabled)
	{
		if (Use.Owners.IsEmpty()) Use.Disable = nullptr;
		Use.Owners.Add(this);
		if (Use.Disable) return;
		const auto Listeners = OnEnableTarget.GetAllObjects();
		if (Listeners.IsEmpty()) return;
		// The original external audience keeps its matching release. A handler bound to
		// the objective itself has a shorter lifetime and can transfer to the last owner.
		const TWeakObjectPtr<const UQuestObjective> LocalHandler(Listeners.Contains(this) ? this : nullptr);
		Use.Disable = [Notify = OnEnableTarget, LocalHandler](UObject* Object, const UQuestObjective& LastOwner)
		{
			if (LocalHandler.IsStale())
			{
				auto Successor = LastOwner.OnEnableTarget;
				for (const auto* Listener : Successor.GetAllObjects())
					if (Listener != &LastOwner) Successor.RemoveAll(Listener);
				Successor.Broadcast(Object, false);
			}
			Notify.Broadcast(Object, false);
		};
		OnEnableTarget.Broadcast(Target, true);
		return;
	}

	// Remove ownership before calling out. No reference into the map survives reentry.
	const bool Owned = Use.Owners.Remove(this) != 0;
	if (!Use.Owners.IsEmpty()) return;
	auto Disable = MoveTemp(Use.Disable);
	State->TargetOwners.Remove(Target);
	if (Owned && Disable) Disable(Target, *this);
	else if (!bIsReleased) OnEnableTarget.Broadcast(Target, false); // standalone trigger notification
}

void UQuestObjective::EnableQuestTargetActors(bool bIsTargetEnabled)
{
	for (const auto Target : TargetActors)
	{
		if (AActor* TargetActor = Target.LoadSynchronous())
		{
			UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestObjective::EnableQuestTargetActor : enabling target actor: %s"), *TargetActor->GetFName().ToString());
			EnableTargetObject(TargetActor, bIsTargetEnabled);
		}
	}
}

void UQuestObjective::EnableQuestTargetClasses(bool bIsTargetEnabled) const
{
	for (const TSoftClassPtr<AActor>& SoftClass  : TargetClasses)
	{
		// Synchronous load at use time - designer authored a soft ref, hard UClass is only needed here.
		if (UClass* Loaded = SoftClass.LoadSynchronous())
		{
			EnableTargetObject(Loaded, bIsTargetEnabled);
		}
	}
}

TArray<FGameplayTag> UQuestObjective::GetOwningStepAliasTags() const
{
	if (!OwningStepTag.IsValid()) return {};
	const UWorld* World = GetWorld();
	if (!World) return {};
	const UGameInstance* GI = World->GetGameInstance();
	if (!GI) return {};
	const UQuestStateSubsystem* QSS = GI->GetSubsystem<UQuestStateSubsystem>();
	if (!QSS) return {};
	return QSS->GetAssetScopedAliasTagsForCanonical(OwningStepTag);
}

TArray<FQuestRoleSourceInfo> UQuestObjective::GetTriggersTargetingThisStep() const
{
	if (!OwningStepTag.IsValid()) return {};
	const UWorld* World = GetWorld();
	if (!World) return {};
	const UGameInstance* GI = World->GetGameInstance();
	if (!GI) return {};
	const UQuestStateSubsystem* QSS = GI->GetSubsystem<UQuestStateSubsystem>();
	return QSS ? QSS->GetActiveTriggersForTag(OwningStepTag) : TArray<FQuestRoleSourceInfo>{};
}

TArray<FQuestRoleSourceInfo> UQuestObjective::GetGiversTargetingThisStep() const
{
	if (!OwningStepTag.IsValid()) return {};
	const UWorld* World = GetWorld();
	if (!World) return {};
	const UGameInstance* GI = World->GetGameInstance();
	if (!GI) return {};
	const UQuestStateSubsystem* QSS = GI->GetSubsystem<UQuestStateSubsystem>();
	return QSS ? QSS->GetActiveGiversForTag(OwningStepTag) : TArray<FQuestRoleSourceInfo>{};
}

