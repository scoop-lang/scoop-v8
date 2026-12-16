#!/bin/bash
# Time the link alone, independently of Cone compilation and V8 construction.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p .build
scoop build bench --release --emit-slib -o .build/bench.slib --message-format=json \
    >.build/bench.json 2>&1 || { cat .build/bench.json >&2; exit 1; }
dependencies=()
while IFS= read -r path; do
    dependencies+=(--dependency-slib "$path")
done < <(jq -r 'select(.kind == "artifact") | .dependencies[].path' .build/bench.json)
/usr/bin/time -l scoop link --root-slib .build/bench.slib \
    "${dependencies[@]}" \
    --library-path "$PWD/native/aarch64-apple-darwin" -o .build/linked-bench
stat -f '%N %z B' native/aarch64-apple-darwin/*.a .build/linked-bench
