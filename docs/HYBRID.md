# Hybrid rendering (experimental)

Noqeri owns application code, routing/rendering APIs and generated browser
assets. Zig is limited to the native deadline policy in this release; the
existing Noqeri HTTP implementation is unchanged. The optional C gateway uses
libmicrohttpd for HTTP/1.1 framing and libcurl for loopback origin requests.
It is a separate executable, not a linked Noqeri SDK backend. No Node runtime
is required. The SSG driver uses Python only at build time. The optional Zig
WASM luma example is independent of navigation and loaded only on demand.

## Build and run (Linux)

Install Zig 0.14.1, a C compiler, pkg-config, libmicrohttpd-dev and
libcurl4-openssl-dev. The published Noqeri v0.1.5.6 lacks the external
intToString/textEquals portable ABI used by Tern; the execution gate builds
Noqeri source commit df0287da85838345795f1b83e3d119de75199613 instead.
Use that source compiler (or a qualified compatible later SDK). Run:

    native/build.sh
    noqeri build-exe examples/hybrid.noqeri build/hybrid --backend=c
    ./build/hybrid

With that Noqeri origin running locally on port 8080:

    python3 tools/ssg.py --origin-port 8080 --routes examples/routes.tern --out build/site
    build/native/tern-native 8081 8080 examples/routes.tern build/site

Open http://127.0.0.1:8081. The example is intentionally public. The SSG
build generates a new output directory; deploy a new directory for each build.
The native gateway reads static pages into bounded memory at startup.

## Rendering contract

Each manifest line is: mode kind public-path origin-path tail-path ttl stale.
The last two fields are seconds, used only for ISR. Kind is html or fragment.
The stream mode is html-only and requires shell and tail origin paths.

- SSR calls the configured Noqeri origin per request.
- SSG renders declared routes before deployment and serves static output.
- ISR has per-route single-flight regeneration. A stale hit returns immediately
  while a bounded background worker refreshes it; expired or cold requests
  wait for a refresh. Upstream public max-age and stale-while-revalidate
  bound local TTL. Invalidations cannot be overwritten by an old worker.
- Partial SSR uses a dedicated public fragment endpoint and media type.
- Split streaming sends the shell before requesting the deferred HTML tail.
  The origin endpoints use page_stream_shell and page_stream_tail. Each
  origin part is still buffered and limited to 1 MiB. This is two-stage
  streaming, not arbitrary streaming from a single Noqeri handler.
- Fresh ISR fragments can expose at most ten seconds of remaining freshness
  to the browser router. Stale outputs and documents use no-store. Client
  invalidation and server invalidation are separate operations.

Set TERN_INVALIDATION_TOKEN to a random secret of at least 32 characters to
enable POST /__tern/invalidate on the loopback listener. Supply X-Tern-Token
and X-Tern-Route headers from trusted server code only. Never expose the
administrative path or token to public clients. Invalidate every affected
document and fragment route; also send a client tern:invalidate event or
call window.ternRouter.invalidate with the affected paths after a mutation.
Already rendered HTML is not automatically pushed to connected browsers.

## Safety and scope

The gateway is loopback-only, exact-route, public GET/HEAD (except streaming
HEAD) and rejects cookies, authorization, query parameters and unknown routes.
The origin is fixed to a numeric loopback port. Redirects, Set-Cookie, Vary,
Age, encoded bodies, private/no-store/no-cache responses and incompatible
media types are rejected. It does not forward arbitrary origin headers or
support personalized rendering. Keep private SSR, auth, APIs, assets, and
other HTTP methods on the existing application/reverse proxy. Configure TLS
and CSP at the external reverse proxy. Do not expose internal shell/tail
endpoints or the invalidation endpoint. The trusted origin must explicitly
mark public rendering output; do not declare pages public merely to use ISR.

The listener limits routes to 64, body size to 1 MiB per part, concurrent
connections to 32, background workers to eight and origin requests to five
seconds. Cache storage is in-process, not distributed or persistent.
Client cancellation aborts fetch and suppresses stale DOM commits. Direct SSR and split-stream origin transfers check for a disconnected downstream socket through libcurl progress callbacks. Shared ISR refreshes deliberately continue for other users. Cancellation of underlying Noqeri application work is not implemented; reverse proxies must propagate disconnects. HTTP/2, TLS termination, compression,
dynamic route parameters, automatic route discovery, and single-binary FFI
linking are not part of this gateway.

## Noqeri-UI and browser assets

Noqeri-UI owns design tokens, components and motion. Its source uses the
noqeri/ui native web loader with NOQERI_WEB_UI_PATH. Its README and Nodule
manifest currently disagree on the version, so no dependency version is
silently pinned here. A unified compiler component-to-Tern bridge is not
qualified; render the component HTML/CSS using the existing Noqeri-UI
pipeline and place it in the persistent layout or outlet. Tern keeps the routing
outlet and shared layout independent of the component system. A persistent
Noqeri-UI Loading component can be placed in a data-tern-pending wrapper;
styles/tern-motion.css shows it while the outlet is aria-busy. Use native
links and no JavaScript application source. For specialized computation only,
native/build-wasm.sh emits an optional luma WASM module; serve it as
application/wasm. page_wasm_preload is available for trusted asset URLs.

## Native dependencies and Nodules

native/dependencies.toml records the source-build requirements. libcurl and
libmicrohttpd are system-linked; preserve their licenses and notices and
review the actual distribution's license obligations. No third-party library
binary is vendored. The existing Noqeri package remains a .ndl Nodule; CI packs it and verifies
that Noqeri, Zig, C, CSS and native dependency metadata are included.
Run extracted shell scripts with sh if archive modes are non-executable.
Automatic cross-platform native dependency resolution, signed binary
artifacts and publication to the registry are not implemented here. Do not
describe this as a single-file distribution until its dependencies and
linkage are qualified.

## Qualification

native/build.sh tests Zig deadline boundaries. tests/native_rendering.py
exercises SSR, SSG, background ISR, invalidation, public/credential isolation,
fragment content types and streaming first-shell timing. It reports static
p50/p95 and stream timing. tests/navigation_browser.py tests persistent
layout identity, prefetch coalescing, cancellation and caching. CI runs on
Linux. Fixture CI run 47792932774 measured static p50 0.270 ms, p95 0.299 ms,
ISR stale hit 0.809 ms, streamed first shell 0.765 ms and total response
651.586 ms (the mock origin deferred 650 ms). Browser fixture measured
23.092 ms cached navigation and 88 vs 8190 bytes. These are fixture-only
measurements, not production or direct Zig-vs-Noqeri speedups.
