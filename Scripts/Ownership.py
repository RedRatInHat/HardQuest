"""Review gate for HardQuest ownership. Run from the checkout root with Python 3.12.
This is a syntactic change detector. Compiler/UE tests supply the semantic checks.
"""
import argparse
import collections
import hashlib
import pathlib
import re
import sys

import tree_sitter_cpp
from tree_sitter import Language, Parser

ROOT = pathlib.Path(__file__).resolve().parent.parent
PARSER = Parser(Language(tree_sitter_cpp.language()))
CONTRACT = ROOT / 'Scripts' / 'OwnershipInventory.tsv'
DOMAINS = {
    'QuestManagerSubsystem': 'session',
    'QuestStateSubsystem': 'history',
    'QuestNodeBase': 'placement',
    'QuestStep': 'activation',
    'QuestObjective': 'objective',
    'CountingQuestObjective': 'progress',
    'InteractAllTargetsObjective': 'progress',
    'QuestRewardBase': 'effect',
    'QuestRewardRecipientComponent': 'recipient',
    'QuestAdvancementHold': 'hold',
    'QuestRunToken': 'authority',
    'QuestTriggerComponent': 'trigger',
    'QuestGiverComponent': 'offer',
    'QuestObserverComponent': 'observation',
    'QuestLifecycleObserver': 'observation',
    'QuickStartSaveSubsystem': 'demo',
    'WorldStateSubsystem': 'facts',
    'SignalSubsystem': 'delivery',
    'SimpleQuestSaveSnapshot': 'snapshot',
    'SimpleQuestObjectiveSaveState': 'snapshot',
    'QuestEntryRecord': 'history',
    'QuestRuntimeRecord': 'history',
    'QuestResolutionRecord': 'history',
    'QuestEventPayload': 'observation',
    'QuestObjectiveRuntimeContext': 'activation',
    'QuestRewardContext': 'effect',
    'QuestlineGraph': 'placement',
    'Quest': 'container',
}
# These entry points are also scanned in code outside the owners, including editor and tests.
CALLS = set("""
GrantRewardSet ApplyQuestReward DeliverReward TryGrantReward CollectGrants
RecordResolution RecordEntry TryClaimCompletion AddStateFactAcrossPerspectives
RemoveStateFactAcrossPerspectives CommitProjection RestoreProjection ReserveProjection
ReplaceRegistry CaptureObligations StashPendingRestore ApplySession RestoreQuestlineGraph
DispatchOnObjectiveDeactivated MarkReleased ExecuteActivation MarkQuestDeactivated
RegisterLoadedNode SetQuestResolved SetQuestLive ForwardActivation RegisterQuestlineGraph
BindLifetime SubmitReply ConsumeReply PrepareCancellation PrepareRestart HoldQuestAdvancement
ReleaseQuestAdvancement GiveEnabledQuests ResetQuestState EndQuestlineRun
GetInputManager GetInputChannel IsGameInput RequestDeactivation RequestReplayReset
TryCaptureState CaptureQuestState ApplyQuestSnapshot RestorePendingGraphs
StartQuestline StopQuestline RestoreQuestline GiveQuest DeactivateQuest ActivateQuest
SetQuestBlocked ClearQuestBlocked ResetQuestRunState ResolveQuest
PublishMessage PublishRawMessage PublishMessageOnChannels PublishMessageOnChannelsRaw
ApplyProjection CaptureRun EnqueueActivation SubscribeMessage RegisterRecipient
Deliver DispatchTryCompleteObjective RestoreObjectiveState SetCurrentElements
AddProgress ConsumeRestore PrepareDefinitions CheckEnvelope ValidateObligations
""".split())
UE = re.compile(rb'\b(?:UCLASS|USTRUCT|UENUM|UINTERFACE|UFUNCTION|UPROPERTY|UMETA|GENERATED_BODY|DECLARE_[A-Z_]*DELEGATE\w*)\s*\((?:[^()]|\([^()]*\))*\)\s*;?|\b(?:[A-Z]+_API|FORCEINLINE|UE_NODISCARD)\b')
IDENT = re.compile(rb'[A-Za-z_]\w*')
MUTATOR = re.compile(rb'(?:Add|Set|Swap|Remove|Reserve|Reset|Clear|Emplace|Append|Pop|Empty|FindOrAdd|Release|Insert|Broadcast|Increment|Decrement|Unsubscribe|Subscribe|Serialize)\w*')
def source_files():
    for sub in ('Plugins/SimpleQuest/Source', 'Plugins/SimpleCore/Source', 'Plugins/SimpleUI/Source', 'Source'):
        for suffix in ('*.cpp', '*.h', '*.inl'):
            yield from sorted((ROOT / sub).rglob(suffix))

