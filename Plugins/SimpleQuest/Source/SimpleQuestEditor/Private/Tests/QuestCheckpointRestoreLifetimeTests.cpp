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


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestQuickStartLifetime, "SimpleQuest.Ownership.OperationLifetime.QuickStart", QuestCompilePublicationTests::Flags)
bool FQuestQuickStartLifetime::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FQuestWorld Game;
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	auto* Type = FindObjectChecked<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveGame"));
	auto* Service = Game.Instance->GetSubsystemBase(FindObjectChecked<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveSubsystem")));
	const auto* Pending = FindFProperty<FObjectPropertyBase>(Service->GetClass(), TEXT("PendingRestore"));
	const auto* Gold = FindFProperty<FIntProperty>(Type, TEXT("GoldTotal"));
	const FString Slot = UniqueName();
	const FString Path = Slot + TEXT(".v2");
	auto* Original = UGameplayStatics::CreateSaveGameObject(Type);
	const auto* Snapshot = FindFProperty<FStructProperty>(Type, TEXT("Snapshot"));
	const auto* Level = FindFProperty<FNameProperty>(Type, TEXT("LevelName"));
	if (!Pending || !Gold || !Snapshot || !Level || !Original) return false;
	auto& Data = *Snapshot->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Original);
	if (USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Data) != EQuestSnapshotCaptureResult::Captured) return false;
	// Standalone fixture worlds have no disk package to travel to.
	Level->SetPropertyValue_InContainer(Original, FName(TEXT("/Engine/Maps/Entry")));
	Gold->SetPropertyValue_InContainer(Original, 77);
	if (!UGameplayStatics::SaveGameToSlot(Original, Path, 0)) return false;
	ON_SCOPE_EXIT { UGameplayStatics::DeleteGameInSlot(Path, 0); };

	TArray<UObject*> Previous;
	GetObjectsOfClass(Type, Previous);
	TWeakObjectPtr<UObject> Loaded;
	const auto Handle = State->OnAnyRegistryChanged.AddLambda([&]
	{
		if (Loaded.IsValid()) return;
		TArray<UObject*> Files;
		GetObjectsOfClass(Type, Files);
		Files.RemoveAll([&](UObject* File) { return Previous.Contains(File); });
		if (!TestEqual(TEXT("One newly loaded file"), Files.Num(), 1)) return;
		Loaded = Files[0];
		TestNull(TEXT("No premature publication"), Pending->GetObjectPropertyValue_InContainer(Service));
		if (QuestOperationLifetime::Retained(*this, Loaded.Get())) CollectGarbage(RF_NoFlags);
	});
	auto* Load = Service->FindFunctionChecked(TEXT("RequestLoad"));
	FStructOnScope Params(Load);
	*FindFProperty<FStrProperty>(Load, TEXT("SlotName"))->ContainerPtrToValuePtr<FString>(Params.GetStructMemory()) = Slot;
	Service->ProcessEvent(Load, Params.GetStructMemory());
	State->OnAnyRegistryChanged.Remove(Handle);
	if (!TestTrue(TEXT("File survived the callback"), Loaded.IsValid())) return false;
	TestTrue(TEXT("The same file awaits delivery"), Pending->GetObjectPropertyValue_InContainer(Service) == Loaded.Get());
	TestEqual(TEXT("Non-quest data survived"), Gold->GetPropertyValue_InContainer(Loaded.Get()), 77);
	return !HasAnyErrors();
}

#endif
