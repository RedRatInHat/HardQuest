// SPDX-License-Identifier: MIT
#if WITH_DEV_AUTOMATION_TESTS
#include "Tests/TypewriterProbe.h"
#include "Widgets/TypewriterTextBlock.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Misc/AutomationTest.h"
#include "CoreGlobals.h"
#include "TimerManager.h"

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FTypewriterQueueContract, "SimpleUI.Typewriter",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
void FTypewriterQueueContract::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
    Names = Commands = { TEXT("Instant"), TEXT("AppendDuringSkip"), TEXT("ReplaceDuringSkip"),
        TEXT("InsertDuringSkip"), TEXT("PauseFromEnd"), TEXT("ClearDuringSkip"), TEXT("InterruptStart"), TEXT("InterruptChar"), TEXT("PauseAndRelease"), TEXT("TimedDwell"), TEXT("EndIdentity"), TEXT("DelayDuringChar"), TEXT("FinishActiveLine") };
}
bool FTypewriterQueueContract::RunTest(const FString& Mode)
{
    struct FTypewriterWorld
    {
        TStrongObjectPtr<UGameInstance> Game{NewObject<UGameInstance>(GEngine)};
        FTypewriterWorld() { Game->InitializeStandalone(); }
        ~FTypewriterWorld()
        {
            UWorld* Created = Game->GetWorld();
            Game->Shutdown();
            if (Created) { GEngine->DestroyWorldContext(Created); Created->DestroyWorld(false); }
        }
    };
    auto Fixture = MakeShared<FTypewriterWorld>();
    auto* World = Fixture->Game->GetWorld();
    if (!World) return false;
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
    if (Mode == TEXT("FinishActiveLine"))
    {
        for (bool Disable : {false, true})
        {
            Text->SetUseTypewriterEffect(true);
            Events->Chunks.Reset();
            const int32 Before = Events->Ends;
            Text->QueueText(FText::FromString(TEXT("ABC")));
            if (Disable) Text->SetUseTypewriterEffect(false);
            else Text->SkipToEndOfCurrentText();
            TestEqual(TEXT("Deliver the remainder of the active line"), Events->Chunks, TArray<FString>{TEXT("A"), TEXT("BC")});
            TestEqual(TEXT("Visible line"), Text->GetText().ToString(), FString(TEXT("ABC")));
            TestEqual(TEXT("One end"), Events->Ends, Before + 1);
            Text->SkipAllRemaining();
        }
        return !HasAnyErrors();
    }
    if (Mode == TEXT("DelayDuringChar"))
    {
        Events->AtChar = [Widget = Text.Get()] { Widget->SetDisplayDelayMinMax(FVector2D(0.1, 0.1)); };
        Text->QueueText(Line);
        TestEqual(TEXT("Only the first character is immediate"), Text->GetText().ToString().Len(), 1);
        // The initial tick activates pending timers. Time advances on subsequent frames.
        World->GetTimerManager().Tick(0.f);
        ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, Fixture, Text, Events, Frame = GFrameCounter, Early = true]() mutable
        {
            if (Frame == GFrameCounter) return false;
            Frame = GFrameCounter;
            Fixture->Game->GetWorld()->GetTimerManager().Tick(Early ? 0.05f : 0.10f);
            if (Early)
            {
                TestEqual(TEXT("The new delay is not immediate"), Text->GetText().ToString().Len(), 1);
                Early = false;
                return false;
            }
            TestEqual(TEXT("A delay changed by the first observer controls the next character"), Text->GetText().ToString().Len(), 2);
            Events->AtChar = nullptr;
            return true;
        }));
        return !HasAnyErrors();
    }
    if (Mode == TEXT("EndIdentity"))
	{
		// T12. An independent tail edit inside End must not start the interrupted head.
		for (bool Replace : {false, true})
		{
			Text->QueueText(Line);
			const int32 Started = Events->Starts;
			const FText Next = INVTEXT("New head"), Tail = INVTEXT("Added by End");
			Events->AtEnd = [&] { Text->InsertTextAt(Tail, 1); };
			if (Replace) Text->ReplaceTextAt(Next, 0);
			else Text->QueueText(Next, true, false);
			Events->AtEnd = nullptr;
			TArray<FText> Rows;
			Text->GetQueuedTexts(Rows);
			TestTrue(TEXT("Tail insertion preserves replacement and interrupted backlog"),
				Rows.Num() == (Replace ? 2 : 3) && Rows[0].EqualTo(Next) && Rows[1].EqualTo(Tail)
				&& (Replace || Rows.Last().EqualTo(Line)));
			TestEqual(TEXT("Only the next row starts"), Events->Starts - Started, 1);
			Text->ClearTextQueue(true);
		}
		// An interrupt without flush keeps the committed queue only.
		const FText Tail = INVTEXT("Tail"), Winner = INVTEXT("Winner");
		Text->QueueTexts({Line, Tail});
		Events->AtEnd = [&] { Text->QueueText(Winner, true, false); };
		Text->QueueText(INVTEXT("Superseded"), true, false);
		Events->AtEnd = nullptr;
		TArray<FText> Pending;
		Text->GetQueuedTexts(Pending);
		TestTrue(TEXT("Nested interrupt preserves the original queue without the superseded edit"),
			Pending.Num() == 3 && Pending[0].EqualTo(Winner) && Pending[1].EqualTo(Line) && Pending[2].EqualTo(Tail));
		Text->ClearTextQueue(true);
		enum class EEdit { Interrupt, Replace, Natural, Clear, Nested, Identical };
		const auto Head = [&]
		{
			TArray<FText> Lines;
			Text->GetQueuedTexts(Lines);
			return Lines.IsEmpty() ? FString() : Lines[0].ToString();
		};
		for (auto Edit : { EEdit::Interrupt, EEdit::Replace, EEdit::Natural, EEdit::Clear, EEdit::Nested, EEdit::Identical })
		{
			const FText Next = Edit == EEdit::Identical ? Line : INVTEXT("Next row");
			Text->QueueText(Line);
			const int32 Started = Events->Starts, Ended = Events->Ends;
			Events->AtEnd = [&]
			{
				TestEqual(TEXT("End identifies the interrupted row"), Head(), Edit == EEdit::Clear ? FString() : Line.ToString());
				if (Edit == EEdit::Nested) Text->QueueText(INVTEXT("Nested row"), true, true);
			};
			if (Edit == EEdit::Replace) Text->ReplaceTextAt(Next, 0);
			else if (Edit == EEdit::Natural) { Text->QueueText(Next); Text->SkipToNextText(); }
			else if (Edit == EEdit::Clear) Text->ClearTextQueue(true);
			else Text->QueueText(Next, true, false);
			Events->AtEnd = nullptr;
			TestEqual(TEXT("One end per display"), Events->Ends - Ended, 1);
			TestEqual(TEXT("Only the winning row starts"), Events->Starts - Started, Edit == EEdit::Clear ? 0 : 1);
			if (Edit != EEdit::Clear) TestEqual(TEXT("New head"), Head(), Edit == EEdit::Nested ? FString(TEXT("Nested row")) : Next.ToString());
			Text->ClearTextQueue(true);
		}
		return !HasAnyErrors();
	}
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
    // HQ-PHASE. End is public and can pause before QueueText returns.
    if (Mode == TEXT("PauseFromEnd"))
    {
        Text->SetNextTextDelay(5.f);
        Events->AtEnd = [&] { Text->PauseTypewriter(); };
        Text->QueueText(FText::FromString(TEXT("A")));
        TestTrue(TEXT("End callback paused the dwell"), Text->IsPaused());
        Text->ResumeTypewriter();
        World->GetTimerManager().Tick(0.25f);
        TestTrue(TEXT("A nonzero dwell survives the first resumed tick"), Text->IsInDwell() && Events->Finals == 0);
        Events->AtEnd = nullptr;
        // TimerManager accepts one tick per frame. Keep the isolated world alive
        // and advance simulated time on either side of the five-second boundary.
        ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, Fixture, Text, Events, Frame = GFrameCounter, Early = true]() mutable
        {
            if (Frame == GFrameCounter) return false;
            Frame = GFrameCounter;
            Fixture->Game->GetWorld()->GetTimerManager().Tick(Early ? 4.6f : 0.5f);
            if (Early)
            {
                TestTrue(TEXT("Almost five seconds still belong to the line"), Text->IsInDwell() && Events->Finals == 0);
                Early = false;
                return false;
            }
            TestTrue(TEXT("The resumed delay finishes exactly once"), Text->IsIdle() && Events->Finals == 1);
            return true;
        }));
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
        const bool Insert = Mode == TEXT("InsertDuringSkip");
        Events->AtEnd = [&]
        {
            if (Insert && Events->Ends == 1) Text->InsertTextAt(FText::FromString(TEXT("Inserted")), 1);
            if (!Insert && Events->Ends == 2) Text->QueueText(Line, Replace, Replace);
        };
        Text->SkipAllRemaining();
        TArray<FText> Queue;
        Text->GetQueuedTexts(Queue);
        TestEqual(TEXT("New line survives the original skip"), Queue.Num(), 1);
        if (Insert) TestTrue(TEXT("The inserted line survives"), Queue.Num() == 1 && Queue[0].ToString() == TEXT("Inserted"));
        TestEqual(TEXT("Only initial lines completed"), Events->Ends, 2);
        TestEqual(TEXT("New conversation still open"), Events->Finals, 0);
        Text->ClearTextQueue(true);
        TestEqual(TEXT("Clear never means natural completion"), Events->Finals, 0);
    }
    Text->ClearTextQueue(true);
    return !HasAnyErrors();
}
#endif
