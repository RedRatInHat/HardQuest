// SPDX-License-Identifier: MIT
#if WITH_DEV_AUTOMATION_TESTS
#include "Tests/TypewriterProbe.h"
#include "Widgets/TypewriterTextBlock.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "TimerManager.h"

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FTypewriterQueueContract, "SimpleUI.Typewriter",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
void FTypewriterQueueContract::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
    Names = Commands = { TEXT("Instant"), TEXT("AppendDuringSkip"), TEXT("ReplaceDuringSkip"),
        TEXT("ClearDuringSkip"), TEXT("InterruptStart"), TEXT("InterruptChar"), TEXT("PauseAndRelease"), TEXT("TimedDwell") };
}
bool FTypewriterQueueContract::RunTest(const FString& Mode)
{
    TStrongObjectPtr<UGameInstance> Game(NewObject<UGameInstance>(GEngine));
    Game->InitializeStandalone();
    auto* World = Game->GetWorld();
    if (!World) return false;
    ON_SCOPE_EXIT { Game->Shutdown(); GEngine->DestroyWorldContext(World); World->DestroyWorld(false); };
    TStrongObjectPtr<UTypewriterTextBlock> Text(NewObject<UTypewriterTextBlock>(World));
    TStrongObjectPtr<UTypewriterProbe> Events(NewObject<UTypewriterProbe>());
    Text->OnCharAdded.AddDynamic(Events.Get(), &UTypewriterProbe::Character);
    Text->OnDisplayTextStart.AddDynamic(Events.Get(), &UTypewriterProbe::Start);
    Text->OnDisplayTextEnd.AddDynamic(Events.Get(), &UTypewriterProbe::End);
    Text->OnFinalDisplayDelayEnd.AddDynamic(Events.Get(), &UTypewriterProbe::Final);
    Text->SetUseTypewriterEffect(true);
    const bool Instant = Mode == TEXT("Instant") || Mode == TEXT("TimedDwell");
    Text->SetDisplayDelayMinMax(Instant ? FVector2D::ZeroVector : FVector2D(1.0,1.0));
    Text->SetNextTextDelay(0);
    const FText Line = FText::FromString(TEXT("Same line"));
    if (Mode == TEXT("InterruptStart") || Mode == TEXT("InterruptChar"))
    {
        const bool FromStart = Mode == TEXT("InterruptStart");
        const FText Replacement = FText::FromString(TEXT("B"));
        auto& Hook = FromStart ? Events->AtStart : Events->AtChar;
        Hook = [&] { if (Events->Starts == 1) Text->QueueText(Replacement, true, true); };
        Text->QueueText(Line);
        TestTrue(TEXT("Replacement owns the display"), Text->GetText().EqualTo(Replacement));
        Text->SkipToNextText();
        TestEqual(TEXT("Only replacement finishes naturally"), Events->Trace,
            FString(FromStart ? TEXT("SESCEF") : TEXT("SCESCEF")));
        return !HasAnyErrors();
    }
    if (Mode == TEXT("TimedDwell")) Text->SetNextTextDelay(0.4f);
    Text->QueueTexts({Line, Line});
    if (Mode == TEXT("PauseAndRelease"))
    {
        Text->PauseTypewriter();
        TestTrue(TEXT("Paused while typing"), Text->IsPaused());
        Text->ResumeTypewriter();
        TestTrue(TEXT("Still typing"), Text->IsDisplaying());
        Text->SkipToEndOfCurrentText();
        Text->PauseTypewriter();
        Text->ResumeTypewriter();
        TestTrue(TEXT("Resume preserves dwell"), Text->IsInDwell());
        static_cast<UVisual*>(Text.Get())->ReleaseSlateResources(true);
        World->GetTimerManager().Tick(2.f);
        TestTrue(TEXT("Slate release retires old work"), Text->IsIdle() && Events->Starts == 1 && Events->Finals == 0);
    }
    else if (Mode == TEXT("ClearDuringSkip"))
    {
        Events->AtEnd = [&] { if (Events->Ends == 2) Text->ClearTextQueue(true); };
        Text->SkipAllRemaining();
        TestTrue(TEXT("Explicit clear owns the result"), Events->Ends == 2 && Events->Finals == 0 && Text->IsIdle());
    }
    else if (Instant)
    {
        TestTrue(TEXT("Whole first line displayed immediately"), Text->GetText().EqualTo(Line));
        TestEqual(TEXT("Only one row this tick"), Events->Ends, 1);
        World->GetTimerManager().Tick(0.01f);
        TestEqual(TEXT("Only zero dwell advances on next tick"), Events->Starts, Mode == TEXT("TimedDwell") ? 1 : 2);
        Text->SkipAllRemaining();
        TestEqual(TEXT("One final notification"), Events->Finals, 1);
    }
    else
    {
        const bool Replace = Mode == TEXT("ReplaceDuringSkip");
        Events->AtEnd = [&] { if (Events->Ends == 2) Text->QueueText(Line, Replace, Replace); };
        Text->SkipAllRemaining();
        TArray<FText> Queue;
        Text->GetQueuedTexts(Queue);
        TestEqual(TEXT("New line survives the original skip"), Queue.Num(), 1);
        TestEqual(TEXT("Only initial lines completed"), Events->Ends, 2);
        TestEqual(TEXT("New conversation still open"), Events->Finals, 0);
        Text->ClearTextQueue(true);
        TestEqual(TEXT("Clear never means natural completion"), Events->Finals, 0);
    }
    Text->ClearTextQueue(true);
    return !HasAnyErrors();
}
#endif
