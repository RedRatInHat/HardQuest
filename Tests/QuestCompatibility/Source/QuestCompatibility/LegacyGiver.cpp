// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"
#include "QuestReceipt.h"
#include "Components/QuestGiverComponent.h"
#include "Subsystems/SignalSubsystem.h"
#include "Engine/Blueprint.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/World.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "UObject/SavePackage.h"

namespace QuestCompatibility
{
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLegacyOfferOrder, "Compatibility.Quest.OfferOrder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FLegacyOfferOrder::RunTest(const FString&)
{
	const auto First = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const auto Second = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Reward.Experience"));
	const auto Channel = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.GiverRegistered"));
	const bool bWrite = FParse::Param(FCommandLine::Get(), TEXT("WriteQuestCompatibilityFixtures"));
	TStrongObjectPtr<UGameInstance> Game(NewObject<UGameInstance>(GEngine));
	Game->InitializeStandalone();
	auto* World = Game->GetWorld();
	if (!World) return false;
	ON_SCOPE_EXIT
	{
		Game->Shutdown();
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};
	auto* Signals = Game->GetSubsystem<USignalSubsystem>();
	if (!Signals) return false;
	TStrongObjectPtr<UCompatibilityReceipt> Receipt(NewObject<UCompatibilityReceipt>());
	const auto Handle = Signals->SubscribeMessage<FQuestGiverRegisteredEvent>(
		Channel, Receipt.Get(), &UCompatibilityReceipt::ObserveRegistration);
	ON_SCOPE_EXIT { Signals->UnsubscribeMessage(Channel, Handle); };

	for (const bool bReverse : {false, true})
	{
		const FString Name = bReverse ? TEXT("BP_Reverse") : TEXT("BP_Forward");
		const FString PackageName = TEXT("/QuestConsumer/") + Name;
		const FString Filename = FPaths::ProjectSavedDir() / TEXT("QuestConsumer") / (Name + TEXT(".uasset"));
		if (FPaths::FileExists(Filename) == bWrite) return false;
		FGameplayTagContainer Offers;
		Offers.AddTag(bReverse ? Second : First);
		Offers.AddTag(bReverse ? First : Second);
		const auto& Expected = Offers.GetGameplayTagArray();
		UBlueprint* Asset = nullptr;
		if (bWrite)
		{
			auto* Package = CreatePackage(*PackageName);
			Asset = FKismetEditorUtilities::CreateBlueprint(AActor::StaticClass(), Package, *Name, BPTYPE_Normal);
			if (!Asset || !Asset->SimpleConstructionScript) return false;
			auto* Node = Asset->SimpleConstructionScript->CreateNode(UQuestGiverComponent::StaticClass(), TEXT("Offers"));
			Asset->SimpleConstructionScript->AddNode(Node);
			CastChecked<UQuestGiverComponent>(Node->ComponentTemplate)->AddTagsToGive(Offers);
			FKismetEditorUtilities::CompileBlueprint(Asset);
			FSavePackageArgs Args;
			Args.TopLevelFlags = RF_Standalone | RF_Public;
			Args.SaveFlags = SAVE_NoError;
			if (!UPackage::SavePackage(Package, Asset, *Filename, Args)) return false;
		}
		else
		{
			Asset = LoadObject<UBlueprint>(nullptr, *(PackageName + TEXT(".") + Name));
			if (!Asset) return false;
			FKismetEditorUtilities::CompileBlueprint(Asset);
		}
		if (!Asset->GeneratedClass || !Asset->SimpleConstructionScript || Asset->Status == BS_Error) return false;
		const auto* Node = Asset->SimpleConstructionScript->FindSCSNode(TEXT("Offers"));
		const auto* Template = Node ? Cast<UQuestGiverComponent>(Node->ComponentTemplate) : nullptr;
		if (!TestTrue(TEXT("Legacy template contains the original order"), Template &&
			Template->GetQuestTagsToGive().GetGameplayTagArray() == Expected)) return false;

		for (const bool bInstance : {false, true})
		{
			Receipt->Declarations.Reset();
			auto* Actor = World->SpawnActor<AActor>(bInstance ? AActor::StaticClass() : Asset->GeneratedClass.Get());
			if (!Actor) return false;
			if (bInstance)
			{
				auto* Instance = NewObject<UQuestGiverComponent>(Actor);
				Actor->AddInstanceComponent(Instance);
				Instance->AddTagsToGive(Offers);
				Instance->RegisterComponent();
			}
			auto* Giver = Actor->FindComponentByClass<UQuestGiverComponent>();
			if (!Giver) return false;
			if (!Giver->HasBeenInitialized()) static_cast<UActorComponent*>(Giver)->InitializeComponent();
			TestTrue(TEXT("Instance keeps the configured order"), Giver->GetQuestTagsToGive().GetGameplayTagArray() == Expected);
			TestTrue(TEXT("The signal bus observes those two declarations exactly once, in order"), Receipt->Declarations == Expected);
			Actor->Destroy();
		}
	}
	return !HasAnyErrors();
}
}
