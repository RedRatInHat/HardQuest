# Quest execution contract

Each game instance admits commands against its own session. A route selects one registered placement, identified across saves by root path and placement GUID. Aliases are query projections. An exact inactive address cannot borrow a neighbour. A group operation freezes its recipients at admission. A step accepts one start before the first call outside the manager. Cancellation revokes that right, including during Started. An interrupted objective can clean up resources only. Delayed answers retain the ticket issued to the original attempt. A fresh gameplay action is a separate command.

The manager commits contributions, history and effect recipients before notifying observers. EndRun does not undo an accepted result. Reset invalidates undelivered effects. A synchronous effect has a distinct delivery identity. Capture is unavailable during delivery. Restoring a session is one operation even when several clients attach the same graph. Reconstruction requires both directions of the ownership relation, per-placement input, pending work and sufficient objective progress for the same next command.

## Addressing a step

A loaded placement counts even while idle. An asset catalog entry supplies aliases for queries but does not add a command target. A single-target mutation with multiple registered candidates fails before any writes. For linked instances pass the contextual tag. Group activation still captures its recipients at admission.

A standalone step can share its name with the query alias of an embedded copy. Use `SetQuestPlacementBlocked(World, Address, bBlocked)` or `ResetQuestPlacementRunState(World, Address)` to name a registered placement explicitly. These calls never select a neighbouring copy, create a pending record or start a graph. The Blueprint block operation leaves an active objective in place. A native block request with `bAlsoDeactivate` continues at the selected address, provided the same activation is still current. Reset keeps history and refuses a live step.

Use `SetQuestBlocked` and `ClearQuestBlocked` for a restriction that can precede registration. With no registered owner at that address, a single linked copy cannot claim the direct address. Once multiple placements match, the legacy call refuses the ambiguous request. Use the exact operation to retire the standalone block.

A block installed before registration immediately contributes at its exact address. On registration the manager accounts for existing contributions from other copies, adopts the outstanding block and publishes only newly discovered perspectives. Clearing the block does not replay a refused command. Schema 3 already carries the fact counts and the identities of blocked registered placements. No slot conversion is required.

## Native manager overrides

Select a subclass in Project Settings > Plugins > Simple Quest > Quest Manager. Rebuild native consumers against the current headers. Keep the upstream argument lists and call Super once when retaining the built-in behavior. Use the three-argument `StashPendingRestore` hook to observe graphs, deferred activations and objective progress. The manager stages those collections for one session and attaches placement and completion metadata before publishing the restore. A nested reset or load supersedes the caller, including when triggered before Super. Treat the incoming arrays as borrowed for the duration of the call.

An override of `ActivateNodeByTag` may change the activation flags and call `Super`. The manager passes the original initiator and parameters only to the same activation in the same run and session. If the override ends the run or resets the session first, `Super` can still start the registered entry using its explicit arguments.

Keep capture hooks free of side effects. If a hook retires a pending completion, capture returns `Busy` with an invalid snapshot. The next read starts from current obligations.

## Reading saved progress

The v1 and v2 writers inserted only captured objectives. A filtered archive can omit the presence bit in those versions. The manager normalizes existing entries on a private copy before replacement, including counters at zero. A missing entry stays missing. Some experimental v3 writers omitted that bit under the same version number. The loader rejects unmarked v3 progress before replacing the session. Preserve the input and retry with a supported file or explicitly reset before saving.

## Native extension lifetimes

During quest reset the manager keeps all registered definitions alive through the last registration callback. The batch ends before any stash hook can load another slot. The editor applies the same lifetime rule to temporary graphs. Hold the result of a staging copy or import while reading it, including during compilation, export and comparison. The importer lends its graph to the caller for the lifetime of the outcome.

Progress, refusal, trigger deactivation and satisfaction route to the current step first. Direct subscribers on the reporting objective receive the same notification once, even if the step stopped inside the first callback or the original objective is already retired. When the sender has already retired before the direct broadcast starts, callbacks can inspect the replacement run but cannot change it. Completion requires a current activation.

