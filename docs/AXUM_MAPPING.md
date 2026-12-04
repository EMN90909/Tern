<!-- Made by Noethric Labs | Creator: Nasong'o Emmanuel | License: MIT OR Apache-2.0 -->
# Axum-to-Tern mapping

| Axum idea | Tern native surface |
| --- | --- |
| `Router` | `Router` with caller-owned `Route` storage |
| `get` / `post` route registration | `router_add` with an explicit method string |
| `Request` | `Request` record populated from the native HTTP ABI |
| `Response` | `Response` record plus `response_html`, `response_json`, `response_text` and `response_redirect` |
| `State` | application-owned Noqeri records passed to the route loop |
| middleware layers | `LayerPolicy` validation and application-owned policy order |
| `Json<T>` | JSON response body + Noqeri JSON package integration |
| `IntoResponse` | response constructor functions |
| graceful shutdown | application-owned `Server.open` lifecycle and `server_close` |
| `tower-http` preload/cache headers | `RuntimePolicy`, `route_prefetch` and explicit `PageShell` head output |
| HTML templates / SSR | `PageShell` plus `page_shell_html` (server-first, caller-owned strings) |
| client enhancement | ClientLibrary adapters and runtime_navigation_script |
| search metadata and discovery | Seo, seo_head, seo_robots_txt, seo_sitemap_url and seo_hreflang |

Tern currently implements the native, allocation-light core that can run on
the existing Noqeri bootstrap HTTP ABI. It does not claim full Axum parity:
typed handler function values, async executors, HTTP/2, multipart extraction,
WebSocket server upgrades and callback-composed middleware require additional
compiler/runtime ABI work. Those are tracked as explicit follow-on milestones,
not hidden behind a JavaScript or Node adapter. SEO/AEO/GEO support means
crawlable HTML, canonical/robots/structured-data output, and useful
people-first content; it does not depend on an `llms.txt` or other ranking
hack.
