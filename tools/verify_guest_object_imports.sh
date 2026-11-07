#!/usr/bin/env bash
# AttoXP v1 scalar guest ABI has zero imported host symbols.
# Reject undefined libc, native FFI, and other external linker references.
# This is NOT an OS-level sandbox or proof of guest memory safety.
set -euo pipefail
export LC_ALL=C
export PATH=/usr/bin:/bin
: "${1:?guest object path is required}"
obj="$1"
[[ -f "$obj" && ! -L "$obj" ]] || {
  echo 'ATTOXP_GUEST_OBJECT_NOT_REGULAR' >&2
  exit 2
}
undefined="$(/usr/bin/nm -u -- "$obj")" || {
  echo 'ATTOXP_GUEST_OBJECT_NM_FAILED' >&2
  exit 2
}
if [[ -n "$undefined" ]]; then
  printf '%s\n' "$undefined" >&2
  echo 'ATTOXP_GUEST_OBJECT_EXTERNAL_SYMBOL_REJECTED' >&2
  exit 2
fi
echo 'ATTOXP_GUEST_OBJECT_NO_EXTERNAL_IMPORTS=PASS'
