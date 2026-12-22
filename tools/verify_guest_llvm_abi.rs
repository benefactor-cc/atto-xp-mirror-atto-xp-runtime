//! Fail-closed lexical verifier for the AttoXP LLVM guest entrypoint ABI.
//!
//! Rust port of `tools/verify_guest_llvm_abi.py` (Rust-over-Python policy).
//! Does not replace LLVM verification / type-checking or authenticate
//! compiler provenance. Only validates required scalar export definitions
//! before a C host ever calls them. Unknown compiler IR header forms denied.
//!
//! Usage: `verify_guest_llvm_abi <llvm_ir>`
//! Tests: `rustc --edition=2021 --test tools/verify_guest_llvm_abi.rs`
use std::collections::BTreeMap;
use std::env;
use std::fs;
use std::path::Path;
use std::process::ExitCode;

const MAX_IR_BYTES: usize = 8 * 1024 * 1024;

// Function table in include/attoxp_guest_abi_v1.h. Keep exactly synchronized.
const EXPORT_ARITY: &[(&str, usize)] = &[
    ("axp_guest_abi_major", 0),
    ("axp_guest_abi_minor", 0),
    ("axp_guest_init", 0),
    ("axp_guest_update", 2),
    ("axp_guest_node_count", 1),
    ("axp_guest_node_kind", 2),
    ("axp_guest_node_parent", 2),
    ("axp_guest_node_action", 2),
    ("axp_guest_node_text_len", 2),
    ("axp_guest_node_text_byte", 3),
];

fn arity_of(name: &str) -> Option<usize> {
    EXPORT_ARITY.iter().find(|(n, _)| *n == name).map(|(_, a)| *a)
}

fn is_ident_start(c: char) -> bool { c.is_ascii_alphabetic() || c == '_' }
fn is_ident_char(c: char) -> bool { c.is_ascii_alphanumeric() || c == '_' }

/// Parse a `define` header line. Returns (name, raw_args) or None.
fn parse_header(line: &str) -> Option<(&str, &str)> {
    let mut rest = line.trim_start();
    if !rest.starts_with("define") { return None; }
    rest = &rest["define".len()..];
    if !rest.starts_with(char::is_whitespace) { return None; }
    rest = rest.trim_start();
    // Optional leading attributes.
    loop {
        let mut consumed = false;
        for attr in ["dso_local", "noundef", "local_unnamed_addr", "unnamed_addr"] {
            if rest.starts_with(attr) {
                let after = &rest[attr.len()..];
                if after.starts_with(char::is_whitespace) {
                    rest = after.trim_start();
                    consumed = true;
                    break;
                }
            }
        }
        if !consumed { break; }
    }
    if !rest.starts_with("i64") { return None; }
    rest = &rest["i64".len()..];
    if !rest.starts_with(char::is_whitespace) { return None; }
    rest = rest.trim_start();
    if !rest.starts_with('@') { return None; }
    rest = &rest[1..];
    let name_end = rest.find(|c: char| !is_ident_char(c))?;
    if name_end == 0 || !is_ident_start(rest.chars().next().unwrap()) { return None; }
    let (name, mut rest) = rest.split_at(name_end);
    if !rest.starts_with('(') { return None; }
    let close = rest.find(')')?;
    let args = &rest[1..close];
    rest = &rest[close + 1..];
    // Optional suffix attributes, each preceded by whitespace.
    loop {
        let trimmed = rest.trim_start();
        if trimmed.len() == rest.len() || trimmed.starts_with('{') { break; }
        if let Some(s) = trimmed.strip_prefix('#') {
            let digits: String = s.chars().take_while(|c| c.is_ascii_digit()).collect();
            if digits.is_empty() { return None; }
            rest = &s[digits.len()..];
        } else {
            let mut consumed = false;
            for attr in ["local_unnamed_addr", "unnamed_addr"] {
                if trimmed.starts_with(attr) {
                    let after = &trimmed[attr.len()..];
                    if after.is_empty() || after.starts_with(char::is_whitespace) {
                        rest = after;
                        consumed = true;
                        break;
                    }
                }
            }
            if !consumed { return None; }
        }
    }
    let rest = rest.trim_start();
    if !rest.starts_with('{') { return None; }
    if !rest[1..].trim().is_empty() { return None; }
    Some((name, args))
}

