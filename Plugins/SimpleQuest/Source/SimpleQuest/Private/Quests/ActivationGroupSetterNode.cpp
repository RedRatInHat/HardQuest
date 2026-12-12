// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/ActivationGroupSetterNode.h"

#include "SimpleQuestLog.h"
#include "Events/QuestActivationGroupTriggeredEvent.h"
#include "Subsystems/SignalSubsystem.h"

void UActivationGroupSetterNode::ActivateInternal(FGameplayTag InContextualTag)
{
    // Intentionally skips Super — utility nodes do not write Active or publish FQuestStartedEvent.

    UGameInstance* GI = CachedGameInstance.Get();
    if (!GI || !GroupTag.IsValid())
    {
        ForwardActivation();
        return;
    }

    if (USignalSubsystem* Signals = GI->GetSubsystem<USignalSubsystem>())
    {
        const auto& Context = ExecutingActivation ? *ExecutingActivation : PendingActivationContext;
        const auto& Incoming = Context.IncomingParams;
        const FName ProvenanceSource = !Incoming.OriginChain.IsEmpty()
            ? Incoming.OriginChain.Last().GetTagName()
            : NAME_None;

        const FQuestActivationGroupTriggeredEvent Event(GroupTag, Context, ProvenanceSource);
        Signals->PublishMessage(GroupTag, Event);

        UE_LOG(LogSimpleQuestActivation, Verbose,
            TEXT("ActivationGroupSetter '%s' published transient signal — source='%s' chain-depth=%d eventGuid=%s"),
            *GroupTag.ToString(),
            *ProvenanceSource.ToString(),
            Event.OriginChain.Num(),
            *Event.OriginatingEventID.AuthoredNodeGuid.ToString(EGuidFormats::Short));
    }

    ForwardActivation();
}
