# External compatibility check

The consumer uses only installed plugin headers. The same module must build and link in both demo projects. The reference is TheGeebus/SimpleQuest at [`4b6687d9`](https://github.com/TheGeebus/SimpleQuest/tree/4b6687d9fb456a2d80bf479bd545075210b534cb). Use separate project directories and the same engine version.

1. Copy the `QuestCompatibility` directory under `Plugins` in each demo project. Use the same sources in both. Keep the probe outside the distributed plugins.
2. Build both SimpleQuestDemoEditor targets in Development. A compile or link error in either consumer fails this check.
3. Run the following command with an unused output directory.

```powershell
python Tests/RunConsumer.py --editor "$Engine/Binaries/Win64/UnrealEditor-Cmd.exe" --original "$Original/SimpleQuestDemo.uproject" --candidate "$Candidate/SimpleQuestDemo.uproject" --output "$Results/consumer"
```

Before launching the editor, the runner checks the original project descriptor, demo sources, and the descriptors and sources of SimpleCore, SimpleUI and SimpleQuest. It records the reference commit and source digest in `reference.json`. The digest includes sorted project-relative UTF-8 paths, a zero byte and the SHA-256 of each file with LF line endings. This verifies source inputs only. Rebuild the targets after switching revisions.

The original writes three Blueprints and two v1 snapshots. Two fresh editor processes load separate copies. The runner checks the required test names, results and SHA-256 of all five files in each process.

- `Blueprint` loads an objective Blueprint, recompiles its original nodes and executes the setter (4), AddProgress (5) and RestoreObjectiveState on a detached objective (2). A Call Event Dispatcher node must notify an external OnRewardGranted subscriber exactly once.
- `OfferOrder` loads two actor Blueprints that offer the same tags in opposite orders. An instance of each Blueprint and a component assigned on an actor in the level must publish both registrations in the configured order. In-game quest delivery and undoing tag renames have their own runtime and editor tests.
- `External` checks C++ declarations and registration. It reads the original QuickStart file and a second stream that filters fields by the SaveGame flag. Both must retain history, facts, the graph reference, deferred input, saved progress and play time. Separate runtime tests exercise continuation.
- `Format` registers a third-party wrapper around the JSON provider. It exports a graph with stable localization keys and checks the import plan with and without an edit. It does not apply the plan to the project's content.

If the engine was rebuilt between targets, rebuild both against the same engine build ID before running. A module mismatch stops the check before the consumer can run.

Run this integration check before shipping changes to runtime headers, editor exports, Blueprint metadata or save layout. It is a separate compatibility run with a pinned original writer. It does not run during normal plugin use.

If a source file was added while the demo was open, rebuild with UnrealBuildTool's -gather option to refresh the list of translation units.

The ordinary automation suite runs separately. Its inventory covers SimpleQuest, SimpleCore and SimpleUI. It does not prove that the external module still compiles.

## Additional compatibility limits

Run the same format assertion with culture-invariant text using the editor command below. Keep this reproduction separate from the localized case. Both the original and the fork currently report changes to two identical-looking fields. JSON does not retain the culture-invariant flag. The assertion still requires a clean plan, so this invocation should report a failure until the format supports that round trip.

```powershell
& "$Engine/Binaries/Win64/UnrealEditor-Cmd.exe" "$Project" -unattended -NullRHI -NoSound -ProbeInvariantText "-ExecCmds=Automation RunTests Compatibility.Quest.Format;Quit"
```

Rebuild C++ consumers from source. Three public enums gained trailing values. Consumers that promote MSVC C4062 to an error must handle new cases in their exhaustive switches.

| Enum | New cases |
|---|---|
| `EGiveAvailabilityChangeReason` | `Restored` |
| `EQuestDataValueKind` | `Null`, `Invalid` |
| `EQuestPropertyChangeKind` | `ChildReplaced`, `ChildReordered` |
