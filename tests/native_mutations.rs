//! Rust-only runner for security mutations against real native C sources.
//! No dependencies, no Python, no synthetic "success" from compiler failures.
//! Usage: native_mutations revoke | quiescence
use std::env;
use std::fs::{self, File};
use std::path::Path;
use std::process::{Command, ExitStatus, Stdio};
use std::thread;
use std::time::{Duration, Instant};

const REVOKE_ORIGINAL: &str = "    e->live=0;\n    e->revoked=1;";
const REVOKE_MUTANT: &str = "    e->live=1;\n    e->revoked=1;";
const QUIESCENCE_ORIGINAL: &str =
    "  while (a->inflight_posts != 0) axp_cond_wait(&a->posts_idle, &a->queue_mu);";
const QUIESCENCE_MUTANT: &str = "  /* MUTANT: destroy ignores in-flight posts */";

struct Case {
    source: &'static str,
    original: &'static str,
    replacement: &'static str,
    mutant_path: &'static str,
    executable: &'static str,
    output_log: &'static str,
    sources: &'static [&'static str],
    includes: &'static [&'static str],
    optimization: &'static str,
    counterexample: &'static str,
    success_marker: &'static str,
    timeout_seconds: u64,
}

fn case(name: &str) -> Result<Case, String> {
    match name {
        "revoke" => Ok(Case {
            source: "native/attoxp_handle_table.c",
            original: REVOKE_ORIGINAL,
            replacement: REVOKE_MUTANT,
            mutant_path: ".build/mutant_handle.c",
            executable: ".build/mutant_refinement",
            output_log: ".build/mutant_refinement.log",
            sources: &[".build/mutant_handle.c", "tests/production_refinement.c"],
            includes: &["-Iinclude"],
            optimization: "-O0",
            counterexample: "ATTOXP_REVOKE_FENCE_VIOLATION",
            success_marker: "ATTOXP_REVOKE_MUTANT_DETECTED=PASS",
            timeout_seconds: 20,
        }),
        "quiescence" => Ok(Case {
            source: "native/attoxp_app.c",
            original: QUIESCENCE_ORIGINAL,
            replacement: QUIESCENCE_MUTANT,
            mutant_path: ".build/mutant_app.c",
            executable: ".build/mutant_app_test",
            output_log: ".build/mutant_app_test.log",
            sources: &[
                "native/attoxp_handle_table.c",
                ".build/mutant_app.c",
                "native/attoxp_smoke.c",
                "vendor/attoxp/atto-xp-abi/native/attoxp_wire.c",
                "tests/app_test.c",
            ],
            includes: &["-Iinclude", "-Ivendor/attoxp/atto-xp-abi/include"],
            optimization: "-O1",
            counterexample: "ATTOXP_POST_QUIESCENCE_VIOLATION",
            success_marker: "ATTOXP_POST_QUIESCENCE_MUTANT_DETECTED=PASS",
            timeout_seconds: 30,
        }),
        _ => Err("expected exactly one mutation: revoke | quiescence".into()),
    }
}

fn replace_exactly_once(source: &str, original: &str, replacement: &str)
    -> Result<String, String>
{
    if original.is_empty() {
        return Err("empty mutation anchor is forbidden".into());
    }
    let count = source.matches(original).count();
    if count != 1 {
        return Err(format!("production mutation anchor must occur once (found {count})"));
    }
    Ok(source.replacen(original, replacement, 1))
}

fn compile_mutant(spec: &Case) -> Result<(), String> {
    let original = fs::read_to_string(spec.source)
        .map_err(|e| format!("read production source {}: {e}", spec.source))?;
    let mutant = replace_exactly_once(&original, spec.original, spec.replacement)?;
    fs::create_dir_all(".build").map_err(|e| e.to_string())?;
    fs::write(spec.mutant_path, mutant).map_err(|e| e.to_string())?;
    let compiler = env::var_os("CC").unwrap_or_else(|| "cc".into());
    let result = Command::new(compiler)
        .args(["-std=c11", spec.optimization, "-g", "-Wall", "-Wextra",
               "-Werror", "-pedantic", "-UNDEBUG", "-pthread"])
        .args(spec.includes)
        .args(spec.sources)
        .arg("-o").arg(spec.executable)
        .output()
        .map_err(|e| format!("native compiler could not start: {e}"))?;
    if !result.status.success() {
        return Err(format!(
            "native mutant failed compilation (this is NOT a killed mutant):\n{}\n{}",
            String::from_utf8_lossy(&result.stdout),
            String::from_utf8_lossy(&result.stderr),
        ));
    }
    Ok(())
}

