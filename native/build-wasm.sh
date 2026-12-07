#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
mkdir -p build/wasm
zig build-exe native/wasm/luma.zig -target wasm32-freestanding -O ReleaseSmall -fno-entry -rdynamic -femit-bin=build/wasm/tern-luma.wasm
