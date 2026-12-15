#!/bin/bash
# Time the link alone, independently of Cone compilation and V8 construction.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p .build
scoop build . --release --emit-slib -o .build/scoop.v8.slib
scoop build bench --release --emit-slib -o .build/bench.slib
/usr/bin/time -l scoop link --root-slib .build/bench.slib \
    --dependency-slib .build/scoop.v8.slib \
    --library-path "$PWD/native/aarch64-apple-darwin" -o .build/linked-bench
stat -f '%N %z B' native/aarch64-apple-darwin/*.a .build/linked-bench
