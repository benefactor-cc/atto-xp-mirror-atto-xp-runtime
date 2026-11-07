# Official compiler scalar guest → full AttoXP C scene runtime

The canonical `tests/attoxp_guest_counter.atto` source implements all ten
`axp_guest_v1` i64 entrypoints: version, init, update, node count/kind/parent/
action/text length/text byte. No native pointers, function/channel transport,
or guest-supplied capabilities. The node model has a root, one text label and
one press button. It produces `n=0`, then `n=1`, then `n=2`.

`tests/linked_guest_table.c` is link-time glue only. Native C runtime code
still owns view creation, bounded queueing, token generation, commit, close
and stale/cross-scene admission. The driver exercises those public APIs with
a recording **host C view adapter**, not a platform UI toolkit.

## Two strictly separate lanes

1. Ordinary hosted CI compiles the **C guest test double**,
   `tests/linked_guest_host_stub.c`, and links it to the unchanged
   **real production native runtime** under ASan/UBSan. It proves the ABI
   harness and 0→1→2→close/stale contract are executable, then mutates the
   actual C guest stub reducer to prove the assertions fail on a wrong value.
   Evidence class: `HOST_C_TEST_DOUBLE`. This does NOT execute AttoLang.
2. The separate protected `workflow_dispatch` admits only an
   administrator-reviewed, externally provisioned, native ELF compiler
   executable and pinned Clang binaries. It checks exact source HEAD/tree,
   hashes and stages the approved compiler bytes, compiles the **actual
   committed .atto fixture** to LLVM IR and object, checks all ten linked
   exports, compiles native runtime C, runs the same application driver and
   rejects a source mutation referencing an unbound guest symbol with no IR
   output. Evidence class, only if actually executed:
   `COMPILER_BINARY_PINNED_ATTO_GUEST_HOST_VIEW_REVIEW_REQUIRED`.

Provision an isolated private runner with label `atto-compiler-authorized`,
a protected `atto-xp-compiler-approval` environment, and independently reviewed
variables `ATTOXP_ATTO_LLVM_COMPILER`, `ATTOXP_ATTO_LLVM_SHA256`,
`ATTOXP_CLANG` and `ATTOXP_CLANG_SHA256`. Do **not** copy private LLVM
compiler source across organizational boundaries without explicit approval.

**Provenance ceiling:** a binary SHA and ELF magic prove neither an authorized
source build nor truthful builder steps. Independently verify the approved
builder's signed source-to-binary attestation (exact compiler source tree, tool
identity, job/attempt/executed steps) before upgrading the claim. Separate
AttoXP Build #9 implements an Ed25519 DSSE host verifier, but production trust
roots remain an administrative blocker. The default-branch requirement for
standard `workflow_dispatch` availability also requires independent review
before merging; do not bypass approval merely to enable the manual workflow.

Even after the authorized guest run succeeds, the host recording adapter
is NOT an Android Views, UIKit, GTK, AppKit or Win32 native view. Real UI
toolkit/device execution and five-backend parity remain NOT_EXECUTED.

No synthetic LLVM IR, committed IR, C double or zero-step runner is permitted
to certify official AttoLang guest execution.
