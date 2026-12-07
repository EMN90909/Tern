#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
mkdir -p build/native
ZIG="${ZIG:-zig}"
CC="${CC:-cc}"
"$ZIG" test native/policy.zig -lc -O ReleaseSafe
"$ZIG" build-obj native/policy.zig -lc -O ReleaseSafe -fPIC -femit-bin=build/native/policy.o
"$CC" -std=c11 -O2 -Wall -Wextra -pthread native/gateway.c build/native/policy.o $(pkg-config --cflags --libs libmicrohttpd libcurl) -o build/native/tern-native