### Known limitation when a listener restarts a quest

If a direct `OnQuestObjectiveProgress` listener restarts the quest during a broadcast, the remaining listeners still receive the original notification. A later listener that looks up the objective by tag can now find the replacement and write the old progress into it. The framework checks the sender when the broadcast starts. It does not repeat that check between listeners.

Keep a weak reference to the reporting objective when subscribing. Before changing progress, verify that the reference is still valid, the objective has not been released and the same instance is active at the original placement. Repeat this check after any callback that can interrupt or restart the quest. Discard stale updates even if the tag still matches.

A composite may create child objectives with the parent as their outer, activate them and forward triggers. Each child owns its progress and reports its result to the composite. Only the root drives the step. Before the first interruption callback the framework revokes gameplay access and retains every live part in the tree until cleanup finishes. A parent can forward `DispatchOnObjectiveDeactivated(GetDeactivationReason())` to its parts in its own order. The first explicit reason is preserved. After the interrupted parent returns, the framework notifies any remaining parts with `Completed` if they already reported an outcome and `Interrupted` otherwise. Each activated part receives at most one deactivation callback, even on re-entry. On success, the parent decides which parts receive a completion. Each callback can finish forwarding within its own scope, even if a nested callback ends the run before it returns. A silent `MarkReleased()` does not synthesize an interruption. A composite that needs persistence captures and restores its own durable state.

`RegisterActiveObjective` and `UnregisterActiveObjective` retain their public lookup contract. The latest registration wins for `GetActiveObjectiveForTag`. Removing a superseded pointer leaves its replacement in place. Internal commands resolve the exact placement separately.

A native node may emit through the original `OnNode*` delegates. Rebinding a public delegate does not detach the built-in manager route. Use `CompleteObjectiveWithOutcome` to commit an outcome. Broadcasting an objective notification alone does not commit progress. A public call on a current objective can start new work. Keep asynchronous replies associated with the activation that issued them.

In an asynchronous utility node, capture the output **when scheduling the work**.

```cpp
// In ActivateInternal, bind the timer to this activation.
GetWorld()->GetTimerManager().SetTimer(Handle, BindForwardActivation(), DelaySeconds, false);
```

The weak delegate retains the input and rejects a retired run or superseded attempt. The original parameterless `ForwardActivation()` and `OnNodeForwardActivated.ExecuteIfBound(this)` operate on the current activation. Neither carries a timer's original identity. Use the bound form when a new attempt can reuse the object. A delayed callback must never look up a fresh binding at completion time.

An override of `GetKnownLoadedGraphPaths` selects the roots of the snapshot, including dormant graphs. The manager rejects a selection that omits a required owner. A restored dormant graph can observe the world through `OnQuestStateReplaced` without starting its entry. Use `TryCaptureWithoutAdvancing` at a stable point and check the result before writing. When capture returns `Busy`, retry outside the operation. A live objective restores progress through the owning step. Calling the detached restore hook on an unrelated live objective has no effect.

During compilation, the registrar observes one committed asset. Override `RegisterCompiledTags` to own publication or call its base implementation to publish normally. A candidate can resolve names declared by its own graph before registration.

## Reward and world ownership

Read counts in `OnAnyFactChanged`. A projection batch refreshes observers once when any count changes, including a repeat completion from one to two. Per-tag added and removed messages describe changes in presence across the batch.

A required grant without a type stops the forward path. The failure delegate receives `InvalidRewardType` once. An optional unroutable grant can be skipped. A reward that produced no grant has no delivery to report.

Only the owner of a reserved namespace can restore its facts. Use `RestoreFacts` for shared facts. A manager connected to a world with a failed reservation cannot apply a snapshot or reset the registry. A detached editor registry can still rebuild its own indices.

## Integrating a game

