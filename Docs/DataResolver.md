# Data Resolver

*Part of the [SimpleQuest documentation](../README.md#documentation).*

Progression data lives in `.uasset` graphs, and binary assets don't diff, don't merge, and don't open in the tools narrative and design teams already use. The Data Resolver moves that data in and out of plain text without giving up the graph as the source of truth for structure.

## Export, import, and re-import

**Export** writes a questline to a folder of flat tables - one per node type, plus a single `edges` table holding every connection as `{from, type, to}`. Routing, nesting, and prerequisite wiring are one primitive underneath, so one edge table describes all three. The output is text: diffable in a pull request, editable in a spreadsheet, greppable.

**Import** reads that folder back. The round trip is lossless - the same questline compiles to the same tags - which is what makes the format safe to hand to someone who will edit it by hand.

**In-place re-import** applies external edits to a questline that already exists. Each row is matched to its node by the row's key, not by where the row sits in the table. This is the case a real pipeline needs: a designer edits values in a spreadsheet, and each edit lands on its node in the existing asset. Node positions aren't in the tables, so the graph layout stays as you arranged it, and a blank cell keeps the node's current value unless a Mapping says otherwise.

## Nothing is written until you ask

In-place re-import always produces a **plan** first - a read-only account of every node it would update, create, or orphan, every property that would change with its before and after values, and every wire it would add or remove. Applying is a separate, deliberate step.

The plan also states what it won't do. A row that would change a node's class is a structural change, and those are **refused rather than half-performed** - the safe version of that edit is a rebuild, not a patch. A wire that would cross a container boundary is refused too. Each refusal names the row or wire and the reason. Moving a node to a different container is allowed: the node keeps its identity, its properties, its position, and, if it is a container, everything inside it. An apply that does run is a single transaction: one undo reverses all of it, deletions included.

## Reading a studio's own data

A round trip through SimpleQuest's own export assumes SimpleQuest's table shape. Most studios already have their own, so the resolver takes a **Mapping** - a `UQuestImportMapping` data asset - that teaches it to read a foreign layout with nobody reformatting a file:

- **Row kinds** — which column distinguishes rows, and which value in it means which node type.
- **Column bindings** — which source column feeds which node property, *picked* from the columns in a real sample file rather than typed by hand.
- **Absent-field policy** — per binding, what a blank cell means: preserve the current value, reset to the class default, or refuse the import outright.
- **Wiring** — which columns express relationships, and what verb each one carries.

A mapping is an asset, so it's authored once, versioned, and reused by every import that speaks the same dialect. Mapping authoring lives in that asset's details panel.

## Sources and formats

A source can be a **folder of files** or an **in-engine DataTable** - both are first-class, and one unchanged mapping reads either. Shipped file formats are **TSV** and **JSON**.

Formats are a registered seam, not a fixed list. Implement `ISimpleQuestDataFormat`, register it from your editor module, and your format works everywhere the shipped ones do:

```c++
    class FMyFormat : public ISimpleQuestDataFormat
    {
        virtual bool ReadBundle(const TMap<FString, FString>& Files, FQuestDataBundle& OutBundle) override;
        virtual bool WriteBundle(const FQuestDataBundle& Bundle, TMap<FString, FString>& OutFiles) override;
        virtual FString FormatName() const override { return TEXT("MyFormat"); }
    };
```

A format serializes text; it does not touch disk. Both maps are keyed by bare file name, the folder half is handled for you, and files are gathered by `FileExtension()`, which defaults to the lowercased format name. Both directions are optional - a read-only provider implements `ReadBundle` and leaves `WriteBundle` alone, and the base reports the unsupported direction honestly rather than failing obscurely. A provider owns parsing, framing, and escaping, and needs to know nothing about quests; structural validity is checked downstream. Import/export symmetry is the provider's own contract, and `SimpleQuest.RoundTrip` below is how to test it.

### *"Do I use a Mapping asset or a format provider?"*

It depends on what doesn't fit. If your data is already TSV, JSON, or a DataTable, a Mapping asset finishes the job by naming which of your columns is which. Anything else - XML, YAML, a studio's own exporter - needs a format provider first: until something can read the file, there are no columns to map.

## Driving it today

The pipeline is complete and exercised end to end, driven by console commands - which is how the backend was proven before any UI existed:

| Command                                                         | Purpose                                                     |
|-----------------------------------------------------------------|-------------------------------------------------------------|
| `SimpleQuest.ExportQuestline <asset>`                           | Write a questline out to a table folder                     |
| `SimpleQuest.ImportQuestline <folder> <destpackage>`            | Build a new questline asset from tables                     |
| `SimpleQuest.ImportQuestline <folder> --in-place=<asset>`       | Plan against an existing asset; add `--apply` to perform it |
| `SimpleQuest.ImportQuestline <destpackage> --datatable=<asset>` | Use an in-engine DataTable as the source                    |
| `SimpleQuest.EnumerateSourceColumns <folder>`                   | List the columns a source exposes                           |
| `SimpleQuest.RoundTrip <asset> <destpackage>`                   | Compare a fresh export and a transient reconstruction in the requested format. The legacy destination argument remains accepted. No content package is written. |

Add `--format=<name>` to select a registered format - otherwise the project's **Default Import Format** applies (Project Settings > Plugins > SimpleQuest; TSV out of the box) - and `--mapping=<asset>` to apply a mapping. Everything above is also reachable from the editor: Export and Import on the questline graph editor toolbar, and a dockable **Source Data** panel showing the same plan the console prints - hover a row to highlight the node it describes, double-click to navigate to it.

RoundTrip logs its evidence directory. Each invocation has its own source and copy under `Verification`. Compare both author data and the compiled model for that run. A failed stage invalidates the comparison.

Folder exports only replace files listed by the same source and format. A change of filename case preserves the exact spelling of each version. If a destination has appeared or changed since staging, resolve the conflict before retrying. After an interrupted export a reader checks both staged images and reads the previous committed files without changing disk state. Only a writer can roll back the pending publication. Undoing a write or removal requires a record of its successful completion for that exact name in this transaction. Matching the staged bytes alone does not establish ownership. If a crash leaves the operation unconfirmed, keep the file, journal and backups until ownership is resolved. A missing backup or a live file that matches neither image blocks recovery before any file is restored. Keep the journal and its companion folder together. Preserve any manual edits separately and resolve the reported conflict before retrying.

The review fingerprint includes case-sensitive file names and contents. A case-only edit requires a fresh preview. Import checks values against reflected types, including nested object and struct rows. A missing cell uses the mapping policy. An explicit null soft reference clears the value. Data table creation starts with struct defaults and updates start with the existing row. Both use the typed changes in the reviewed plan. All affected rows are prepared before the table is modified.

An in-place graph preview includes the root, its owned rewards and the editable graph. The preview must satisfy the requested edits when planned again. Verification treats external linked assets as read-only.


### Typed edits and review scope (HQ-PLAN)

- A missing managed cell uses the binding's Preserve, Reset or Refuse policy. A JSON `null` explicitly clears a soft reference even when its default is populated. An empty tag array clears the container. An empty TSV cell follows the absent-field policy. A localized text object requires a string `src` and retains its namespace and key.
- Validate the whole value against the target property before applying any row. An integer accepts `82` and `"82"`. A suffix, fractional value or overflow is an error. Reject a mixed invalid tag list as a unit. Check the diagnostic for the row, property and offending element. This also applies to owned children such as rewards.
- Reverse export uses output pins and the mapping to identify owned wire columns. Deleting the final connection writes an empty target to the owned column. Unmapped columns, child rows and outputs belonging to other node types remain outside that operation.
- A table preview records the destination, schema, mapping, source rows and relevant destination values. Apply regenerates the plan before confirmation and again after the dialog. A changed input or destination cell requires review of the refreshed plan, even if the counts match. Editing an unrelated note preserves the review and the note. Undo restores the table as it stood at the actual write.

These contracts run under `SimpleQuest.Resolver` as `Read.TypedSource`, `Plan.ResetReference`, `RoundTrip.RemovedWire` and `RowApplyReviewedValues`.

### Extension contracts

A re-import invokes property notifications on the edited objects once, inside the caller's transaction. The resolver can simulate its own graph structure. A custom node may opt into read-only pin prediction with `UCLASS(meta=(QuestPreviewPins))` if allocating pins on scratch data has no side effects. Custom schemas and arbitrary edit hooks are verified on the actual edited graph. Include all affected levels if the resolver cannot prove that protected connections survive. Check the returned refusals, execution counts and compilation status. An edit that fails verification after a callback must be undone in the editor. Undo cannot retract external I/O performed by an extension.

A successful call to `ApplyInPlaceImport` returns a report. Inspect its refusals and `Execution` before publishing. A refusal before editing leaves the graph untouched. If `Execution->RefusedDuringEdit()` is true, author hooks may already have run. The report includes completed writes and marks compilation unsuccessful. Keep the transaction, undo it and review a fresh plan. Rebuild external C++ modules against the updated result structure.

A named custom output uses `wire:Category(PinName)`. Output names must be unique in that category. A schema that accepts multiple prerequisite sources must provide the corresponding compiler through `RegisterCompilerFactory` and override `CompilePrerequisiteExpression`. The default schema accepts a single source.

If publication reports competing edits, preserve the journal and backup directory. Resolve foreign edits before retrying. The exporter's lease coordinates participating exporters only.

## Gating it in CI

The plan the panel shows can also run with no editor session, across a whole tree of exported data at once - which is the form a build server needs.

```
UnrealEditor-Cmd.exe <project>.uproject -run=QuestPlanScan -Root=<dir> [-OutputJson=<path>] [-FailOn=refusals|differences]
```

`-Root` is walked **recursively** for export markers, so one invocation covers every corpus beneath it and pays for a single editor start rather than one per questline. `Saved/` and `Intermediate/` are skipped. Exit codes match the stale-tag scanner: `0` nothing to report, `1` findings, `2` the run could not complete - which includes finding no markers at all, because a gate that checked nothing must not report success. As with the stale-tag scanner, the exit code is the scan's own: an error logged elsewhere in the process does not change it.

`-FailOn` decides what fails a build. `refusals` (the default) fails only when a corpus genuinely cannot be applied; `differences` also fails when a corpus and its asset merely disagree, which is the right setting when your files are the source of truth and the assets are expected to match them.

The JSON is a **stable artifact rather than a formatted log**: field names and collection ordering are fixed, so two runs over unchanged data produce byte-identical files and diffing this commit's run against the last is signal rather than churn. Each plan names both ends - the questline, and the corpus folder it came from relative to `-Root` - alongside its status, counts, refusals, warnings and per-node property changes.

A corpus whose questline doesn't exist yet reports `validated` rather than failing: the source is read and checked on its own terms, which is a different answer from "the asset already matches it". Wrapper scripts are at `Scripts/RunQuestPlanScan.bat` and `Scripts/RunQuestPlanScan.sh`.

### Reconnecting custom nodes

When an in-place edit creates or changes a custom node and connects a new wire to it, the planner needs the future pins at both ends. If the node can safely build pins on a temporary object without side effects, opt in with `UCLASS(meta=(QuestPreviewPins))`. Otherwise apply the property changes separately, then preview the connections with the updated pins. Editing an existing node without adding a wire does not require this opt-in.
