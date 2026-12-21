# AttoXP Runtime

Actor-to-UI coordination and native resource lifetime.

**Status:** the app runtime that drives a compiled `.atto` guest through a native adapter. `make test`, `make asan` and `make tsan` run it against hostile guests. See `include/attoxp_app.h`.


## Scope

Handle tables with app/scene/owner/generation fences; bounded asynchronous event queues; cancellation, scene teardown and quarantine.

## First AttoLang source

`src/handle_fence.atto` — Pure reference predicates for handle ownership, stale generations, outstanding pins and scene commits.

## First acceptance milestone

Implement a native handle table with ASan/UBSan/TSan, adversarial ABA and callback-after-dispose tests. Actors must never send native pointers or callable payloads.

## Project conventions

- Language: **AttoLang**, source extension `.atto`. Legacy `.ores` and older repository naming remain compatibility concerns outside this seed.
- Status per target, and what is not done: [STATUS.md](https://github.com/atto-xp/atto-xp-docs/blob/main/docs/STATUS.md). `.atto` files under `src/` are still pure policy references unless stated otherwise.
- Every native mutation must execute on the platform UI thread, after fresh lifecycle/ownership and relevant permission checks. Messages carry serializable values only, never native views or functions.
- Evidence classes are separate: source/host reference, ABI link, compiler-produced guest, simulator/emulator, and physical device. Zero-step CI is `NOT_EXECUTED`.

## Tracking and dependencies

See [M0 security and evidence gates](https://github.com/ores-truffle-oreslang/oreslang-platform-conformance/issues/329) and its [draft conformance contract](https://github.com/ores-truffle-oreslang/oreslang-platform-conformance/pull/330). Native and compiler work depends on existing AttoLang LLVM, Java/GraalVM, Wasm, .NET and Forge repositories; this repository does not fork a compiler. Cross-organization copying of private code is not authorized merely by linking these resources.

## Rust test tooling (no Python test scripts)

AttoXP's shared policy is [Rust testing and CI tooling](https://github.com/atto-xp/.github/blob/docs/rust-only-test-tools-20261115/RUST_TESTING_POLICY.md). New testing helpers, source-mutation drivers and CI automation are Rust, not Python; the native C and compiled `.atto` suites remain native tests.

The source-level mutation runner is `tests/native_mutations.rs`. Locally, with `rustc` and a C toolchain installed:

```sh
mkdir -p .build
rustc --edition=2021 -D warnings --test tests/native_mutations.rs -o .build/native_mutations_unit
.build/native_mutations_unit
rustc --edition=2021 -D warnings tests/native_mutations.rs -o .build/native_mutations
ulimit -c 0
.build/native_mutations revoke
.build/native_mutations quiescence
```

A mutation passes only if the real compiled C mutant triggers its specific named assertion witness. Compiler errors, unknown failures and timeouts are **not** successes. Both the C host test and the mutation must execute at the exact PR head; zero-step Actions jobs do not qualify. The shared policy link points to a **draft** policy branch until its review and merge.
