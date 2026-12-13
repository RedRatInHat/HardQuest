// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT
#pragma once

#include "CoreGlobals.h"
#include "Quests/QuestlineGraph.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

namespace QuestGraphStaging
{
    /** A simulation needs the author's root, owned subobjects and stable identities.
     * External linked assets remain references and are read-only during verification. */
    inline UQuestlineGraph* Copy(UQuestlineGraph& Author)
    {
        TGuardValue<ITransaction*> SuppressTransactions(GUndo, nullptr);
        UPackage* Stage = CreatePackage(*(TEXT("/Temp/QuestSource_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
        Stage->SetFlags(RF_Transient);
        // Run the normal post-load hooks to bind nested graph notifications. The copy
        // did not come from disk, so it must not run migrations that mint new asset IDs.
        FObjectDuplicationParameters Params(&Author, Stage);
        Params.DestName = Author.GetFName();
        Params.DuplicateMode = EDuplicateMode::PIE;
        Params.FlagMask &= ~(RF_Public | RF_Standalone | RF_Transactional | RF_WasLoaded);
        return Cast<UQuestlineGraph>(StaticDuplicateObjectEx(Params));
    }
}
