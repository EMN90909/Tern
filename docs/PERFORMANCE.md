# Tern performance contract

Tern is server-first. Complete HTML, native browser navigation and zero hydration or browser JavaScript are defaults. Render public static pages once and retain the Response; use response_public_page only for content independent of cookies, credentials and user data. Private responses default to private, no-store. Immutable caching is reserved for fingerprinted assets. Route-only requests skip header and body access; authenticated and body handlers must use request_from_client.

| Metric | Qualification budget |
|---|---|
| Mobile Lighthouse performance | 90–100 |
| Desktop Lighthouse performance | 95–100 |
| LCP | <= 2500 ms |
| CLS | <= 0.1 |
| Interaction latency | <= 200 ms |
| Warm trivial local API p95 | <10 ms |
| Browser-cached navigation p95 | <100 ms |
| Idle RSS of native reference executable | <20 MiB |

The performance workflow builds the reference application from Noqeri compiler source, compiles it to a native executable and runs the same HTTP/browser harness as the compiler repository. Node is used only in CI for Lighthouse/Playwright, not in the shipped server or website. A passing run is required before claiming measured results. Lab Event Timing is a proxy; field INP requires real-user monitoring at p75. The benchmark is intentionally a trivial local workload, not a guarantee for external networks, application assets, databases or concurrent traffic. Provide image dimensions, reserve layout space, prioritize the LCP image and avoid third-party render-blocking assets.

The native transport is still HTTP/1.1 with connection close, not a fully qualified Tokio-equivalent async runtime or HTTP/2/TLS stack. Public caching is opt-in, never use it for personalized HTML. Tern does not silently inject scripts.
