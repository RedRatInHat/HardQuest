// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/PrereqGateNode.h"

void UPrereqGateNode::ActivateInternal(FGameplayTag InContextualTag)
{
	// Intentionally skips Super - gate is a utility node and does not write Live or publish FQuestStartedEvent.
	// The prereq evaluation + deferral happens in Super::Activate; this method runs when prereqs are confirmed
	// satisfied (immediately at activation, or after deferred wake-up via the OnPrereq* handlers).

	const FOriginatingEventID WakeEvent = GetLastIncomingEventID();
	TSet<FOriginatingEventID> Forwarded;
	for (auto& Attempt : DrainPendingActivations())
	{
		auto& Incoming = Attempt.IncomingParams.OriginatingEventID;
		if (!Incoming.IsValid()) Incoming = WakeEvent;
		if (Incoming.IsValid())
		{
			if (Incoming == LastFiredEventID || Forwarded.Contains(Incoming)) continue;
			Forwarded.Add(Incoming);
		}
		LastFiredEventID = Incoming;
		TGuardValue<const FQuestObjectiveRuntimeContext*> Context(ExecutingActivation, &Attempt);
		ForwardActivation();
	}
}

void UPrereqGateNode::ResetTransientState()
{
	Super::ResetTransientState();
	LastFiredEventID = FOriginatingEventID{};
}

void UPrereqGateNode::EndRun()
{
	Super::EndRun();
	LastFiredEventID = FOriginatingEventID{};
}