* Give each root and placement a stable identity. Use `GetObjectiveAtPlacement` for an exact address and `GetActiveObjectivePlacements` on the state subsystem for a list. When an alias resolves to several destinations, address a specific placement for a single-target mutation.
* Any Blueprint in the current world can send a new command. No class registration is required, including for derived Blueprints. The old HardQuest-only TrustedGameInputClasses setting has been removed. Scope delayed work to its activation at scheduling time. A tag alone identifies a destination, never an invocation.
* SimpleCore request channels accept new external commands. A block, clear, resolve or deactivate request carrying a cancellation ticket must still belong to a current activation. An accepted deactivation consumes the reply for its named target. The resulting event keeps the request's source and attribution, including the caller's origin tag. A publisher that discards the context sends a fresh command, so never strip the ticket when forwarding delayed work.
* For a deferred cancellation, retain the Step Started event payload. Pass that payload and the same target to `DeactivateQuest`, or pass its `Cancellation` ticket to `SubmitReply`. A consumed or retired ticket cannot become a new command. Discard unused native replies with `ForgetReply`. A native restart must be admitted before the interrupted objective enters cleanup.
* Use `TryCaptureWithoutAdvancing` for user checkpoints. Treat `Busy` as a retry and `Unavailable` as a refusal. An accepted apply still needs graph attachment and readiness. Read [checkpoints](Architecture.md#checkpoints) before migrating old slots.
* Bind `OnEnableTarget` on an objective for that objective's local notifications. Removing a listener immediately withdraws it from subsequent calls. For shared physical effects, bind once to `UQuestStateSubsystem::OnQuestTargetVisibility` instead. It reports the first claim and final release per actor or class in this game instance, even if the first claimant has gone away. An interrupted owner can release only its own claim. An explicit disable inside `OnObjectiveDeactivated` still reaches local listeners if this objective never claimed the target. Late requests are ignored after interruption cleanup or if a completion callback replaces its own run.
* Quest reset removes its own facts. Loading a full quest snapshot also replaces shared facts. Other registered projections survive both. In-flight notifications and replay stop only for replaced writers.
* Rewards default to notification. SimpleCore uses the same live channel routes to select the recipient and publish the event. Set `bRequiresApplication` on the reward and `bAppliesRewards` on one matching component. Its synchronous `ApplyQuestReward` must return true after applying the effect. Only accepted grants reach observers. Missing, ambiguous or rejecting handlers produce `OnRewardFailed` and stop the standalone node. A recorded terminal outcome and prior accepted grants stay committed. Replaying the public event cannot apply a grant.
* An extension may register input, implement an objective or choose a policy. The manager owns the active placement, callback admission and snapshot boundary. A recipient accepts effects synchronously. World writers can replace their own contributions only.

## Reviewing changes

CI runs `python Scripts/Ownership.py` with Python 3.12, `tree-sitter==0.25.2` and `tree-sitter-cpp==0.23.4`. Use `--propose <temporary.tsv>` for changes. Diff that file against `Scripts/OwnershipInventory.tsv`, explain the new owner or command and link its acceptance test. Only then update the reviewed inventory. Review the gate from a trusted revision if the gate also changes.

The inventory records source paths, fields, friends, public header signatures, entry classes, calls and potential writes. Read the route columns as identifiers touched, candidate writes, tracked calls and a body digest. A field name match is a review lead. Verify aliases and transitive effects in source. Four in-memory deviations exercise field, effect, container and alias detection. This syntax analysis cannot prove C++ alias safety, interpret Blueprint bytecode or establish the behavior of an arbitrary external plugin. The runtime checks remain necessary.

## Test integrity (T0)

Pin upstream b3b994de44b411615db7b80e5d834d61bf4eff83 and fork 06dcc605d1abddc8b708fb172bd04d23526f0af6. The latter contains every original case. Compare the two baselines independently of the candidate inventory. Changes to a scenario, helper, filter, failure policy, fixture or production test seam need review and a before/after failure witness. Replacing a missing case with another passing one is invalid. Run the gate from a trusted checkout when reviewing changes to the gate itself.

RowApplyUndoRestoresTheTable previews outside the transaction and includes only application in Undo. Removing Destination.Modify(false) must break both undo availability and restoration of the original label. RowApplyRefusesWholesale checks refusal before calling apply. Both start from the original default quantity.
