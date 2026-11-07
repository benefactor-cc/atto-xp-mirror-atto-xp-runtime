# V3 process-global generation-fenced native dispatch values

**M2 native host candidate; not an official compiler-backed guest.**

V1 provides raw app callbacks and requires caller quiescence. V2 introduced
owned heap-pointer tickets, but a buggy/malicious adapter could reuse a freed
ticket pointer and trigger use-after-free. V3 is an **opt-in ABI extension**:
`axp_adapter_v3` contains the exact v2 prefix plus
`post_drain_value(ctx, axp_dispatch_value_v3 token)`; it never passes an app
or ticket address to the scheduler.

The new `axp_dispatch_value_v3` has a 128-bit CSPRNG nonce and a never-reused,
process-wide 64-bit monotonic generation. A static, process-owned 256-entry
registry holds native `app` pointers internally and a per-app event sequence.
Registry access is guarded by a process-static portable mutex. A scene can
have at most 64 queued events / 128 native dispatch claims, with at most 256
active V3 values across the whole process. Exhaustion returns QUOTA without
publishing a queue event, a callback, or a lifetime claim.

Each authenticated V3 value has the state machine:

```
VACANT -> PENDING -> CLAIMED -> VACANT (retired)
             ^          |
             +----------+ (wrong thread or reentrancy only)
```

A normal settle runs guest update only on the UI thread and consumes **one**
associated queued event. Cancel removes only that event, never executes guest
code, and releases its native app claim. Exactly one operation acquires
`CLAIMED` under the registry lock; concurrent or duplicate attempts get
STALE without dereferencing a freed ticket pointer. Wrong-thread and
reentrant settles return WRONG_THREAD / REENTRANT and restore PENDING so
another owner can retry. V3 direct bulk drain is UNSUPPORTED; V1/V2 behavior
is preserved.

On owner close/destroy, pending registry entries retain native allocations
until each is settled/cancelled, and late settle returns CLOSED_SCENE without
running the guest. Retired values cannot become valid after registry-slot
reuse because the process-wide generation never repeats; at UINT64_MAX
new admission fails. No token conveys an OS/native capability beyond its
specific ephemeral UI schedule claim.

## Threading / trust invariants

- No guest, adapter or UI callback is invoked holding registry or queue locks.
- Producer threads using raw `axp_app*` must be stopped and joined before
  `axp_app_destroy`. V3 specifically hardens **scheduler callback** tokens,
  not arbitrary misuse of the producer's native app pointer.
- Tokens must be treated as opaque data. Store/send to **native toolkit
  scheduler queues**, not to untrusted actor channels or guest closures.
- A forged/mismatched/stale value returns STALE, even after the scene has been
  freed. A competing attempt while a token is CLAIMED also returns STALE.
- After a wrong-thread/reentrant settle there is no terminal outcome; a
  racing cancel that loses to the temporary claim may retry.
- V3 guarantees **per-scene press-admission FIFO for surviving actions**:
  out-of-order UI settlement returns AXP_UI_QUEUED without consuming the
  token or its native claim. The adapter must retry deferred values
  asynchronously after earlier values settle/cancel. This enforces safety
  ordering; platform-specific wakeup/retry is required for liveness. V1/V2
  keep their existing callback settlement ordering.
- The CSPRNG and global registry are process-local, not durable across
  process restarts. Process restart clears all native outstanding claims.

## Native tests and honest evidence

`tests/dispatch_value_v3_test.c` exercises forged nonce/generation, zero
token, duplicate settle/cancel, post-destroy replay, wrong-thread restore,
80 real pthread races where cancel and UI settlement compete for the same
value, registry capacity and slot reuse without ABA, 600 successful sequential
settlements, and cancellation attempted from inside an in-flight guest
update. Exact-head ASan/UBSan workflow also mutates **real production
source** to remove nonce validation, weaken claimed-value exclusion, and
prevent registry retirement. A separate native ThreadSanitizer workflow
exercises the same source/races, fail closed when unavailable.

Neither host C native tests, mutant scenarios, nor signed host-only receipts
prove execution of an official compiler-produced `.atto` guest, a real
Android/UIKit/desktop UI toolkit, or cross-backend parity. GitHub Actions
jobs with `steps=[]` / `null` are **runner admission failures**, not
successful source evidence. Do not merge without independent review,
exact-head stepful CI and resolution of any actual failing assertions.

## Fail-closed scheduler rejection

Unlike the pointer-based v2 callback, the v3 scheduling callback must return
`AXP_UI_OK` to acknowledge ownership of the value token. If it returns any
other status, the runtime immediately withdraws that ticket's queue event,
releases its strong app claim and returns the rejection. Any callback that
nevertheless retained the rejected token can only receive STALE. This
prevents a rejected or shutdown scheduler from silently leaking registry
slots, native memory and backpressure quota. The host test forces a
scheduler rejection, verifies both counts return to zero, and reuses the
same scene successfully.

## Distinct actions and negative source mutations

The same native C v3 test also runs **512 mixed-action cancellation and
settlement scenarios** using two different button capabilities and the
noncommutative reducer `state*5+action`. It checks each actual selected
value and rendered view, not only the number of updates. This prevents a
regression where a ticket processes the queue head instead of its own event.
The native CI requires a source mutation substituting the wrong queue token
be rejected by an actual failing assertion, in addition to nonce, claim and
retirement mutations. The scheduler-refusal test similarly checks that the
automatic rollback is observable and releases all quotas.

## Zero-output entropy denial and retry limit

A native CSPRNG provider can return successfully yet repeatedly supply an
invalid all-zero 64-bit value. Previous native `random_u64` code retried
forever in this case, potentially blocking app initialization or token
creation. The new loop permits at most **four** random draws and fails
closed if all four are zero or the provider fails. The production native
fault-injection fixture links GNU `--wrap=getentropy`, returns a zero-filled
buffer with success status on every call, and checks failure after exactly
four draws, a NULL app output, and successful native cleanup. Another
source mutation widens the loop to five; the executable test must reject it.
This is Linux host evidence, not a cross-platform RNG parity result.

## Late values must not touch retired UI adapter context

When `axp_app_close` or quarantine has already revoked the scene, no guest
update or platform callback should be necessary to retire a pending V3
value. The V3 settle function first inspects closed/quarantined state under
the app's native queue mutex, **before** calling the adapter's external
`is_ui_thread(ctx)` predicate. A late token can therefore be retired without
consulting a platform UI context that the scene owner has already shut down.
Dedicated tests set an adapter-retired sentinel that asserts on any late
thread-check callback after close/destroy or quarantine. Correct terminal
outcomes are CLOSED_SCENE and QUARANTINED respectively. A platform adapter
still must join any **already in-flight** callbacks that started before
close; this native check does not universally manage arbitrary external
context destruction races.