def clean(raw):
    # Keep line numbers intact. A failed parse of an owner is never a successful empty inventory.
    return UE.sub(lambda m: re.sub(rb'[^\n]', b' ', m[0]), raw)

def text(node):
    return node.text.decode('utf-8', 'replace') if node else ''

def walk(root):
    todo = [root]
    while todo:
        node = todo.pop()
        yield node
        todo.extend(reversed(node.named_children))

def hash_tokens(source):
    data = re.sub(rb'//[^\n]*|/\*.*?\*/', b'', source, flags=re.S)
    return hashlib.sha256(re.sub(rb'\s+', b'', data)).hexdigest()[:20]

def owner_of(node):
    parents = []
    while node:
        if node.type in ('class_specifier','struct_specifier','namespace_definition'):
            parents.append(text(node.child_by_field_name('name')))
        node = node.parent
    return '::'.join(reversed(parents))

def method(node):
    signature = node.child_by_field_name('declarator')
    while signature and signature.child_by_field_name('declarator'):
        signature = signature.child_by_field_name('declarator')
    return '::'.join(filter(None, [owner_of(node),text(signature)]))

def fields(path, raw, rows):
    tree = PARSER.parse(clean(raw))
    result = set()
    for node in walk(tree.root_node):
        if node.type not in ('class_specifier','struct_specifier'):
            continue
        owner = owner_of(node)
        body = node.child_by_field_name('body')
        if not body:
            continue
        access = 'public' if node.type == 'struct_specifier' else 'private'
        for part in body.named_children:
            if part.type == 'access_specifier':
                access = text(part).rstrip(':')
            if part.type == 'friend_declaration':
                rows.append(('friend', path.relative_to(ROOT).as_posix(), owner, access, ' '.join(text(part).split())))
            if part.type != 'field_declaration':
                continue
            for decl in part.children_by_field_name('declarator'):
                name = decl
                while name and name.type not in ('function_declarator','field_identifier','identifier'):
                    name = name.child_by_field_name('declarator')
                if not name or name.type == 'function_declarator':
                    continue
                result.add(text(name))
                rows.append(('field', path.relative_to(ROOT).as_posix(), owner, access, text(name), DOMAINS[path.stem], hash_tokens(part.text)))
    if not result:
        raise ValueError(f"No fields parsed in {path}")
    # Also pin actual annotations (including BlueprintCallable and BlueprintReadWrite) and inlines.
    rows.append(('surface', path.relative_to(ROOT).as_posix(), DOMAINS[path.stem], hash_tokens(raw)))
    return result

def routes(path, raw, own, keys, rows):
    if not own and not keys.intersection(IDENT.findall(raw)):
        return
    tree = PARSER.parse(clean(raw))
    for node in walk(tree.root_node):
        if node.type != 'function_definition':
            continue
        body = node.child_by_field_name('body')
        if not body:
            continue
        tokens = set(IDENT.findall(body.text))
        calls = sorted(set(re.findall(rb'\b([A-Za-z_]\w*)\s*(?:<[^;\n]*?>)?\s*\(', body.text)))
        sinks = sorted(x.decode() for x in calls if x.decode() in CALLS)
        name = method(node)
        touching = sorted(x.decode() for x in tokens & own)
        if not touching and not sinks:
            continue
        writes = set()
        for expr in walk(body):
            if expr.type == 'assignment_expression':
                target = expr.child_by_field_name('left')
            elif expr.type == 'update_expression':
                target = expr
            elif expr.type == 'call_expression':
                target = expr.child_by_field_name('function')
                if target and not MUTATOR.fullmatch(target.text.rsplit(b'.',1)[-1].rsplit(b'>',1)[-1]):
                    continue
            else:
                continue
            if target:
                writes.update(x.decode() for x in set(IDENT.findall(target.text)) & own)
        rows.append(('route', path.relative_to(ROOT).as_posix(), name, ','.join(touching), ','.join(sorted(writes)), ','.join(sinks), hash_tokens(body.text)))

