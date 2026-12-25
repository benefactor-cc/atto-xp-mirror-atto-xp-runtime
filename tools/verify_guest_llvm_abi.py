#!/usr/bin/env python3
"""Fail-closed lexical verifier for the AttoXP LLVM guest entrypoint ABI.

This does not replace LLVM verification / type-checking or authenticate
compiler provenance. It only validates required scalar export definitions
before a C host ever calls them. Unknown compiler IR header forms are denied.
"""
import argparse
import pathlib
import re
import sys

# Function table in include/attoxp_guest_abi_v1.h. Keep exactly synchronized.
EXPORT_ARITY = {
    "axp_guest_abi_major": 0,
    "axp_guest_abi_minor": 0,
    "axp_guest_init": 0,
    "axp_guest_update": 2,
    "axp_guest_node_count": 1,
    "axp_guest_node_kind": 2,
    "axp_guest_node_parent": 2,
    "axp_guest_node_action": 2,
    "axp_guest_node_text_len": 2,
    "axp_guest_node_text_byte": 3,
}
# Calling convention must be LLVM's default C calling convention. Explicit
# fastcc / coldcc / swiftcc and varargs are intentionally not admitted.
HEADER = re.compile(
    r"^\s*define\s+"
    r"(?:(?:dso_local|noundef|local_unnamed_addr|unnamed_addr)\s+)*"
    r"i64\s+@(?P<name>[A-Za-z_][A-Za-z0-9_]*)"
    r"\((?P<args>[^)]*)\)"
    r"(?:\s+(?:#[0-9]+|local_unnamed_addr|unnamed_addr))*"
    r"\s*\{\s*$"
)
PARAM = re.compile(
    r"i64(?:\s+(?:noundef|signext|zeroext))*"
    r"(?:\s+%[A-Za-z0-9_.-]+)?$"
)
DEF_OR_DECLARE = re.compile(r"^\s*(?:define|declare)\b")
MAX_IR_BYTES = 8 * 1024 * 1024


class AbiViolation(ValueError):
    pass


def verify_ir_text(text):
    if not isinstance(text, str) or not text or "\x00" in text or "\r" in text:
        raise AbiViolation("noncanonical IR content")
    if len(text.encode("utf-8")) > MAX_IR_BYTES:
        raise AbiViolation("IR size quota")
    found = {}
    for lineno, line in enumerate(text.splitlines(), 1):
        if not DEF_OR_DECLARE.match(line):
            continue
        # Reject even a malformed header or quoted symbol for a known name.
        if not any(("@" + name) in line or ('@"' + name + '"') in line
                   for name in EXPORT_ARITY):
            continue
        m = HEADER.fullmatch(line)
        if not m:
            raise AbiViolation(f"invalid guest ABI function header at line {lineno}")
        name = m.group("name")
        if name not in EXPORT_ARITY:
            raise AbiViolation(f"unexpected axp_guest definition: {name}")
        if name in found:
            raise AbiViolation(f"duplicate ABI definition: {name}")
        raw = m.group("args").strip()
        args = raw.split(",") if raw else []
        if len(args) != EXPORT_ARITY[name] or any(
                not PARAM.fullmatch(arg.strip()) for arg in args):
            raise AbiViolation(f"ABI parameter mismatch: {name}")
        found[name] = lineno
    missing = [name for name in EXPORT_ARITY if name not in found]
    if missing:
        raise AbiViolation("missing guest ABI definitions: " + ",".join(missing))
    return found


def verify_ir_file(path):
    source = pathlib.Path(path)
    if source.is_symlink() or not source.is_file():
        raise AbiViolation("IR must be a regular file, not a symlink")
    size = source.stat().st_size
    if not 0 < size <= MAX_IR_BYTES:
        raise AbiViolation("IR size quota")
    return verify_ir_text(source.read_bytes().decode("utf-8", errors="strict"))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("llvm_ir")
    args = parser.parse_args()
    try:
        result = verify_ir_file(args.llvm_ir)
    except (AbiViolation, UnicodeError, OSError) as exc:
        print(f"ATTOXP_LLVM_ABI_SIGNATURE_REJECTED: {exc}", file=sys.stderr)
        return 2
    print(f"ATTOXP_LLVM_ABI_TEN_C_CALLING_CONVENTION_I64_EXPORTS=PASS count={len(result)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
