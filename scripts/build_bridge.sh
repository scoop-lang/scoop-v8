#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
v8="$PWD/.build/v8"
out="$v8/out/release"
dest="$PWD/native/aarch64-apple-darwin"
mkdir -p "$dest" .build/bridge
# Derive public ABI switches from the same GN target as the engine.
(cd "$v8"; gn desc out/release //:v8_monolith defines) |
    grep -E '^(V8_|CPPGC_)' | sed 's/^/-D/' >.build/bridge/defines.rsp
objects=()
for source in native/*.cpp; do
    object=".build/bridge/$(basename "$source" .cpp).o"
    objects+=("$object")
    xcrun clang++ -O3 -std=c++20 -fno-exceptions -fno-rtti -DNDEBUG \
        -Wall -Wextra -Wno-missing-field-initializers -Werror -mmacosx-version-min=12.0 \
        -isystem "$v8/include" -isystem "$out/gen/include" \
        @.build/bridge/defines.rsp -c "$source" -o "$object"
done
xcrun libtool -static -o "$dest/libscoop_v8.a" "${objects[@]}"
cp -p "$out/obj/libv8_monolith.a" "$dest/libv8_monolith.a"
