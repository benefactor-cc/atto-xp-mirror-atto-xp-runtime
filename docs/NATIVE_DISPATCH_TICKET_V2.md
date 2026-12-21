# Version 2 native dispatch tickets: close/destroy safety

This change adds an opt-in adapter v2, preserving v1's original struct
layout and callback behavior. The v1 callback passes a raw native app pointer
to the adapter and **still requires external cancellation and joining of all
pending scheduler callbacks and press producers before destroy**.

For v2, set base.struct_size to sizeof(axp_adapter_v2), and provide
post_drain_ticket(ctx, owned_ticket). The v1 post_drain pointer is not used.
Each successfully admitted press creates exactly one heap-owned ticket and
increments a strong dispatch claim while holding the queue mutex, *before*
the scheduler callback is invoked. The queue has bounded capacity, and at
most 128 unconsumed scheduler claims may be outstanding.

The adapter owns each ticket until exactly one terminal action:
- axp_dispatch_settle(ticket) on the UI thread: if the scene is live,
  run the normal guest/adapter drain and drop the claim. If closed, destroyed
  or quarantined, do not run a guest update; drop the claim and return the
  corresponding closed/quarantined result.
- axp_dispatch_cancel(ticket) on any thread: simply drop the claim without
  running the guest or adapter.

Wrong-thread settle returns WRONG_THREAD **without consuming** the ticket.
On close the runtime revokes all press tokens and clears pending events.
Calling axp_app_destroy after close marks the owner reference released. If
v2 tickets are still queued, reclamation is delayed until the last ticket
settles or is cancelled; it never blocks a UI thread awaiting its own
scheduler. Once destroy is invoked, no other operation using the raw app
pointer is legal. The adapter's context must remain valid until its tickets
have all settled or been cancelled.

**Essential limitation:** An adapter must own each ticket exclusively and
settle/cancel it exactly once. A second operation on a consumed ticket is
undefined. Native press producer threads must be stopped and joined before
destroy, so they do not concurrently dereference an already released app.
This is a lifetime safety contract, not general automatic memory safety of
arbitrary untrusted native code, a sandbox, or a global raw-pointer registry.
For v1 adapters we preserve the existing caller-quiescence contract; no
unsafe unannounced ABI migration.

## Executable proof

The new production-C test uses the actual `native/attoxp_app.c`, the real
handle table and real wire validation, with a synthetic scalar C guest and
recording adapter. Test cases cover:
- v1 layout and callback backward compatibility
- rejection of a v2 adapter without its owned-ticket callback
- wrong-thread settlement preserving the ticket for later correct use
- close + owner destroy + delayed UI settlement (no freed app access)
- 40 concurrent successful presses, then close/destroy and four independent
  background threads cancelling all tickets, with ASan/UBSan
- exact revision, view, cancellation and ownership counts

Two CI mutations of **production C code**, not test-only reference models:
one disables dispatch strong-claim accounting, the other incorrectly allows
a closed scene to settle a previously queued UI callback. Each must fail a
real native assertion. The workflow binds the immutable PR source head and
tree, the vendored ABI hashes, runner attempt, executed steps and toolchain.

This still does NOT run a genuine compiled .atto guest, Android/UIKit/desktop
UI toolkit, or physical device; those are separate acceptance gates. The v2
API also needs toolkit-level scheduler/cancellation tests before release.

## Cancellation correctness and exactly-one-event settlement

A later audit found a semantic defect in the original #18 draft: cancelling a
v2 ticket released its lifetime claim but left its event in the queue; the
settlement of another ticket could drain that cancelled event. The corrected
production source assigns every accepted v2 press a monotonic nonzero sequence
under the queue mutex (no wrap, fail-closed at UINT64_MAX). Each ticket owns
**exactly one queued event**. `axp_dispatch_cancel` atomically removes its
own event before dropping its strong lifetime claim. `axp_dispatch_settle`
removes and applies only its own event, preserving the order of survivors;
wrong-thread and reentrant attempts do not consume the ticket. A direct
`axp_app_drain` on v2 explicitly returns `AXP_UI_UNSUPPORTED`, because a
bulk drain could execute work the still-pending owner plans to cancel.

The regression suite executes **32 different settle/cancel schedules** (all
16 masks of four owned events in forward and reverse order), checking
pending-event and ticket counts, state, revision, committed view and final
value after *each* transition. Additional cases cover quota-full queue,
withdrawal followed by re-admission, selecting only the new event, and
quarantine with a second unconsumed ticket. The workflow mutates three
specific production guards: cancellation queue withdrawal, exact ticket
selection, and v2 bulk-drain refusal. Each mutation MUST fail the executable
native regression, in addition to the two earlier lifetime mutations.

