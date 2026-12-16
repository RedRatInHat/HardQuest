// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/QuestPlacementFixture.h"
#include "Tests/QuestManagerExtensionProbe.h"
#include "Settings/SimpleQuestSettings.h"
#include "HAL/IConsoleManager.h"
#include "Resolver/QuestDataFormatRegistry.h"
#include "Resolver/TsvQuestDataFormat.h"
#include "Misc/StringOutputDevice.h"
#include "Tests/QuestCompileRewardObserver.h"
#include "GameFramework/SaveGame.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/EngineVersionComparison.h"
#include "Misc/ScopeExit.h"
#include "Quests/QuestNodeBase.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "UObject/ReferenceChainSearch.h"
#include "UObject/UObjectHash.h"

namespace QuestOperationLifetime
{
	// Collecting an unowned object while production code is about to use it would
	// crash the editor. Check reachability first, then exercise a real collection.
	static bool Retained(FAutomationTestBase& Test, UObject* Object)
	{
		// A direct strong reference is itself a GC root; it need not have
		// an inbound chain from a different object.
#if UE_VERSION_OLDER_THAN(5, 7, 0)
		if (Object->HasAnyInternalFlags(EInternalObjectFlags::RefCounted)) return true;
#else
		if (Object->GetRefCount() > 0) return true;
#endif
		const FReferenceChainSearch Search(Object, EReferenceChainSearchMode::Shortest);
		return Test.TestTrue(FString::Printf(TEXT("Reachable during notification: %s"), *Object->GetName()),
			!Search.GetReferenceChains().IsEmpty());
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPartLifetime, "SimpleQuest.Ownership.OperationLifetime.Composite", QuestCompilePublicationTests::Flags)
bool FQuestPartLifetime::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using FProbe = UQuestEditingObjectiveProbe;
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	for (bool bShared : {false, true})
	{
		FCountingGraph Graph;
		const FQuestWorld Game;
		if (!Graph.Build(FProbe::StaticClass())) return false;
		TStrongObjectPtr<FProbe> Root(Cast<FProbe>(Graph.Start(Game)));
		auto* Target = Game.World->SpawnActor<AActor>();
		if (!Root.IsValid() || !Target) return false;
		Target->SetActorHiddenInGame(true);
		TStrongObjectPtr<FProbe> View(NewObject<FProbe>());
		View->ApplyTarget = [](UObject* Object, bool bEnabled) { CastChecked<AActor>(Object)->SetActorHiddenInGame(!bEnabled); };
		Game.Instance->GetSubsystem<UQuestStateSubsystem>()->OnQuestTargetVisibility.AddDynamic(View.Get(), &FProbe::RecordTarget);
		TStrongObjectPtr<FProbe> Other(NewObject<FProbe>(Target));
		TStrongObjectPtr<FProbe> Child(NewObject<FProbe>(Root.Get()));
		Child->DispatchOnObjectiveActivated({}, {}, Graph.Tag);
		// Observe the local claim separately. A later owner could otherwise
		// prune an expired weak entry and mask a missed release.
		Child->OnEnableTarget.AddDynamic(Root.Get(), &FProbe::RecordTarget);
		Child->SetTarget(Target, true);
		if (bShared) Other->SetTarget(Target, true);
		Root->OnCompletedDeactivation = [&] { Child->DispatchOnObjectiveDeactivated(Root->GetDeactivationReason()); };
		if (!CompleteInstance(Root.Get(), Solved)) return false;
		TestEqual(TEXT("One successful child callback"), Child->CompletionHooks, 1);
		TestFalse(TEXT("Success defers release"), Root->IsReleased());
		TestFalse(TEXT("Target remains visible until release"), Target->IsHidden());

		TWeakObjectPtr<FProbe> WeakChild(Child.Get());
		Child.Reset();
		CollectGarbage(RF_NoFlags);
		TestTrue(TEXT("The child survives until its claim can be released"), WeakChild.IsValid());
		Game.World->GetTimerManager().Tick(0.01f);
		TestTrue(TEXT("Deferred release ran"), Root->IsReleased());
		if (const auto* Released = WeakChild.Get())
		{
			TestEqual(TEXT("Silent release does not repeat completion"), Released->CompletionHooks, 1);
			TestEqual(TEXT("Successful child was never interrupted"), Released->Interruptions, 0);
		}
		TestEqual(TEXT("Child releases its own claim at the tick"), Root->TargetTransitions, TArray<bool>{true, false});
		if (bShared)
		{
			TestFalse(TEXT("Other owner keeps the actor visible"), Target->IsHidden());
			TestEqual(TEXT("No transient disable"), View->TargetTransitions, TArray<bool>{true});
			Other->SetTarget(Target, false);
		}
		TestTrue(TEXT("Last release hides the actor"), Target->IsHidden());
		TestEqual(TEXT("Exactly one visibility pair"), View->TargetTransitions, TArray<bool>{true, false});
		CollectGarbage(RF_NoFlags);
		TestFalse(TEXT("No child retained past release"), WeakChild.IsValid());
	}
	return !HasAnyErrors();
}

#endif
