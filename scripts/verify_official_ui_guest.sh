#!/usr/bin/env bash
# Requires external authorization and pinning of production compiler bytes.
# No downloaded compiler source and no synthetic LLVM IR fallback.
set -euo pipefail
umask 077
# Do not resolve build tools through user-writable PATH entries on a
# specially provisioned private runner.
export PATH=/usr/bin:/bin
export LC_ALL=C
cd "$(/usr/bin/dirname "$0")/.."
: "${ATTOXP_ATTO_LLVM_COMPILER:?approved LLVM compiler binary required}"
: "${ATTOXP_ATTO_LLVM_SHA256:?approved LLVM compiler digest required}"
: "${ATTOXP_CLANG:?approved Clang path required}"
: "${ATTOXP_CLANG_SHA256:?approved Clang digest required}"
: "${ATTOXP_EXPECTED_HEAD:?exact source Git commit required}"
: "${ATTOXP_EXPECTED_TREE:?exact source Git tree required}"
[[ "$(uname -s)" = Linux ]]
[[ "$ATTOXP_EXPECTED_HEAD" =~ ^[a-f0-9]{40}$ &&
   "$ATTOXP_EXPECTED_TREE" =~ ^[a-f0-9]{40}$ ]]
test "$(git rev-parse HEAD)" = "$ATTOXP_EXPECTED_HEAD"
test "$(git rev-parse 'HEAD^{tree}')" = "$ATTOXP_EXPECTED_TREE"
git diff --quiet --exit-code
git diff --cached --quiet --exit-code
test -z "$(git ls-files --others --exclude-standard)"
check_executable() {
  local path="$1" digest="$2"
  [[ "$path" = /* && -f "$path" && -x "$path" && ! -L "$path" &&
     "$digest" =~ ^[a-f0-9]{64}$ ]] || { echo 'unapproved tool identity' >&2; exit 2; }
  printf '%s  %s\n' "$digest" "$path" | sha256sum -c - >&2
}
check_executable "$ATTOXP_ATTO_LLVM_COMPILER" "$ATTOXP_ATTO_LLVM_SHA256"
check_executable "$ATTOXP_CLANG" "$ATTOXP_CLANG_SHA256"
[[ "$(od -An -tx1 -N4 "$ATTOXP_ATTO_LLVM_COMPILER" | tr -d ' \n')" = 7f454c46 ]] ||
  { echo 'unapproved non-ELF compiler' >&2; exit 2; }
work="$(mktemp -d)"
trap 'rm -rf -- "$work"' EXIT
install -m 0500 "$ATTOXP_ATTO_LLVM_COMPILER" "$work/approved-compiler"
printf '%s  %s\n' "$ATTOXP_ATTO_LLVM_SHA256" "$work/approved-compiler" | sha256sum -c - >&2
# A distinct bad program must fail the same actual compiler. No canned IR.
sed 's/return state + 1;/return unbound_guest_symbol + 1;/' \
  tests/attoxp_guest_counter.atto > "$work/invalid.atto"
if cmp -s tests/attoxp_guest_counter.atto "$work/invalid.atto"; then
  echo 'bad-source mutation did not change source' >&2
  exit 4
fi
"$work/approved-compiler" --target=host tests/attoxp_guest_counter.atto \
  > "$work/guest.ll" 2>"$work/guest.compiler.stderr"
test -s "$work/guest.ll"
test ! -s "$work/guest.compiler.stderr"
# Check all ten actual LLVM function definitions, i64 parameter arity and
# default C calling convention *before* linking a C function pointer table.
# nm alone validates symbol names, not call signatures.
rustc --edition=2021 -D warnings tools/verify_guest_llvm_abi.rs -o "$work/verify_guest_llvm_abi"
"$work/verify_guest_llvm_abi" "$work/guest.ll"
# Only compiler-produced IR is used for the native object.
printf '%s  %s\n' "$ATTOXP_CLANG_SHA256" "$ATTOXP_CLANG" | sha256sum -c - >&2
"$ATTOXP_CLANG" -Werror -Wno-override-module -x ir -c "$work/guest.ll" \
  -o "$work/guest.o"
# No guest import of libc, native FFI, or unresolved host symbols is
# admitted for this intentionally pure scalar ABI v1.
bash tools/verify_guest_object_imports.sh "$work/guest.o"
for name in axp_guest_abi_major axp_guest_abi_minor axp_guest_init \
            axp_guest_update axp_guest_node_count axp_guest_node_kind \
            axp_guest_node_parent axp_guest_node_action axp_guest_node_text_len \
            axp_guest_node_text_byte; do
  nm -g --defined-only "$work/guest.o" | grep -Eq " [TW] $name$" || {
    echo "missing officially compiled guest function export: $name" >&2
    exit 5
  }
done
printf '%s  %s\n' "$ATTOXP_CLANG_SHA256" "$ATTOXP_CLANG" | sha256sum -c - >&2
"$ATTOXP_CLANG" -std=c11 -O2 -Wall -Wextra -Werror -pedantic -UNDEBUG \
  -pthread -Iinclude -Ivendor/attoxp/atto-xp-abi/include \
  native/attoxp_handle_table.c native/attoxp_app.c \
  vendor/attoxp/atto-xp-abi/native/attoxp_wire.c \
  tests/linked_guest_table.c tests/linked_guest_view_driver.c \
  "$work/guest.o" -o "$work/guest-host-view"
"$work/guest-host-view" > "$work/stdout" 2>"$work/stderr"
test ! -s "$work/stderr"
grep -Fx 'ATTOXP_LINKED_GUEST_SCALAR_FUNCTION_TABLE_AND_HOST_VIEW=PASS' "$work/stdout"
grep -Fx 'ATTOXP_UI_TOOLKIT=NOT_EXECUTED' "$work/stdout"
if "$work/approved-compiler" --target=host "$work/invalid.atto" \
    >"$work/invalid.ll" 2>"$work/invalid.stderr"; then
  echo 'official compiler admitted an unbound source name' >&2
  exit 6
fi
if test -s "$work/invalid.ll"; then
  echo 'invalid source emitted usable LLVM IR' >&2
  exit 7
fi
printf 'ATTOXP_BINARY_PINNED_LLVM_GUEST_HOST_VIEW_CANDIDATE=PASS head=%s tree=%s\n' \
  "$ATTOXP_EXPECTED_HEAD" "$ATTOXP_EXPECTED_TREE"
printf 'APP_SOURCE_SHA256=%s\n' "$(sha256sum tests/attoxp_guest_counter.atto | cut -d' ' -f1)"
printf 'APPROVED_COMPILER_BINARY_SHA256=%s\n' "$ATTOXP_ATTO_LLVM_SHA256"
sha256sum "$work/guest.ll" "$work/guest.o" "$work/guest-host-view"
printf '%s  %s\n' "$ATTOXP_CLANG_SHA256" "$ATTOXP_CLANG" | sha256sum -c - >&2
echo 'SOURCE_TO_BINARY_ATTESTATION=EXTERNAL_REVIEW_REQUIRED'
echo 'COMPILER_BUILD_RUN_AND_STEPS=INDEPENDENT_REVIEW_REQUIRED'
echo 'LLVM_GUEST_ABI_SIGNATURE_GATE=PASS'
echo 'NATIVE_PLATFORM_UI=NOT_EXECUTED'
