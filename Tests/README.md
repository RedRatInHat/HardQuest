# External compatibility check

The consumer uses only installed plugin headers. The same module must build and link in both demo projects. The reference is TheGeebus/SimpleQuest at `5891b7f9`. Use separate project directories and the same engine version.

1. Copy the `QuestCompatibility` directory under `Plugins` in each demo project. Use the same sources in both. Keep the probe outside the distributed plugins.
2. Build both SimpleQuestDemoEditor targets in Development. A compile or link error in either consumer fails this check.
3. Run the following command with an unused output directory.

```powershell
python Tests/RunConsumer.py --editor "$Engine/Binaries/Win64/UnrealEditor-Cmd.exe" --original "$Original/SimpleQuestDemo.uproject" --candidate "$Candidate/SimpleQuestDemo.uproject" --output "$Results/consumer"
```

The original writes a Blueprint and a v1 QuickStart save once. Two fresh editor processes open copies, compile and execute the existing Blueprint and read history, facts, the graph reference, deferred input, saved objective progress and play time. This checks the v1 data contract. The separate runtime tests exercise actual continuation. A missing fixture, changed SHA-256, missing test or a failed assertion fails the run. Subclass access, positional initialization, registration, and reflected Blueprint permissions are checked by the same module. The delegate and additional callable flags are reflection checks.

The legacy Blueprint writes the count through the original API (4), runs AddProgress (5), then calls RestoreObjectiveState on a detached objective (2). The reader also checks the callable and assignable flags of OnRewardGranted. Runtime reward delivery is covered separately by native automation. This probe does not exercise a serialized Blueprint delegate binding.

If the engine was rebuilt between targets, rebuild both against the same engine build ID before running. A module mismatch stops the check before the consumer can run.

Run this integration check before shipping changes to runtime headers, editor exports, Blueprint metadata or save layout. It is a separate compatibility run with a pinned original writer. It does not run during normal plugin use.

The ordinary automation suite runs separately. Its inventory covers SimpleQuest, SimpleCore and SimpleUI. It does not prove that the external module still compiles.
