//! Dependency-free structural shape guard for the runtime's `.atto` modules.
//! Source shape only: it reads module text and cannot parse, execute or
//! refine AttoLang, and it proves nothing about the native host table,
//! synchronization or the compiled guest. It exists so a new `src/*.atto`
//! module cannot silently drop the house invariants the sibling modules
//! (handle_fence, retirement_policy, revoke_policy) all carry.
//!
//! Invariants per tracked `src/*.atto` module:
//! 1. The first line is a `//` comment (the evidence/limits note).
//! 2. The module defines `define module <stem> as` where `<stem>` is the
//!    file's stem (e.g. `src/handle_fence.atto` -> `handle_fence`).
//! 3. The module defines `pub fnc self_check(): bool`.
//! 4. The last non-blank line is `end`.
//!
//! rustc --edition=2021 -D warnings --test tools/atto_module_shape_guard.rs -o t && ./t
//! rustc --edition=2021 -D warnings tools/atto_module_shape_guard.rs -o guard && ./guard --all
use std::env;
use std::fs;
use std::path::Path;
use std::process::{Command, ExitCode};

/// Byte-level shape checks for one `.atto` module. Returns one message per
/// violation so a caller can report all failures at once.
fn check_module_shape(path: &str, text: &str) -> Vec<String> {
    let mut problems = Vec::new();
    let stem = Path::new(path)
        .file_stem()
        .and_then(|s| s.to_str())
        .unwrap_or("");
    if stem.is_empty() {
        problems.push(format!("{path}: cannot derive module name from file stem"));
        return problems;
    }
    let mut lines = text.lines();
    match lines.next() {
        None => problems.push(format!("{path}: empty .atto module")),
        Some(first) => {
            if !first.starts_with("//") {
                problems.push(format!(
                    "{path}: line 1 is not a `//` evidence/limits comment"
                ));
            }
        }
    }
    let define = format!("define module {stem} as");
    if !text.lines().any(|line| line.trim() == define) {
        problems.push(format!(
            "{path}: no line `{define}` matching the file stem"
        ));
    }
    if !text.lines().any(|line| {
        line.trim().starts_with("pub fnc self_check(): bool")
    }) {
        problems.push(format!(
            "{path}: no `pub fnc self_check(): bool` definition"
        ));
    }
    let last = text
        .lines()
        .rev()
        .find(|line| !line.trim().is_empty());
    match last {
        None => problems.push(format!("{path}: no non-blank line")),
        Some(last) => {
            if last.trim() != "end" {
                problems.push(format!(
                    "{path}: last non-blank line is not `end` (got {:?})",
                    last.trim()
                ));
            }
        }
    }
    problems
}

fn tracked_atto_paths() -> Result<Vec<String>, String> {
    let output = Command::new("git")
        .args(["ls-files", "-z", "--cached"])
        .output()
        .map_err(|e| format!("cannot list tracked Git sources: {e}"))?;
    if !output.status.success() {
        return Err("git ls-files failed; no trusted checkout".into());
    }
    let mut sources = Vec::new();
    for raw in output.stdout.split(|&b| b == 0).filter(|p| !p.is_empty()) {
        let path = std::str::from_utf8(raw)
            .map_err(|_| "tracked path is not UTF-8".to_owned())?;
        let candidate = Path::new(path);
        let in_src = candidate
            .parent()
            .is_some_and(|p| p == Path::new("src"));
        if in_src && candidate.extension().is_some_and(|e| e == "atto") {
            sources.push(path.to_owned());
        }
    }
    sources.sort();
    if sources.is_empty() {
        return Err("no tracked src/*.atto modules; refuse vacuous sweep".into());
    }
    Ok(sources)
}

fn run_all() -> ExitCode {
    let paths = match tracked_atto_paths() {
        Ok(paths) => paths,
        Err(e) => {
            eprintln!("atto_module_shape_guard: {e}");
            return ExitCode::FAILURE;
        }
    };
    let mut failures = 0usize;
    for path in &paths {
        let text = match fs::read_to_string(path) {
            Ok(text) => text,
            Err(e) => {
                eprintln!("{path}: cannot read: {e}");
                failures += 1;
                continue;
            }
        };
        let problems = check_module_shape(path, &text);
        if problems.is_empty() {
            continue;
        }
        for problem in &problems {
            eprintln!("{problem}");
        }
        failures += 1;
    }
    if failures > 0 {
        eprintln!(
            "atto_module_shape_guard: {failures} of {} modules denied",
            paths.len()
        );
        ExitCode::FAILURE
    } else {
        println!(
            "ATTOXP_ATTO_MODULE_SHAPE_PASS modules={} checks=textual-shape-only",
            paths.len()
        );
        ExitCode::SUCCESS
    }
}

fn main() -> ExitCode {
    match env::args().nth(1).as_deref() {
        Some("--all") => run_all(),
        Some(other) => {
            eprintln!("atto_module_shape_guard: unknown argument {other} (expected --all)");
            ExitCode::FAILURE
        }
        None => {
            eprintln!("usage: atto_module_shape_guard --all");
            ExitCode::FAILURE
        }
    }
}

#[cfg(test)]
mod tests {
    use super::check_module_shape;

    fn good_module(stem: &str) -> String {
        format!(
            "// Source-only reference oracle. Limits noted here.\ndefine module {stem} as\n  pub fnc may_go(bool ready): bool {{\n    return ready;\n  }}\n  pub fnc self_check(): bool {{\n    return may_go(true) && !may_go(false);\n  }}\nend\n"
        )
    }

    #[test]
    fn admits_well_formed_module() {
        let problems = check_module_shape("src/thing.atto", &good_module("thing"));
        assert!(problems.is_empty(), "{:?}", problems);
    }

    #[test]
    fn rejects_missing_header_comment() {
        let text = good_module("thing").replacen("// Source-only reference oracle. Limits noted here.\n", "", 1);
        let problems = check_module_shape("src/thing.atto", &text);
        assert!(
            problems.iter().any(|p| p.contains("line 1")),
            "{:?}",
            problems
        );
    }

    #[test]
    fn rejects_module_name_mismatch() {
        let text = good_module("thing").replace("define module thing as", "define module other as");
        let problems = check_module_shape("src/thing.atto", &text);
        assert!(
            problems.iter().any(|p| p.contains("define module thing as")),
            "{:?}",
            problems
        );
    }

    #[test]
    fn rejects_missing_self_check() {
        let text = good_module("thing").replace("pub fnc self_check(): bool", "pub fnc selfcheck(): bool");
        let problems = check_module_shape("src/thing.atto", &text);
        assert!(
            problems.iter().any(|p| p.contains("self_check")),
            "{:?}",
            problems
        );
    }

    #[test]
    fn rejects_missing_end() {
        let text = good_module("thing").replace("end\n", "END\n");
        let problems = check_module_shape("src/thing.atto", &text);
        assert!(
            problems.iter().any(|p| p.contains("not `end`")),
            "{:?}",
            problems
        );
    }

    #[test]
    fn tolerates_trailing_blank_lines() {
        let text = format!("{}\n\n", good_module("thing"));
        let problems = check_module_shape("src/thing.atto", &text);
        assert!(problems.is_empty(), "{:?}", problems);
    }

    #[test]
    fn rejects_empty_module() {
        let problems = check_module_shape("src/empty.atto", "");
        assert!(!problems.is_empty());
    }
}
