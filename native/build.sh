#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
mkdir -p build/native
ZIG="${ZIG:-zig}"
CC="${CC:-cc}"
"$ZIG" test native/policy.zig -lc -O ReleaseSafe
"$ZIG" build-lib native/policy.zig -static -lc -O ReleaseSafe -fPIC -fcompiler-rt -femit-bin=build/native/libtern-policy.a
"$CC" -std=c11 -O2 -Wall -Wextra -Werror -pthread native/gateway.c build/native/libtern-policy.a $(pkg-config --cflags --libs libmicrohttpd libcurl) -o build/native/tern-native

"$CC" -std=c11 -O2 -Wall -Wextra -Werror -pthread native/gateway_async.c native/vendor/rill/reactor.c build/native/libtern-policy.a $(pkg-config --cflags --libs libmicrohttpd libcurl) -o build/native/tern-native-rill