fn param_ok(arg: &str) -> bool {
    let mut rest = arg.trim();
    if !rest.starts_with("i64") { return false; }
    rest = &rest["i64".len()..];
    loop {
        let trimmed = rest.trim_start();
        if trimmed.is_empty() || trimmed.starts_with('%') { break; }
        let mut consumed = false;
        for attr in ["noundef", "signext", "zeroext"] {
            if trimmed.starts_with(attr) {
                let after = &trimmed[attr.len()..];
                if after.is_empty() || after.starts_with(char::is_whitespace) {
                    rest = after;
                    consumed = true;
                    break;
                }
            }
        }
        if !consumed { return false; }
    }
    let rest = rest.trim_start();
    if rest.is_empty() { return true; }
    if !rest.starts_with('%') { return false; }
    let name = &rest[1..];
    !name.is_empty() && name.chars().all(|c| is_ident_char(c) || c == '.' || c == '-')
}

fn verify_ir_text(text: &str) -> Result<BTreeMap<String, usize>, String> {
    if text.is_empty() || text.contains('\0') || text.contains('\r') {
        return Err("noncanonical IR content".to_string());
    }
    if text.len() > MAX_IR_BYTES { return Err("IR size quota".to_string()); }
    let mut found: BTreeMap<String, usize> = BTreeMap::new();
    for (idx, line) in text.split('\n').enumerate() {
        let trimmed = line.trim_start();
        let is_def = trimmed.starts_with("define")
            && trimmed["define".len()..].starts_with(char::is_whitespace)
            || trimmed.starts_with("declare")
            && trimmed["declare".len()..].starts_with(char::is_whitespace);
        if !is_def { continue; }
        if !EXPORT_ARITY.iter().any(|(name, _)| {
            line.contains(&format!("@{name}")) || line.contains(&format!("@\"{name}\""))
        }) {
            continue;
        }
        let (name, raw_args) = parse_header(line)
            .ok_or_else(|| format!("invalid guest ABI function header at line {}", idx + 1))?;
        let arity = arity_of(name)
            .ok_or_else(|| format!("unexpected axp_guest definition: {name}"))?;
        if found.contains_key(name) {
            return Err(format!("duplicate ABI definition: {name}"));
        }
        let raw = raw_args.trim();
        let args: Vec<&str> = if raw.is_empty() { Vec::new() } else { raw.split(',').collect() };
        if args.len() != arity || args.iter().any(|a| !param_ok(a)) {
            return Err(format!("ABI parameter mismatch: {name}"));
        }
        found.insert(name.to_string(), idx + 1);
    }
    let missing: Vec<&str> = EXPORT_ARITY.iter()
        .filter(|(name, _)| !found.contains_key(*name)).map(|(name, _)| *name).collect();
    if !missing.is_empty() {
        return Err(format!("missing guest ABI definitions: {}", missing.join(",")));
    }
    Ok(found)
}

fn verify_ir_file(path: &Path) -> Result<BTreeMap<String, usize>, String> {
    let md = fs::symlink_metadata(path).map_err(|e| e.to_string())?;
    if md.file_type().is_symlink() || !md.is_file() {
        return Err("IR must be a regular file, not a symlink".to_string());
    }
    if md.len() == 0 || md.len() > MAX_IR_BYTES as u64 {
        return Err("IR size quota".to_string());
    }
    let bytes = fs::read(path).map_err(|e| e.to_string())?;
    let text = std::str::from_utf8(&bytes).map_err(|_| "invalid UTF-8".to_string())?;
    verify_ir_text(text)
}

