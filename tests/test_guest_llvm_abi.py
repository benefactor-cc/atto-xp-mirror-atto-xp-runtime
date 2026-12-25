"""Adversarial signature tests. Never claim synthetic IR is compiler proof."""
import importlib.util
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    "attoxp_guest_ir_abi", ROOT / "tools" / "verify_guest_llvm_abi.py")
abi = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(abi)


def baseline():
    return "\n".join(
        "define i64 @" + name + "(" + ", ".join(
            "i64 %p" + str(i) for i in range(arity)) + ") {\n"
        "entry:\n  ret i64 0\n}\n"
        for name, arity in abi.EXPORT_ARITY.items()
    )


class GuestAbiTest(unittest.TestCase):
    def check_denied(self, text):
        with self.assertRaises(abi.AbiViolation):
            abi.verify_ir_text(text)

    def test_ten_c_abi_exports(self):
        self.assertEqual(len(abi.verify_ir_text(baseline())), 10)

    def test_false_comment_is_not_definition(self):
        src = baseline().replace(
            "define i64 @axp_guest_update",
            "; define i64 @axp_guest_update", 1)
        self.check_denied(src)

    def test_missing_or_duplicate_abi(self):
        src = baseline()
        self.check_denied(src.replace("define i64 @axp_guest_update", "define i64 @other", 1))
        self.check_denied(src + "define i64 @axp_guest_init() { ret i64 0 }\n")

    def test_wrong_return_type(self):
        self.check_denied(baseline().replace(
            "define i64 @axp_guest_update", "define i32 @axp_guest_update", 1))

    def test_incorrect_parameter_arity(self):
        self.check_denied(baseline().replace(
            "@axp_guest_update(i64 %p0, i64 %p1)",
            "@axp_guest_update(i64 %p0)", 1))
        self.check_denied(baseline().replace(
            "@axp_guest_init()", "@axp_guest_init(i64 %state)", 1))

    def test_pointer_and_varargs_not_c_scalar_abi(self):
        self.check_denied(baseline().replace(
            "@axp_guest_update(i64 %p0, i64 %p1)",
            "@axp_guest_update(ptr %p0, i64 %p1)", 1))
        self.check_denied(baseline().replace(
            "@axp_guest_update(i64 %p0, i64 %p1)",
            "@axp_guest_update(i64 %p0, i64 %p1, ...)", 1))
        self.check_denied(baseline().replace(
            "@axp_guest_update(i64 %p0, i64 %p1)",
            "@axp_guest_update(i64 %p0, i32 %p1)", 1))

    def test_nondefault_calling_convention_and_quoted_alias(self):
        self.check_denied(baseline().replace(
            "define i64 @axp_guest_update",
            "define fastcc i64 @axp_guest_update", 1))
        self.check_denied(baseline().replace(
            "@axp_guest_update(", '@"axp_guest_update"(', 1))
        self.check_denied(baseline().replace(
            "define i64 @axp_guest_init", "declare i64 @axp_guest_init", 1))

    def test_ambiguous_attributes_and_size(self):
        self.check_denied(baseline().replace(
            "define i64 @axp_guest_update",
            "define hidden protected i64 @axp_guest_update", 1))
        self.check_denied(baseline() + "\x00")
        self.check_denied(baseline().replace("\n", "\r\n"))
        self.check_denied("x" * (abi.MAX_IR_BYTES + 1))

    def test_positive_real_clang_generated_c_guest_ir(self):
        clang = shutil.which("clang")
        if not clang:
            self.skipTest("clang unavailable")
        with tempfile.TemporaryDirectory() as d:
            target = pathlib.Path(d) / "guest.ll"
            subprocess.run(
                [clang, "-S", "-emit-llvm", "-O0", "-std=c11",
                 str(ROOT / "tests" / "linked_guest_host_stub.c"),
                 "-o", str(target)], check=True, timeout=30)
            self.assertEqual(len(abi.verify_ir_file(target)), 10)

    def test_symlink_and_empty_file_fail_closed(self):
        with tempfile.TemporaryDirectory() as d:
            target = pathlib.Path(d) / "empty.ll"
            target.write_text("")
            self.check_denied_file(target)
            symlink = pathlib.Path(d) / "alias.ll"
            symlink.symlink_to(target)
            self.check_denied_file(symlink)

    def check_denied_file(self, path):
        with self.assertRaises(abi.AbiViolation):
            abi.verify_ir_file(path)


if __name__ == "__main__":
    unittest.main()
