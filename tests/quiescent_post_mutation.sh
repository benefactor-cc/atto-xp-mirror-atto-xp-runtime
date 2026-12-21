#!/usr/bin/env bash
# Compatibility entry point; the mutation driver and its tests are implemented
# entirely in Rust. No Python or GNU timeout is needed on Linux/macOS.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p .build
rustc --edition=2021 -D warnings tests/native_mutations.rs -o .build/native_mutations
ulimit -c 0
exec .build/native_mutations quiescence
