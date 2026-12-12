// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

namespace QuestPublication
{
	// Graph, display and redirect publication must always share a destination.
	FString ConfigDir();
	FString RedirectDirectory();

#if WITH_DEV_AUTOMATION_TESTS
	TUniqueFunction<void()> IsolateRedirectTransactions();
#endif
}
