// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"

namespace
{
    // Only invoked by the headless runner, before its first test. Parameterized
    // tests supply the case paths through GetTests just as they do for the worker.
    FAutoConsoleCommand WriteQuestInventory(TEXT("Quest.WriteTestInventory"),
        TEXT("Record eligible suite names for the current automation run."),
        FConsoleCommandDelegate::CreateLambda([]
        {
            FString Folder;
            if (!FParse::Value(FCommandLine::Get(), TEXT("ReportExportPath="), Folder)) return;
            auto& Framework = FAutomationTestFramework::Get();
            Framework.LoadTestModules();
            Framework.SetRequestedTestFilter(EAutomationTestFlags::SmokeFilter | EAutomationTestFlags::EngineFilter |
                EAutomationTestFlags::ProductFilter | EAutomationTestFlags::PerfFilter);
            TArray<FAutomationTestInfo> Tests;
            Framework.GetValidTestNames(Tests);
            TArray<FString> Cases;
            for (const auto& Test : Tests)
            {
                const FString& Path = Test.GetFullTestPath();
                if (Path.StartsWith(TEXT("SimpleQuest.")) || Path.StartsWith(TEXT("SimpleCore.")) ||
                    Path.StartsWith(TEXT("SimpleUI."))) Cases.Add(Path);
            }
            Cases.Sort();
            if (!FFileHelper::SaveStringArrayToFile(Cases, *(Folder / TEXT("registered.txt")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
                UE_LOG(LogTemp, Error, TEXT("Cannot write test inventory in %s"), *Folder);
        }));
}
#endif
