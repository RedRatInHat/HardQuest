# Quest execution contract

Each game instance admits commands against its own session. A route selects one registered placement, identified across saves by root path and placement GUID. Aliases are query projections. An exact inactive address cannot borrow a neighbour. A group operation freezes its recipients at admission. A step accepts one start before the first call outside the manager. Cancellation revokes that right, including during Started. An interrupted objective can clean up resources only. Delayed answers retain the ticket issued to the original attempt. A fresh gameplay action is a separate command.

The manager commits contributions, history and effect recipients before notifying observers. EndRun does not undo an accepted result. Reset invalidates undelivered effects. A synchronous effect has a distinct delivery identity. Capture is unavailable during delivery. Restoring a session is one operation even when several clients attach the same graph. Reconstruction requires both directions of the ownership relation, per-placement input, pending work and sufficient objective progress for the same next command.

## Integrating a game

* Give each root and placement a stable identity. Use `GetActiveObjectiveForTag` for an exact address and `GetActiveObjectivePlacements` on the state subsystem for a list. When an alias resolves to several destinations, address a specific placement for a single-target mutation.
* For a new Blueprint command, put its exact adapter class path under `[/Script/SimpleQuest.QuestManagerSubsystem]` in the game's `Config/DefaultGame.ini`. For example, `+TrustedGameInputClasses=/Game/Input/BP_QuestInput.BP_QuestInput_C`. A child class needs its own entry. The demo declares its own adapters. Static native hosts may pass their own world or game instance. Keep new-input adapters separate from observers. An allowlisted adapter is trusted to distinguish user input from a delayed callback.
* SimpleCore request channels accept new external commands. A block, clear, resolve or deactivate request carrying a cancellation ticket must still belong to a current activation. An accepted deactivation consumes the reply for its named target. The resulting event keeps the request's source and attribution, including the caller's origin tag. A publisher that discards the context sends a fresh command, so never strip the ticket when forwarding delayed work.
* For a deferred cancellation, retain the Step Started event payload. Pass that payload and the same target to `DeactivateQuest`, or pass its `Cancellation` ticket to `SubmitReply`. A consumed or retired ticket cannot become a new command. Discard unused native replies with `ForgetReply`. A native restart must be admitted before the interrupted objective enters cleanup.
* Use `TryCaptureWithoutAdvancing` for user checkpoints. Treat `Busy` as a retry and `Unavailable` as a refusal. An accepted apply still needs graph attachment and readiness. Read [checkpoints](Architecture.md#checkpoints) before migrating old slots.
* An extension may register input, implement an objective or choose a policy. The manager owns the active placement, callback admission and snapshot boundary. A recipient accepts effects synchronously. World writers can replace their own contributions only.

## Reviewing changes

CI runs `python Scripts/Ownership.py` with Python 3.12, `tree-sitter==0.25.2` and `tree-sitter-cpp==0.23.4`. Use `--propose <temporary.tsv>` for changes. Diff that file against `Scripts/OwnershipInventory.tsv`, explain the new owner or command and link its acceptance test. Only then update the reviewed inventory. Review the gate from a trusted revision if the gate also changes.

The inventory records source paths, fields, friends, public header signatures, entry classes, calls and potential writes. Read the route columns as identifiers touched, candidate writes, tracked calls and a body digest. A field name match is a review lead. Verify aliases and transitive effects in source. Four in-memory deviations exercise field, effect, container and alias detection. This syntax analysis cannot prove C++ alias safety, interpret Blueprint bytecode or establish the behavior of an arbitrary external plugin. The runtime checks remain necessary.

## Test integrity (T0)

Pin upstream b3b994de44b411615db7b80e5d834d61bf4eff83 and fork 06dcc605d1abddc8b708fb172bd04d23526f0af6. The latter contains every original case. Compare the two baselines independently of the candidate inventory. Changes to a scenario, helper, filter, failure policy, fixture or production test seam need review and a before/after failure witness. Replacing a missing case with another passing one is invalid. Run the gate from a trusted checkout when reviewing changes to the gate itself.

RowApplyUndoRestoresTheTable previews outside the transaction and includes only application in Undo. Removing Destination.Modify(false) must break both undo availability and restoration of the original label. RowApplyRefusesWholesale checks refusal before calling apply. Both start from the original default quantity.
