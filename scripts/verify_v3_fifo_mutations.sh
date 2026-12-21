#!/usr/bin/env bash
# Kill actual production-C invariants with executable assertion witnesses.
# Compilation errors and unexecuted jobs are NOT negative proof.
set -euo pipefail
ulimit -c 0
ROOT="$(pwd)"
export LC_ALL=C

mutate_and_execute() {
  local label="$1" selector="$2" original="$3" replacement="$4"
  local expected_matches="${5:-1}"
  local work
  work="$(mktemp -d)"
  mkdir -p "$work/native" "$work/tests"
  ln -s "$ROOT/include" "$work/include"
  cp native/attoxp_app.c "$work/native/attoxp_app.c"
  python3 - "$work/native/attoxp_app.c" "$original" "$replacement" "$expected_matches" <<'PY'
from pathlib import Path
import sys
p=Path(sys.argv[1])
old,new=sys.argv[2:4]
expected=int(sys.argv[4])
source=p.read_text()
if expected == 2 and old == 'a->next_dispatch_sequence == UINT64_MAX':
    # This guard also occurs in the v2 code. Mutate ONLY both v3
    # admission checks; leave the older adapter's source unchanged.
    begin=source.index('static axp_ui_result app_press_value(')
    end=source.index('axp_ui_result axp_app_press(', begin)
    segment=source[begin:end]
    assert segment.count(old)==2, 'v3 preflight/final exhaustion guard drift'
    source=source[:begin]+segment.replace(old,new)+source[end:]
else:
    assert source.count(old)==expected, f"exact production mutation anchor drift: {old!r}"
    source=source.replace(old,new)
p.write_text(source)
PY

  local -a sources=(
    "$ROOT/native/attoxp_handle_table.c"
    "$ROOT/vendor/attoxp/atto-xp-abi/native/attoxp_wire.c"
  )
  if test "$selector" = fifo; then
    sources+=("$work/native/attoxp_app.c")
    sources+=("$ROOT/tests/dispatch_value_v3_fifo_test.c")
  elif test "$selector" = generation; then
    cp tests/dispatch_value_v3_generation_test.c \
      tests/dispatch_value_v3_test.c \
      tests/dispatch_ticket_lifetime_test.c \
      tests/reentrant_guest_lifecycle_test.c "$work/tests/"
    sources+=("$work/tests/dispatch_value_v3_generation_test.c")
  elif test "$selector" = entropy; then
    sources+=("$work/native/attoxp_app.c")
    sources+=("$ROOT/tests/dispatch_value_v3_entropy_race_test.c")
  else
    echo "Invalid mutation selector: $selector" >&2
    return 1
  fi

  local -a extra_flags=()
  if test "$selector" = entropy; then
    extra_flags+=("-Wl,--wrap=getentropy")
  fi
  if ! clang -std=c11 -O0 -g -Wall -Wextra -Werror -pedantic -UNDEBUG \
    -pthread "${extra_flags[@]}" -Iinclude -Ivendor/attoxp/atto-xp-abi/include \
    "${sources[@]}" -o "$work/mutant" >"$work/build.log" 2>&1; then
    cat "$work/build.log" >&2
    echo "ATTOXP_${label}_MUTANT_COMPILATION_ERROR_IS_NOT_A_KILL" >&2
    rm -rf -- "$work"
    return 1
  fi
  local status=0
  "$work/mutant" >"$work/run.log" 2>&1 || status=$?
  if test "$status" -eq 0; then
    echo "ATTOXP_${label}_SOURCE_MUTANT_SURVIVED" >&2
    rm -rf -- "$work"
    return 1
  fi
  if ! grep -F 'Assertion' "$work/run.log" > "$work/assertion-witness"; then
    cat "$work/run.log" >&2
    echo "ATTOXP_${label}_MUTANT_NO_NATIVE_ASSERTION_WITNESS" >&2
    rm -rf -- "$work"
    return 1
  fi
  cat "$work/assertion-witness"
  printf 'ATTOXP_%s_SOURCE_MUTATION_KILLED=PASS\n' "$label"
  rm -rf -- "$work"
}

mutate_and_execute V3_FIFO_ADMISSION_ORDER fifo \
  'a->queue_dispatch_sequences[a->queue_head] != sequence' \
  'a->queue_dispatch_sequences[a->queue_head] == sequence'

mutate_and_execute V3_DEFERRED_CLAIM_RESTORE fifo \
  'value_restore(token); /* claim stays live: no event/pin consumed */' \
  'value_retire(token, a); /* claim stays live: no event/pin consumed */'

mutate_and_execute V3_REJECTED_SCHEDULER_ROLLBACK fifo \
  'if (posted != AXP_UI_OK) {' \
  'if (posted == AXP_UI_OK) {'

mutate_and_execute V3_CANCEL_QUEUE_WITHDRAWAL fifo \
  '(void)queue_take_dispatch(a, sequence, NULL);' \
  '(void)0;'

mutate_and_execute V3_GLOBAL_GENERATION_WRAP generation \
  'value_next_generation == UINT64_MAX' \
  'value_next_generation == (UINT64_MAX - 1u)'

mutate_and_execute V3_SCENE_SEQUENCE_WRAP generation \
  'a->next_dispatch_sequence == UINT64_MAX' \
  'a->next_dispatch_sequence == (UINT64_MAX - 1u)' 2

mutate_and_execute V3_ENTROPY_GLOBAL_LOCK entropy \
  
  if (!random_u64(&value.nonce_hi) || !random_u64(&value.nonce_lo))\n    return AXP_UI_QUOTA;\n\n  axp_mutex_lock(&value_registry_mu);' \
  
  axp_mutex_lock(&value_registry_mu);\n  if (!random_u64(&value.nonce_hi) || !random_u64(&value.nonce_lo)) {\n    axp_mutex_unlock(&value_registry_mu);\n    return AXP_UI_QUOTA;\n  }'

mutate_and_execute V3_FINAL_CLOSE_RECHECK entropy \
  'if (a->closed || a->destroy_requested) result = AXP_UI_CLOSED_SCENE;' \
  'if (0 && (a->closed || a->destroy_requested)) result = AXP_UI_CLOSED_SCENE;'

echo 'ATTOXP_V3_FIFO_EIGHT_REAL_SOURCE_MUTATIONS=PASS'
