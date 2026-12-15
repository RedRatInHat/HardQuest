# Architecture

*Part of the [SimpleQuest documentation](../README.md#documentation).*

SimpleQuest is an event-driven progression framework. Systems publish tagged events to an event bus. Stateful Objectives observe those events, decide when they're complete, and emit tagged outcomes that drive graph transitions and rewards.

```
                 Your Game
                      |
       +--------------+--------------+
       |              |              |
    Combat        Dialogue       Triggers
       |              |              |
       +------>  Event Bus <---------+
                (SimpleCore)
                      |
       +--------------+--------------+
       |              |              |
 Objective A    Objective B    Objective C
       |              |              |
       +-----> Outcome Tags <--------+
                      |
                      v
              Questline Graph
                      |
        +-------------+-------------+
        |                           |
   Next Objectives             Rewards

```

## Compiler

Editor-side compilation translates authored graphs into node definitions and compiled Gameplay Tags, registered native at game start. The compiler is factory-registered via `ISimpleQuestEditorModule::RegisterCompilerFactory` - subclass `FQuestlineGraphCompiler` and register your factory to replace the pipeline wholesale. The default compiler supports LinkedQuestline expansion, named outcomes, prerequisite expression flattening, and cross-graph signal resolution.

## Runtime

`UQuestManagerSubsystem` orchestrates activation, deactivation, prerequisite monitoring, and quest lifecycle events. Scoped to `GameInstance` so quest state persists across level transitions. Every quest node carries a stable `QuestGuid` (save identity) and `QuestTag` (routing identity) - GUIDs survive rename operations, tags resolve to specific nodes on load.

A manager instantiates the nodes and reward objects for its own game instance. Existing runs keep their registered instances when an asset is compiled again. A new session releases registrations and builds its own instances. A late completion belongs to the activation that initiated it.

### Ownership across callbacks

An operation belongs to a session, a graph run and, for a step, an activation. Completion retires its waits before notifying the registry. If a callback starts the same step again, the old operation cannot publish another outcome or remove the replacement's class filter. Each evaluation of a watched condition owns a revision. After callbacks, the manager looks up that revision again before sending an availability change.

An asset tag represents the combined history of its direct runs and placements. Writes append once per perspective in event order. Read the materialized history directly. When a placement restarts, it releases only its own contributions to a shared path fact. A remaining contributor keeps that path open.

The original operation token travels through teardown and resolution, including external resolution (HQ-OWNER). Detach the outgoing activation's listeners and pending work before calling extension code. A synchronous reset, load or restart invalidates the old token immediately. After returning, check it before writing facts, recording history, granting rewards or following edges. Already delivered effects remain delivered. The protected snapshot phases still reject nested state replacement. See `SimpleQuest.Runtime.Trigger.CleanupOwnership`.

### Checkpoints

- Use `TryCaptureWithoutAdvancing` for player saves. Only `Captured` returns a writable snapshot. `Busy` preserves narrative holds. Wait until their owners release them before requesting another checkpoint. `Unavailable` requires diagnosis. The legacy `TryCaptureQuestState` deliberately drains advancement holds.
- A capture spans the registry, world facts and objective serializers. A callback that changes tracked state during this read invalidates the result. Keep serializers read-only. Retry a busy capture from a stable frame.
- Slot replacement discards the previous slot's listeners. Restoring a slot registers its roots and reachable listeners. An explicit `ResetQuestState` starts a new game in the current environment and reattaches its passive listeners. A registry callback during replacement is too early to resume input.
- QuickStart writes schema 3 to `<slot>.v2` and embeds the logical name. Both discovery and load check the suffixed path first, then the literal path. Historical schema 1 (including an omitted version) used the literal name. Schemas 2 and 3 appended exactly one suffix, so a single file can never identify both A and A.v2. Loading another supported schema does not upgrade it. A write requires a free destination or a readable current-schema save for the same logical owner. Choose another name when continuing a schema 2 game.
- At apply time, load the mandatory definitions and compare each node, objective class and placement before replacing the registry. Cold definitions can incur synchronous IO. Preload them when latency matters. Recheck at attachment because assets can change during travel. Resolution of in-world actors is a separate step. A rejected candidate leaves a playable session running and prevents saving until a compatible load or an explicit reset. A world already in a failed restore cannot resume gameplay.
- `TryApplyQuestSnapshot` confirms acceptance of the data. After reopening the map or calling `RestoreQuestGraphs`, check `IsQuestRestoreComplete` before enabling gameplay. False with an empty reason means work is pending. A failure reason identifies incompatible or missing work. Keep the last usable slot until recovery succeeds.
- A saved placement belongs to a graph root and a stable GUID. An independent new branch is allowed. Removing a required step or replacing its type requires a content migration or explicit rejection. The loader does not choose a replacement step.

#### Placement ownership (HQ-IDENTITY)

An asset tag can describe a standalone run and multiple linked placements. Each runtime placement tracks its own live and pending-offer contributions. Shared facts answer aggregate queries. For example, advancing a standalone patrol while two linked patrols wait at the first step leaves three objectives. The standalone first step stays finished.

Starting a step and advancing it through a trigger both consult its own block. A shared prerequisite rule has one monitor across linked graphs when the authored GUID, class, output tag and compiled expression agree. A different definition at the same key rejects the incoming graph before registration.

A blocked or deactivated placement can belong to a registered graph that has never started. Schema 3 captures the graph and placement even when the flag is its only outstanding state. Restore attaches that owner without starting the graph or replaying input. A schema 3 flag without a matching placement record is rejected before replacing the session. This includes earlier snapshots that omitted dormant owners. See the four cases in `SimpleQuest.Ownership.CrossBoundary`.

The manager enumerates the work once per capture. The deferred and objective capture hooks read those same root and GUID pairs. A stateless objective may have no private serializer data. Schema 3 requires data for objectives declaring durable progress. Validation and instance creation share the same work list. A provable conflict, such as three claimed live contributions to a fact with a count of two, blocks readiness and writing. The diagnostic names the root, placement and discrepancy. Keep the source file intact for recovery. See `SimpleQuest.Save.Schema.PlacementResume`, `SimpleQuest.Save.Schema.ActivePlacement` and `SimpleQuest.SaveLoad.LegacyFile`.

#### Same-world replacement (HQ-PHASE)

Refusal history belongs to the session. Once all required work has been claimed, rebuild registered observers and quest givers from restored state before reporting readiness. Rebuild silently, then emit one `Restored` availability change for each giver whose available set changed. At this point callbacks may inspect the new offers. Capture remains blocked through the notification. Restoring alone starts no new quest and grants no reward. Both direct and batched grants recheck the original activation. See `SimpleQuest.Observer.RestoreProjection` and `SimpleQuest.Runtime.GiveAllKeepsItsSession.RestoreEnabledOffer`.

## Coordination layer (SimpleCore)

`USignalSubsystem` and `UWorldStateSubsystem` provide the underlying tag routing and fact storage. SimpleQuest is a consumer of these subsystems - it does not implement its own event bus or state store. Any system in your project can use the same coordination primitives without touching SimpleQuest.

---

### Delivery during callbacks

A publication snapshots its candidates and checks each handle again before dispatch. Removing a listener takes effect immediately. New subscriptions participate in the next publication, including a nested one. One object and method normally receive one eligible delivery. Use `SubscribeMessageForRole` when the same handler represents independent roles. With `bAllChannels`, this rule applies per unique input channel.

Fact and quest observers reconcile subscriptions before replaying current state (HQ-OWNER). Explicit registration reuses live handles, replaces missing subscriptions and installs every requested key before the first callback. Unsubscribing during a callback takes effect until the next explicit registration. Each collection owns its own registration pass. Deliver initial state only while the pass and the individual handle are still current. A live publication supersedes queued replay for that key. See `SimpleCore.Signal.Observer.ReRegister` and `SimpleQuest.Observer.RemoveDuringRegistration`.

### Text queues (SimpleUI)

A line owns its end notification (HQ-OWNER). On interruption or replacement the outgoing line is still current during the callback. A nested interrupt supersedes the pending edit, even when two entries contain identical text. Without a flush it retains the previously committed queue. Inserting at index 1 during `End` places the added line immediately after the next head. The insertion cannot restart the outgoing line. See `SimpleUI.Typewriter.EndIdentity`.

The typewriter starts its dwell timer before notifying end-of-line listeners. A pause inside that notification preserves the remaining delay. `SkipAllRemaining` consumes surviving lines from the batch that existed when the call began. Lines inserted by listeners retain their relative order for subsequent display. Clearing or interrupting the queue supersedes that batch.

## Two-Plugin Architecture

SimpleQuest is built on SimpleCore. SimpleCore has zero knowledge of quests - it's a standalone coordination layer that any plugin or project system can use.

### SimpleCore

Foundational coordination layer. Runtime and editor modules.

- **`USignalSubsystem`** — gameplay-tag-routed event bus. Publishers send events on a tag, and the bus delivers them to subscribers bound on that tag or any ancestor tag in the hierarchy. Each callback receives the original published tag, so a subscriber on a parent tag knows which descendant fired. When the same logical event publishes under multiple tags simultaneously (a common case with linked questlines, where one node carries both its standalone tag and inlining-context aliases), the bus collapses delivery so each subscriber gets exactly one callback, not one per matching tag. Compared to the `GameplayMessageRouter` plugin from Epic's Lyra sample: both handle hierarchical tag-keyed routing, and `USignalSubsystem` adds multi-branch publish with cross-branch deduplication for the case where a single logical event carries multiple tags simultaneously.
- **`UWorldStateSubsystem`** — queryable, gameplay-tag-keyed fact store with integer reference counts. Add a fact, query whether it's present, remove it. Transition events fire when a fact appears (count goes 0→1) or disappears (1→0), so subscribers can react to state changes without polling. Components that register late read current truth directly - safe for streaming, dynamic spawn, and save game restoration.
- **`SimpleCoreEditor`** — editor module. Provides the Facts Panel - a dockable host for fact-registry views, shipping with the World State view - and the PIE debug channel. Other plugins register their own views into the same panel; SimpleQuest adds Quest State. Usable without SimpleQuest.

### SimpleQuest

Game progression framework. Runtime and editor modules, with an optional Electronic Nodes integration module (not affiliated).

- **Tag-addressed runtime** — Every compiled quest node is a `UObject` addressed by a `FGameplayTag`. The manager subsystem, components, and event bus all route by tag. Tags are automatically generated and registered on graph compilation. Write the progression, compile, and the tags appear in UE's Gameplay Tag Manager.
- **Pull-based prerequisite activation** — Quest nodes waiting on prerequisites subscribe to the relevant World State fact tags. When all conditions are met, the node activates. No polling, no ticking.
- **Hierarchical catch-up for late subscribers** — Givers, observers, and `Observe Quest Lifecycle` Blueprint nodes that register after a quest event has already fired receive the recorded state immediately: original outcome, prerequisite snapshot, blocker information, the giver actor that initiated activation, the activation source (giver / cascade / external API / initial entry), and any activation parameters. Subscriptions bound on a parent tag (e.g. `SimpleQuest.Questline.MyArc`) fan out to every known descendant on bind, mirroring the live bus's hierarchical delivery for catch-up.
- **Two-layer state architecture** — World State answers "did it happen?" with boolean fact storage. `UQuestStateSubsystem` answers "what's the structured detail?" with rich event records, the same data the save/load system uses to reconstruct a session. The manager subsystem owns all writes. `UQuestStateSubsystem` is the public read surface.
- **Outcome-filtered observers** — An observer component can filter which outcomes it responds to. An empty filter means all outcomes.
- **Adapter-based rewards** — A reward is a `UQuestRewardBase` subclass that computes a grant from the completion context and hands it out - the framework doesn't dictate what a reward *is*. Grants publish on a reward-type channel, and a `UQuestRewardRecipientComponent` receives the types it watches, hierarchically. Advertised-reward queries surface what a completion (or a whole questline) pays without granting it, live or straight off an unstarted asset. Reference rewards ship for the common cases (experience, currency, loot table, recipient-scaled value). Rewards compose without new classes: a Reward Set defines a bundle once for many placements and can include other sets, while modifiers on a reward scale, cap, redirect or withhold what it grants - and apply to the advertised preview as well, so a capped reward advertises the capped number.
