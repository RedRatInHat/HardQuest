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


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRegistrationLifetime, "SimpleQuest.Ownership.OperationLifetime.Registration", QuestCompilePublicationTests::Flags)
bool FQuestRegistrationLifetime::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	TStrongObjectPtr<UQuestlineGraph> Graph(Fixture.Graph);
	Graph->SetQuestlineID(UniqueName());
	auto* First = StartFirst(*Graph);
	TArray<UQuestlineNode_Step*> Steps;
	Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	if (!First || Steps.Num() != 2) return false;
	auto* Second = Steps[1];
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	First->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	First->RefreshOutcomePins();
	FQuestlineGraphCompiler Compiler;
	if (!Wire(First, Solved.GetTagName(), Second, TEXT("Activate")) || !Compiler.Compile(Graph.Get())) return false;

	const FQuestWorld Game;
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
	bool bNotified = false;
	const auto Handle = State->OnAnyRegistryChanged.AddLambda([&]
	{
		if (bNotified) return;
		bNotified = true;
		TArray<UObject*> Objects;
		GetObjectsOfClass(UQuestNodeBase::StaticClass(), Objects);
		int32 Copies = 0;
		for (auto* Object : Objects)
		{
			if (Object->GetOuter() != Manager) continue;
			++Copies;
			QuestOperationLifetime::Retained(*this, Object);
		}
		TestEqual(TEXT("Both runtime steps already exist"), Copies, 2);
		if (!HasAnyErrors()) CollectGarbage(RF_NoFlags);
	});
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Graph.Get());
	State->OnAnyRegistryChanged.Remove(Handle);
	if (!TestTrue(TEXT("Observed first registration"), bNotified) || HasAnyErrors()) return false;
	TestFalse(TEXT("Second step waits"), Game.IsActive(*Graph, TEXT("Second")));
	auto* Live = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, StepTag(*Graph, TEXT("First")));
	if (!CompleteInstance(Live, Solved)) return false;
	TestTrue(TEXT("First step still leads to second"), Game.IsActive(*Graph, TEXT("Second")));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResetLifetime, "SimpleQuest.Ownership.OperationLifetime.Reset", QuestCompilePublicationTests::Flags)
bool FQuestResetLifetime::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	auto& Setting = GetMutableDefault<USimpleQuestSettings>()->QuestManagerClass;
	const TGuardValue<TSoftClassPtr<UQuestManagerSubsystem>> ManagerClass(Setting, UQuestManagerExtensionProbe::StaticClass());
	for (const bool Reverse : {false, true})
	{
		FCountingGraph A, B;
		if (!A.Build() || !B.Build()) return false;
		const FQuestWorld Game;
		for (auto* Graph : {Reverse ? &B : &A, Reverse ? &A : &B})
		{
			auto* Definition = Graph->Source.Graph;
			auto* Listener = NewObject<UQuestReplacementProbe>(Definition);
			Listener->Init();
			Listener->bPassive = Graph == &B;
			auto& Nodes = const_cast<TMap<FName, TObjectPtr<UQuestNodeBase>>&>(Definition->GetCompiledNodes());
			Nodes.Add(FName(Graph == &B ? TEXT("Util_ListenerB") : TEXT("Util_ListenerA")), Listener);
			if (!Graph->Start(Game)) return false;
		}
		TArray<bool> Seen;
		UQuestReplacementProbe::OnRegistration = [&](bool IsB)
		{
			Seen.Add(IsB);
			// The editor can also retain these assets. Only the manager's own GC-visible
			// references demonstrate that reset survives without that unrelated help.
			TArray<UObject*> References;
			FReferenceFinder Finder(References);
			Finder.FindReferences(Game.Instance->GetSubsystem<UQuestManagerSubsystem>());
			TestTrue(TEXT("Reset owns A throughout registration"), References.Contains(A.Source.Graph));
			TestTrue(TEXT("Reset owns B throughout registration"), References.Contains(B.Source.Graph));
			if (Seen.Num() == 1 && !HasAnyErrors()) CollectGarbage(RF_NoFlags);
		};
		ON_SCOPE_EXIT { UQuestReplacementProbe::OnRegistration = nullptr; };
		USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		TestTrue(TEXT("Both listeners registered exactly once"), Seen.Num() == 2 && Seen[0] != Seen[1]);
		TestTrue(TEXT("Reset registers without starting either quest"), !A.Get(Game) && !B.Get(Game));

		// The first callback after replacement is allowed to install a different registry.
		auto* Manager = CastChecked<UQuestManagerExtensionProbe>(Game.Instance->GetSubsystem<UQuestManagerSubsystem>());
		Seen.Reset();
		bool Accepted = false;
		Manager->BeforeStash = [&] { Accepted = USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Game.World, FSimpleQuestSaveSnapshot{}); };
		USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		TestTrue(TEXT("An empty replacement from the stash hook succeeds"), Accepted);
		TestTrue(TEXT("Only the outer reset registers the two listeners"), Seen.Num() == 2 && Seen[0] != Seen[1]);
		const auto& Paths = Manager->GetKnownLoadedGraphPaths();
		TestTrue(TEXT("The nested load owns an empty registry"), !Paths.Contains(FSoftObjectPath(A.Source.Graph)) && !Paths.Contains(FSoftObjectPath(B.Source.Graph)));
	}
	return !HasAnyErrors();
}

#endif
