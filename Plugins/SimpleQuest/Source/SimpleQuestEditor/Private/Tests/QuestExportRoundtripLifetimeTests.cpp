// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/QuestPlacementFixture.h"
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


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRoundTripLifetime, "SimpleQuest.Ownership.OperationLifetime.RoundTrip", QuestCompilePublicationTests::Flags)
bool FQuestRoundTripLifetime::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Fixture;
	if (!Fixture.Build()) return false;
	TStrongObjectPtr<UQuestlineGraph> Author(Fixture.Source.Graph);
	// Read at the export boundary, after the compiler/importer has returned.
	// A private format keeps the project's compiler and built-in formats untouched.
	struct FObservedFormat final : ISimpleQuestDataFormat
	{
		explicit FObservedFormat(TFunctionRef<void()> InWatch) : Watch(InWatch) {}
		FString FormatName() const override { return TEXT("LifetimeTSV"); }
		FString FileExtension() const override { return TEXT("tsv"); }
		bool ReadBundle(const TMap<FString, FString>& Files, FQuestDataBundle& Bundle) override
		{
			return FTsvQuestDataFormat().ReadBundle(Files, Bundle);
		}
		bool WriteBundle(const FQuestDataBundle& Bundle, TMap<FString, FString>& Files) override
		{
			Watch();
			return FTsvQuestDataFormat().WriteBundle(Bundle, Files);
		}
		TFunctionRef<void()> Watch;
	};
	TSet<TWeakObjectPtr<UObject>> Copies;
	int32 Exports = 0;
	auto Watch = [&]
	{
		++Exports;
		TArray<UObject*> Objects;
		GetObjectsOfClass(UQuestlineGraph::StaticClass(), Objects);
		for (auto* Object : Objects)
		{
			auto* Graph = CastChecked<UQuestlineGraph>(Object);
			if (Graph == Author.Get() || !Graph->QuestlineEdGraph || Graph->GetEffectiveID() != Author->GetEffectiveID()) continue;
			Copies.Add(Graph);
			QuestOperationLifetime::Retained(*this, Graph);
		}
		TestEqual(TEXT("Each export reads a distinct definition"), Copies.Num(), Exports);
		if (!HasAnyErrors()) CollectGarbage(RF_NoFlags);
	};
	auto& Formats = FQuestDataFormatRegistry::Get();
	const FString Name = FObservedFormat(Watch).FormatName();
	if (!TestFalse(TEXT("Test format name available"), Formats.IsRegistered(Name))) return false;
	Formats.RegisterFormat(Name, FQuestDataFormatFactoryDelegate::CreateLambda([&]() -> TUniquePtr<ISimpleQuestDataFormat>
	{
		return MakeUnique<FObservedFormat>(Watch);
	}));
	ON_SCOPE_EXIT { Formats.UnregisterFormat(Name); };
	FStringOutputDevice Output;
	const FString Command = TEXT("SimpleQuest.RoundTrip ") + Author->GetPathName() + TEXT(" /Temp/") + UniqueName() + TEXT(" --format=") + Name;
	TestTrue(TEXT("RoundTrip command executed"), IConsoleManager::Get().ProcessUserConsoleInput(*Command, Output, nullptr));
	TestEqual(TEXT("Both temporary definitions exported"), Exports, 2);
	TestTrue(TEXT("Both models survived export and comparison"), Output.Contains(TEXT("authored PASS (0), compiled PASS (0)")));
	if (HasAnyErrors()) return false;
	CollectGarbage(RF_NoFlags);
	for (const auto& Copy : Copies) TestFalse(TEXT("No lingering owner after verification"), Copy.IsValid());
	return !HasAnyErrors();
}

#endif