fn main() -> ExitCode {
    let args: Vec<String> = env::args().collect();
    if args.len() != 2 {
        eprintln!("usage: verify_guest_llvm_abi <llvm_ir>");
        return ExitCode::from(2);
    }
    match verify_ir_file(Path::new(&args[1])) {
        Ok(result) => {
            println!("ATTOXP_LLVM_ABI_TEN_C_CALLING_CONVENTION_I64_EXPORTS=PASS count={}", result.len());
            ExitCode::SUCCESS
        }
        Err(e) => {
            eprintln!("ATTOXP_LLVM_ABI_SIGNATURE_REJECTED: {e}");
            ExitCode::from(2)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::PathBuf;
    use std::process::Command;

    fn baseline() -> String {
        EXPORT_ARITY.iter().map(|(name, arity)| {
            let params: Vec<String> = (0..*arity).map(|i| format!("i64 %p{i}")).collect();
            format!("define i64 @{name}({}) {{\nentry:\n  ret i64 0\n}}\n", params.join(", "))
        }).collect()
    }
    fn denied(text: &str) { assert!(verify_ir_text(text).is_err(), "expected denial"); }
    fn denied_file(path: &Path) { assert!(verify_ir_file(path).is_err(), "expected file denial"); }
    fn root() -> PathBuf { env::current_dir().unwrap() }

    #[test] fn ten_c_abi_exports() { assert_eq!(verify_ir_text(&baseline()).unwrap().len(), 10); }
    #[test] fn false_comment_is_not_definition() {
        denied(&baseline().replace("define i64 @axp_guest_update", "; define i64 @axp_guest_update"));
    }
    #[test] fn missing_or_duplicate_abi() {
        denied(&baseline().replace("define i64 @axp_guest_update", "define i64 @other"));
        denied(&format!("{}define i64 @axp_guest_init() {{ ret i64 0 }}\n", baseline()));
    }
    #[test] fn wrong_return_type() {
        denied(&baseline().replace("define i64 @axp_guest_update", "define i32 @axp_guest_update"));
    }
    #[test] fn incorrect_parameter_arity() {
        denied(&baseline().replace("@axp_guest_update(i64 %p0, i64 %p1)", "@axp_guest_update(i64 %p0)"));
        denied(&baseline().replace("@axp_guest_init()", "@axp_guest_init(i64 %state)"));
    }
    #[test] fn pointer_and_varargs_not_c_scalar_abi() {
        denied(&baseline().replace("@axp_guest_update(i64 %p0, i64 %p1)", "@axp_guest_update(ptr %p0, i64 %p1)"));
        denied(&baseline().replace("@axp_guest_update(i64 %p0, i64 %p1)", "@axp_guest_update(i64 %p0, i64 %p1, ...)"));
        denied(&baseline().replace("@axp_guest_update(i64 %p0, i64 %p1)", "@axp_guest_update(i64 %p0, i32 %p1)"));
    }
    #[test] fn nondefault_calling_convention_and_quoted_alias() {
        denied(&baseline().replace("define i64 @axp_guest_update", "define fastcc i64 @axp_guest_update"));
        denied(&baseline().replace("@axp_guest_update(", "@\"axp_guest_update\"("));
        denied(&baseline().replace("define i64 @axp_guest_init", "declare i64 @axp_guest_init"));
    }
    #[test] fn ambiguous_attributes_and_size() {
        denied(&baseline().replace("define i64 @axp_guest_update", "define hidden protected i64 @axp_guest_update"));
        denied(&format!("{}\0", baseline()));
        denied(&baseline().replace('\n', "\r\n"));
        denied(&"x".repeat(MAX_IR_BYTES + 1));
    }
    #[test] fn positive_real_clang_generated_c_guest_ir() {
        if Command::new("clang").arg("--version").output().is_err() { return; }
        let dir = env::temp_dir().join(format!("attoxp-guest-abi-{}-{}", std::process::id(),
            std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()));
        std::fs::create_dir_all(&dir).unwrap();
        let target = dir.join("guest.ll");
        let status = Command::new("clang").args(["-S", "-emit-llvm", "-O0", "-std=c11",
            &root().join("tests/linked_guest_host_stub.c").to_string_lossy(),
            "-o", &target.to_string_lossy()]).status().unwrap();
        assert!(status.success());
        assert_eq!(verify_ir_file(&target).unwrap().len(), 10);
        let _ = std::fs::remove_dir_all(&dir);
    }
    #[test] fn symlink_and_empty_file_fail_closed() {
        let dir = env::temp_dir().join(format!("attoxp-guest-abi-empty-{}-{}", std::process::id(),
            std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()));
        std::fs::create_dir_all(&dir).unwrap();
        let target = dir.join("empty.ll");
        std::fs::write(&target, "").unwrap();
        denied_file(&target);
        let symlink = dir.join("alias.ll");
        std::os::unix::fs::symlink(&target, &symlink).unwrap();
        denied_file(&symlink);
        let _ = std::fs::remove_dir_all(&dir);
    }
}
