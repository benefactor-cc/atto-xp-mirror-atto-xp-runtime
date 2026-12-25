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

## Typed LLVM IR guest admission (reviewed follow-up)

A symbol named `axp_guest_update` can still have the wrong LLVM signature
or a non-C calling convention. The official compiler acceptance script now
calls `tools/verify_guest_llvm_abi.py` on the *actual* newly compiled .atto IR
before Clang compilation and C linkage. This rejects missing/duplicate
exports, incorrect `i64` return types, wrong parameter count/types, pointer
or variadic parameters, non-default calling conventions, malformed headers,
quoted/aliased declarations, oversized or noncanonical IR. Unknown header
shapes are rejected pending explicit compiler/backend review.

Host CI exercises the verifier against synthetic positive/negative LLVM IR
and actual Clang-generated IR from the **C guest double**. These tests prove
the admission logic can detect deliberately malformed signatures; they are
not the official AttoLang compiler output, not signed compiler provenance,
and not actual native UI toolkit execution. Only the separately approved
compiler lane may establish an actual compiler-generated guest.

## One-digit counter upper bound

The first canonical self-contained scalar fixture implements only one ASCII digit, not general integer-to-string conversion. It now saturates at **9** instead of emitting punctuation for values above 9. The host C double mirrors that behavior; the executable harness drives twelve presses, checks state 9 and the literal view n=9, and requires that a production-C-stub mutation weakening the limit be detected. Host-only C tests do not establish compiled AttoLang execution.

## Private-runner admission security and honest labels

The protected build script now scrubs executable PATH to /usr/bin:/bin,
uses a restrictive umask, requires a clean tracked AND untracked source
worktree, and rechecks the approved Clang binary digest after compiling.
Ordinary PR CI attempts to invoke the official lane without a compiler
and requires it to fail before any guest success marker is printed.

Even with an approved hash, this lane labels success as a BINARY_PINNED
LLVM_GUEST_HOST_VIEW_CANDIDATE, because it cannot attest the compiler source
build, builder workload identity, step execution or signer trust root.
A reviewer must verify those external assertions; no claim of trusted
source-to-binary provenance or actual UIKit/Android Views/desktop UI is made.

## Native guest object import-denial boundary

The scalar guest v1 is pure and does not require external native symbols.
The protected official compiler admission script now rejects any undefined
symbol in the just-produced guest object before linking it to libc or the
native runtime. This denies accidental or deliberately introduced external
libc/FFI imports at the object boundary. The host-negative CI compiles a C
object containing an unresolved system() call and requires an explicit denial;
it also verifies the C guest double has no external imports. This is not an
OS process sandbox: code that is already native can access local memory and
make system calls without imported symbols. Host-derived IR and C objects
remain host reference evidence, NOT the official compiler guest proof.