fn wait_bounded(mut child: std::process::Child, duration: Duration)
    -> Result<ExitStatus, String>
{
    let started = Instant::now();
    loop {
        match child.try_wait() {
            Ok(Some(status)) => return Ok(status),
            Ok(None) if started.elapsed() < duration => {
                thread::sleep(Duration::from_millis(10));
            }
            Ok(None) => {
                let _ = child.kill();
                let _ = child.wait();
                return Err("native mutant timed out (NOT a killed mutant)".into());
            }
            Err(e) => {
                let _ = child.kill();
                let _ = child.wait();
                return Err(format!("cannot wait for native mutant: {e}"));
            }
        }
    }
}

fn check_witness(status: ExitStatus, output: &str, marker: &str)
    -> Result<(), String>
{
    if status.success() {
        return Err("mutant succeeded unexpectedly (test did not reject it)".into());
    }
    if !output.contains(marker) {
        return Err(format!("native executable failed without named witness {marker}"));
    }
    if !(output.contains("Assertion") || output.contains("assertion")) {
        return Err("named witness lacked an executable assertion failure".into());
    }
    Ok(())
}

fn run_mutant(spec: &Case) -> Result<(), String> {
    compile_mutant(spec)?;
    let log_path = Path::new(spec.output_log);
    let stdout = File::create(log_path)
        .map_err(|e| format!("cannot create {}: {e}", log_path.display()))?;
    let stderr = stdout.try_clone().map_err(|e| e.to_string())?;
    let child = Command::new(spec.executable)
        .stdout(Stdio::from(stdout))
        .stderr(Stdio::from(stderr))
        .spawn()
        .map_err(|e| format!("native mutant could not start: {e}"))?;
    let status = wait_bounded(child, Duration::from_secs(spec.timeout_seconds))?;
    let output = fs::read_to_string(log_path)
        .map_err(|e| format!("cannot read mutant log: {e}"))?;
    check_witness(status, &output, spec.counterexample)
        .map_err(|e| format!("{e}\n--- {} ---\n{output}", spec.output_log))?;
    println!("{}", spec.success_marker);
    Ok(())
}

fn main() {
    let mut args = env::args().skip(1);
    let result = match (args.next(), args.next()) {
        (Some(name), None) => case(&name).and_then(|spec| run_mutant(&spec)),
        _ => Err("usage: native_mutations revoke | quiescence".into()),
    };
    if let Err(error) = result {
        eprintln!("FAIL: {error}");
        std::process::exit(1);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn accepts_one_exact_source_anchor() {
        assert_eq!(
            replace_exactly_once("pre\nflag=0;\npost", "flag=0;", "flag=1;").unwrap(),
            "pre\nflag=1;\npost"
        );
    }
    #[test]
    fn rejects_missing_anchor() {
        assert!(replace_exactly_once("abc", "xyz", "mutant").is_err());
    }
    #[test]
    fn rejects_duplicate_anchor() {
        assert!(replace_exactly_once("abcabc", "abc", "mutant").is_err());
    }
    #[test]
    fn rejects_empty_anchor() {
        assert!(replace_exactly_once("abc", "", "mutant").is_err());
    }
    #[test]
    fn mutations_pin_expected_named_witnesses() {
        let revoke = case("revoke").unwrap();
        let post = case("quiescence").unwrap();
        assert_ne!(revoke.counterexample, post.counterexample);
        assert_eq!(revoke.counterexample, "ATTOXP_REVOKE_FENCE_VIOLATION");
        assert_eq!(post.counterexample, "ATTOXP_POST_QUIESCENCE_VIOLATION");
    }
    #[test]
    fn unknown_cases_fail_closed() {
        assert!(case("silent-success").is_err());
    }
    #[test]
    fn successful_native_mutant_cannot_pass() {
        #[cfg(unix)]
        {
            use std::os::unix::process::ExitStatusExt;
            assert!(check_witness(ExitStatus::from_raw(0), "Assertion ATTOXP_REVOKE_FENCE_VIOLATION", "ATTOXP_REVOKE_FENCE_VIOLATION").is_err());
        }
    }
    #[test]
    fn runtime_workflows_do_not_invoke_python_testing() {
        for workflow in [".github/workflows/host-handle.yml",
                         ".github/workflows/tlc-formal.yml"] {
            let script = fs::read_to_string(workflow).expect("workflow exists at repository root");
            assert!(!script.contains("python3"), "Python invocation found in {workflow}");
            assert!(!script.contains("setup-python"), "Python setup found in {workflow}");
        }
        for entry in fs::read_dir("tests").expect("tests directory exists") {
            let path = entry.expect("read tests entry").path();
            assert!(path.extension().is_none_or(|extension| extension != "py"),
                    "Python test file found: {}", path.display());
        }
    }

}