def inventory(changes=None):
    rows = []
    owners = {}
    paths = list(source_files())
    def load(path):
        if changes and path.relative_to(ROOT).as_posix() in changes:
            return changes[path.relative_to(ROOT).as_posix()]
        return path.read_bytes().replace(b'\r\n',b'\n')
    for path in paths:
        if path.stem in DOMAINS and path.suffix == '.h':
            owners[path.stem] = {n.encode() for n in fields(path,load(path),rows)}
    missing = DOMAINS.keys() - owners.keys()
    if missing:
        raise ValueError(f"Missing state owners: {missing}")
    keys = {n.encode() for n in CALLS}
    # Include an external friend or helper even if it never calls an owner method.
    # Short member names are ambiguous outside their declaring translation unit.
    external = {f for names in owners.values() for f in names if len(f) >= 11}
    for path in paths:
        raw = load(path)
        if path.suffix == '.h' and path.stem not in DOMAINS and (
                b'UQuestNodeBase' in raw or b'UQuestObjective' in raw or b'UQuestManagerSubsystem' in raw):
            rows.append(('extension', path.relative_to(ROOT).as_posix(), 'contract', hash_tokens(raw)))
        if '/Private/Tests/' in path.relative_to(ROOT).as_posix():
            # A shared fixture, flag or assertion can weaken several scenarios without
            # changing their names. Pin bodies as well and require a T0 review on drift.
            rows.append(('test-source', path.relative_to(ROOT).as_posix(), 'T0', hashlib.sha256(raw).hexdigest()))
        own = owners.get(path.stem, set()) | (external & set(IDENT.findall(raw)))
        routes(path, raw, own, keys, rows)
    config = (ROOT / 'Config/DefaultGame.ini').read_text(encoding='utf-8-sig')
    for line in config.splitlines():
        if 'TrustedGameInputClasses' in line:
            rows.append(('adapter', 'Config/DefaultGame.ini', line.strip()))
    return sorted('\t'.join(row) for row in rows)

def self_check(actual):
    # Deliberately change the real owner and an external facade in memory.
    # Exercise the same collector as CI, including discovery and cross-file reads.
    changes = {}
    for path in source_files():
        if path.name == 'QuestManagerSubsystem.h':
            source = path.read_bytes().replace(b'\r\n', b'\n')
            marker = b'TMap<int32, FQuestHoldRecord> ActiveHolds;'
            if source.count(marker) != 1:
                sys.exit("Update the ownership mutation fixture for the new storage")
            changes[path.relative_to(ROOT).as_posix()] = source.replace(marker, marker + b'\n int UnexpectedOwnerField;')
        if path.name == 'SimpleQuestBlueprintLibrary.cpp':
            changes[path.relative_to(ROOT).as_posix()] = path.read_bytes().replace(b'\r\n', b'\n') + b"""
void Foreign::Emit() { Receiver->ApplyQuestReward(Grant); }
void Foreign::Overwrite() { Manager->ActiveHolds.Reset(); }
void Foreign::Leak() { HandOut(Manager->ActiveHolds); }
"""
    extra = [line.split('\t') for line in sorted(set(inventory(changes)) - set(actual))]
    probes = [
        any(r[0] == 'field' and 'UnexpectedOwnerField' in r for r in extra),
        any(r[0] == 'route' and r[2] == 'Foreign::Emit' and 'ApplyQuestReward' in r[5] for r in extra),
        any(r[0] == 'route' and r[2] == 'Foreign::Overwrite' and 'ActiveHolds' in r[4] for r in extra),
        any(r[0] == 'route' and r[2] == 'Foreign::Leak' and 'ActiveHolds' in r[3] for r in extra),
    ]
    if not all(probes):
        sys.exit(f'Negative controls failed (field/effect/container/alias): {probes}')
    print("Detected all four deliberate deviations using the real source inventory")


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--propose', type=pathlib.Path, help='Write a candidate inventory outside the approved file')
    args = parser.parse_args()
    actual = inventory()
    self_check(actual)
    if args.propose:
        if args.propose.resolve() == CONTRACT.resolve():
            sys.exit('Review the proposed inventory before replacing the baseline')
        args.propose.write_text('\n'.join(actual)+'\n',encoding='utf-8')
    else:
        expected = CONTRACT.read_text(encoding='utf-8').splitlines()
        if actual != expected:
            print('\n'.join(sorted(set(actual)^set(expected))[:25]))
            sys.exit('Ownership changed. Review the affected field or path and its tests.')
    print(collections.Counter(r.split('\t')[0] for r in actual))
