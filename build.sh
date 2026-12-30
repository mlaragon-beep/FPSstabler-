#!/bin/sh
# Usage: PERLIN_API=/path/to/perlin-api ./build.sh   (needs clang + wasm-ld)
set -e
here=$(cd "$(dirname "$0")" && pwd)
api=${PERLIN_API:-"$here/../perlin-api-main"}
mkdir -p "$here/build"
clang --target=wasm32 -O2 -std=c11 -nostdlib -ffreestanding -fno-builtin -fvisibility=hidden -Wall -Wextra \
  -Wno-unused-function -Wno-unused-parameter \
  -Wl,--no-entry -Wl,--export-dynamic -Wl,--allow-undefined -Wl,--strip-all -Wl,-z,stack-size=65536 \
  -I "$api/sdk" -I "$here/src" -o "$here/build/fpsstabler.wasm" "$here/src/main.c" "$here/src/core.c"
cp "$here/src/fpsstabler.json" "$here/build/fpsstabler.json"
ls -l "$here/build"
