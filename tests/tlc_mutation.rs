//! Fail-closed fixture builder for the real TLC safety model.
//! The Rust binary only prepares a named negative mutant. TLC itself must run
//! and report the expected invariant violation before CI counts this as PASS.
use std::fs;

const SOURCE: &str = "formal/HandleLifecycle.tla";
const DEST: &str = "formal/HandleLifecycleMutant.tla";
const OLD_MODULE: &str = "MODULE HandleLifecycle";
const NEW_MODULE: &str = "MODULE HandleLifecycleMutant";
const OLD_GUARD: &str = "  /\\ pins > 0";
const NEW_GUARD: &str = "  /\\ pins >= 0";

fn replace_once(input: &str, old: &str, new: &str) -> Result<String, String> {
    if old.is_empty() || input.matches(old).count() != 1 {
        return Err(format!("expected one exact TLC source anchor: {old:?}"));
    }
    Ok(input.replacen(old, new, 1))
}

fn make_mutant(input: &str) -> Result<String, String> {
    let renamed = replace_once(input, OLD_MODULE, NEW_MODULE)?;
    replace_once(&renamed, OLD_GUARD, NEW_GUARD)
}

fn main() {
    let result = (|| -> Result<(), String> {
        let original = fs::read_to_string(SOURCE).map_err(|e| e.to_string())?;
        let mutant = make_mutant(&original)?;
        fs::write(DEST, mutant).map_err(|e| e.to_string())?;
        println!("ATTOXP_TLC_RUST_MUTATION_CREATED=PASS");
        Ok(())
    })();
    if let Err(error) = result {
        eprintln!("FAIL: {error}");
        std::process::exit(1);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn creates_exact_model_guard_mutation() {
        let input = "---- MODULE HandleLifecycle ----\nStep ==\n  /\\ pins > 0\n";
        let result = make_mutant(input).unwrap();
        assert!(result.contains("MODULE HandleLifecycleMutant"));
        assert!(result.contains("  /\\ pins >= 0"));
        assert!(!result.contains("  /\\ pins > 0"));
    }
    #[test]
    fn missing_guard_fails_closed() {
        assert!(make_mutant("---- MODULE HandleLifecycle ----\nStep == TRUE").is_err());
    }
    #[test]
    fn duplicate_guard_fails_closed() {
        let input = "MODULE HandleLifecycle\n  /\\ pins > 0\n  /\\ pins > 0\n";
        assert!(make_mutant(input).is_err());
    }
    #[test]
    fn missing_or_duplicate_module_fails_closed() {
        assert!(make_mutant("  /\\ pins > 0\n").is_err());
        assert!(make_mutant(
            "MODULE HandleLifecycle\nMODULE HandleLifecycle\n  /\\ pins > 0\n"
        ).is_err());
    }
}
