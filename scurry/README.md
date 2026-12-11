# Scurry — Native HTTP & Middleware Framework for Noqeri (MIT)

Scurry is Noqeri's high-throughput, bare-metal HTTP/1.1 & middleware micro-framework with Express 5 ergonomics inside [Tern](file:///home/antigravity/EMN90909/Tern), built directly over Noqeri's native toolchain and C11 + Rust + Zig interoperability:

- **Zero-GC Linear Request Context (`Ctx`) & O(1) Arena Reset (`Leash`)**: Each request borrows `&mut Ctx`; response flush resets arena bytes in $O(1)$ without heap churn.
- **Compressed Pattern Matcher & Pre-Flattened Middleware Chains**: Static routes, `:param`, `{/:opt}`, `*wildcard`, `app_use`, `app_use_router`, strict `100..599` status validation, and `?` error propagation to `app_on_error`.
- **Polyglot Native Reactor (`native/`)**:
  - `native/scurry_core.c`: Multi-worker `SO_REUSEPORT` `epoll` event loop, bounded zero-mutex per-worker connection slab, `RLIMIT_NOFILE` FD warm-up, `TCP_QUICKACK` / keep-alive tuning, pipelined response batching, clean `SIGTERM` worker drain, and `sendfile` static serving.
  - `native/scurry_rs/src/lib.rs`: Zero-`std` `#![no_std]` Rust library providing SWAR `\r\n\r\n` header scanning, SWAR zero-alloc request-line parsing (`scurry_rs_parse_req_line`), lock-free atomic sliding-window rate limiting, weak ETag hashing, JSON structural validation, and canonical path-traversal guards.
  - `native/scurry_zig.zig` (+ `scurry_zig_compat.c` fallback): Overflow-checked `Content-Length` parser, monotonic `TimerWheel` Slowloris deadline checks, and cache policy classification.
- **Loom Static Binary Linking (< 1 MB)**: Compiles to a single dependency-free native binary via `noqeri build-exe ... --backend=llvm -O3 --thinlto` (with `--backend=c` portability fallback).
- **Content Negotiation**: Built-in support for `application/json`, `application/x-www-form-urlencoded`, and native Noqeri formats (`application/nqon`, `application/nqonl`, `text/nqsv`).
- **Spark Compute Kernel (`examples/spark_score.noqeri`)**: Pure-Noqeri scalar `float` kernel (`score_endpoint(latency_ms, error_rate, queue_depth)`) lifted to bounded Spark f32 WGSL via `noqeri compute-wgsl scurry/examples/spark_score.noqeri score_endpoint 256 /tmp/spark_scurry.wgsl`.
- **Porta Integration**: Transpile Express.js repositories into native Scurry binaries with `porta app front-door <repo> --target scurry`.

