#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
cd "$(dirname "$0")/.."
mkdir -p build

NOQERI="${NOQERI:-/home/antigravity/EMN90909/Noqeri/build/noqeri}"
RUSTC="${RUSTC:-rustc}"
CLANG="${CLANG:-clang}"
ZIG="${ZIG:-zig}"

echo "[scurry] 1. Compiling Rust no_std HTTP SIMD & Security library (libscurry_rs.a)"
"$RUSTC" --crate-type staticlib --edition 2021 -C opt-level=3 -C panic=abort -C force-unwind-tables=no -C codegen-units=1 \
  native/scurry_rs/src/lib.rs -o build/libscurry_rs.a

echo "[scurry] 2. Compiling Zig monotonic deadline & alignment module (scurry_zig.o)"
if command -v "$ZIG" >/dev/null 2>&1; then
  "$ZIG" build-obj native/scurry_zig.zig -OReleaseFast -femit-bin=build/scurry_zig.o
else
  "$CLANG" -std=c11 -O3 -ffunction-sections -fdata-sections -c native/scurry_zig_compat.c -o build/scurry_zig.o
fi

echo "[scurry] 3. Compiling C11 epoll/keep-alive zero-alloc engine (scurry_core.o)"
"$CLANG" -std=c11 -O3 -Wall -Wextra -ffunction-sections -fdata-sections -c native/scurry_core.c -o build/scurry_core.o

echo "[scurry] 4. Running Noqeri type check and LLVM AOT unit tests"
"$NOQERI" check src/scurry.noqeri
"$NOQERI" check tests/scurry_test.noqeri
"$NOQERI" build-exe tests/scurry_test.noqeri build/scurry_unit_test --backend=llvm -O3
./build/scurry_unit_test

echo "[scurry] 5. Building single Loom static native server (LLVM AOT -O3 --thinlto)"
"$NOQERI" build-exe examples/hello_api.noqeri build/scurry_hello_llvm --backend=llvm -O3 --thinlto

echo "[scurry] 6. Building C11 fallback binary for portability verification"
"$NOQERI" build-exe examples/hello_api.noqeri build/scurry_hello_c11 --backend=c -O3

ls -lh build/scurry_hello_llvm build/scurry_hello_c11 build/libscurry_rs.a build/scurry_zig.o build/scurry_core.o
