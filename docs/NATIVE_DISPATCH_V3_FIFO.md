# V3 per-scene FIFO admission order and race hardening

This is an opt-in semantic hardening stacked on the value-ticket registry
in Runtime PR #20. V1 and V2 preserve their existing callback semantics.

## Defined contract

V3 guest effects execute in **press-admission FIFO per scene**, not in native
scheduler delivery order. A cancellation may remove any pending event
without running the guest; surviving events execute in their original
admission order. Independent scenes are not globally serialized.

When `axp_dispatch_value_settle(value)` is called on the UI thread for a
valid later value while an earlier event remains in the queue, it returns
`AXP_UI_QUEUED` **without** consuming the registry claim or queue event.
`QUEUED` is therefore a nonterminal retry outcome for settlement, distinct
from its use as successful press-admission status. Wrong thread and
reentrant settlement remain independently nonterminal. Retired/forged and
concurrently CLAIMED values return STALE.

A platform adapter must schedule a later retry **asynchronously** when an
earlier ticket settles or is cancelled. Never spin in the UI callback, block
a carrier thread, or hold the registry/scene mutex while waiting.
Cancellation may unblock a deferred token immediately. This enforcement
proves FIFO *safety*; eventual delivery/liveness additionally requires
actual toolkit wakeup/retry integration, which remains unverified.

Closing or quarantining a scene takes precedence over FIFO and retires any
late value without accessing retired adapter context.

## Native race and negative fixtures

- Existing 512 noncommutative two-button scenarios now exercise deferred
  out-of-order callback delivery, shuffled cancellation, and only surviving
  effects committed in admission order.
- New direct head-of-line test retries later tokens multiple times and
  confirms counts and revisions cannot change until predecessor cancellation
  or settlement, and all outstanding tokens eventually retire.
- Cross-scene isolation proves one blocked scene cannot prevent a second
  scene's execution; foreign button tokens are rejected.
- Deferred token after close/destroy is terminally CLOSED_SCENE and does not
  execute guest code.
- 64 additional same-value cancellation-vs-deferred-settlement pthread
  races prove a temporary claim is restored or canceled without executing a
  later action, and any cancellation that loses to the temporary claim can
  retry after the first attempt returns.
- 48 pthread scheduler-post/close races cover *both* accepted and rejected
  scheduler posts while a producer is suspended in a platform callback.
  Producers are joined before owner destruction. Automatic refusal rollback
  drops claims even when scene close races the scheduler.
- Direct native production-source inclusion tests process-global generation
  exhaustion and per-scene sequence exhaustion fail closed before posting.
  Both restore their test-only state and verify normal admission afterward.
- New negative mutations disable FIFO selection and retry claim restoration,
  reverse scheduler-rollback status, skip queue-event withdrawal, and bypass
  the global or scene-local generation exhaustion fences. The CI gate must
  see native assertion failures, not compile errors.

## Native entropy isolation

The production V3 press path now performs a preliminary scene admission check,
then generates 128-bit CSPRNG nonce **outside both the registry and scene
mutexes**. It takes the registry lock followed by scene lock and repeats all
relevant admission checks, so concurrent close/quarantine/token revocation,
quotas or sequence exhaustion still fail closed. OS entropy retrieval is
bounded to four zero-output retries, but a slow OS call never holds global
registry ownership and cannot starve an unrelated scene.

A Linux GNU-linker-wrapper fixture deliberately blocks getentropy for a
producer in scene A. A separate scene B must finish its own admission before
that call is unblocked, proven through a timed condition variable; both
native producer threads are joined before destruction. The source mutation
reintroduces global-registry locking around OS randomness; it must be killed
by the fixture's **real native assertion**, rather than merely timing out
a GitHub-hosted job. The ASan/UBSan and TSan workflows remain separate.

This closes one cross-scene **lock convoy** hazard; it does not make native
OS entropy calls nonblocking or provide automatic ownership for raw-pointer
producer threads. Adapter-level async scheduling and wakeup remain necessary.

Evidence is native production C with a synthetic C guest and host recorder,
not an official compiler-created `.atto` guest or OS platform UI. Each
test requires exact-head nonzero GitHub Actions steps, sanitizers and
mutation witnesses; `runner=null`, `steps=[]` or `steps=null` never
counts as passed validation.

Remaining risk: V3 uses a bounded process-global registry mutex and captures
native callback context. Producers holding a raw app pointer must be joined
before destroy, and real OS toolkit scheduler/context lifetime integration
is needed before claiming system-wide quiescence.

## Final revalidation against scene closure during entropy retrieval

The entropy-fault fixture also closes scene A while its producer is blocked
outside both native locks in getentropy. When the producer resumes, the final
queue-locked admission check must return `AXP_UI_CLOSED_SCENE`, create no
callback value, and leave dispatch claims at zero. Independent scene B must
still have been admitted before the slow entropy operation resumes. This
requires BOTH lock-free entropy generation and authoritative revalidation
after it. A separate production-C mutation removes the final closed-scene
check and must fail the executable assertion. The native workflow therefore
requires **eight** additional FIFO/shutdown production-source mutations.