**Ownership limitation:** A raw `axp_dispatch_ticket *` is still a linear
single-owner handle. Concurrent settle/cancel of the *same pointer*, or any
use after its first consuming operation, is invalid. Preventing arbitrary
stale-pointer/double-release misuse requires a future generation-tagged
registry / value-token API, not a misleading atomic flag added to a freed
pointer. Neither ASan tests under a documented single-owner contract nor
this fix alone certifies hostile foreign native code.

## Thread interleavings and ownership tests

The native executable now also runs **20 close-vs-concurrent-producer races**
with an actual pthread condition variable (wait until at least one ticket is
posted), joining every producer thread **before** owner destruction. It
then cancels every ticket after destruction, ensuring final reclamation
cannot race an in-flight raw-pointer producer.

An additional **20 tests settle a single live ticket on the UI thread while
a separate background worker cancels four other tickets**. This exercises
concurrent queue compaction, per-ticket selection and claim accounting without
invalid same-pointer sharing. A separate reentrancy fixture asks the guest
reducer to settle a second ticket while its first update is running; the
runtime must return REENTRANT without consuming the second ticket. The UI
can then settle it normally.

These 40 thread-interleaving repetitions and 32 deterministic schedule masks
are **distinct scenarios**, not proof of all possible thread schedules. Real
ASan/UBSan and separate ThreadSanitizer runs, with nonzero executed steps,
remain required. The native UI toolkit's event loop and generation-fenced
value-token API are not yet covered.

## Dedicated ThreadSanitizer gate

The separate native-dispatch-ticket-tsan.yml workflow builds the same
production runtime and ticket-lifetime test under Clang ThreadSanitizer.
It executes all 32 deterministic schedule masks and 40 producer/cancellation
race repetitions; an unavailable sanitizer runtime must fail closed, never
produce a fabricated PASS. Evidence requires the exact immutable head/tree,
runner attempt, nonzero executed steps and actual sanitizer output. A passing
race test is not proof that all races have been excluded.

Evidence remains native production C with a synthetic C guest, NOT an actual
AttoLang compiler-produced guest or physical Android/iOS/desktop UI.

## Constructor failure safety and mixed-action action identity (audit wave)

The native constructor's previous one-expression failure handler simply
freed the app allocation, even if its queue mutex and handle-table mutex had
already been successfully initialized. The audited constructor now sets a
non-null caller's output pointer to NULL before admission, initializes native
resources in discrete stages, and unwinds each completed stage in reverse
order on initialization failure. The new real-production-C fault harness uses
GNU linker wrappers to deliberately fail the first mutex initialization,
second mutex initialization, or native getentropy call. It asserts exactly
which mutexes were created/destroyed and that no stale app pointer escapes.
The workflow includes **three constructor cleanup/output source mutants**:
skipping handle-table destruction, skipping output initialization, and
skipping queue mutex cleanup after failed handle-table initialization.
A mutation is considered
killed only when the executable native assertions fail. This is native
host-only evidence, not an official .atto compiler test.

Earlier tests relied on one increment button and so could not establish
correct per-ticket action selection. The added mixed-action fixture exposes
two buttons with distinct action values 1 and 2, and a noncommutative reducer
`state = state * 5 + action`. It runs **256 deterministic settle/cancel
scenarios** with per-transition state, revision, pending-count and actual
recorded text assertions. A real production-source mutation that substitutes
the queue head's action for the chosen ticket's action must fail the fixture.

**Explicit event ordering:** The current v2 API executes updates in the
order tickets are *settled on the UI thread*, not necessarily the original
press admission order. This choice makes callback scheduling observable. A
platform adapter needing admission FIFO must enforce its scheduler ordering
(or introduce a reviewed ordered-settlement protocol); no cross-backend FIFO
claim is made by this test suite. Canceling an event always removes its own
queue entry, and no unrelated ticket may execute it.

All of these test cases require actual executed CI steps at the exact latest
head; `steps=[]` or `steps=null` is runner admission failure, never proof.

The latest CI workflow contains nine explicit real-production-source
mutations in total: five dispatch-lifetime/cancellation mutations, three
constructor cleanup/output mutations and one mixed-action wrong-token
mutation. No mutation is counted as killed unless its exact-head executable
returns a nonzero status with the required native assertion witness.
