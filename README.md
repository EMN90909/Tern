<!-- Made by Noethric Labs | Creator: Nasong'o Emmanuel | License: MIT OR Apache-2.0 -->
# Tern for Noqeri

Development package version: 0.3.0.

Tern is Noqeri's native web application layer, inspired by Axum's explicit
router and request/response model. It is designed for the native toolchain:
Noqeri application source, with no mandatory Node.js, npm or browser
JavaScript for ordinary SSR. The optional hybrid renderer is a separate native
listener while the Noqeri SDK's transport and C ABI mature.

## Current API

`src/tern.noqeri` provides:

- caller-owned bounded route storage and exact method/path matching;
- typed `Request`, `Response`, `Server`, `ServerConfig` and `LayerPolicy`
  records;
- native HTTP listen/accept/respond bridges;
- HTML, JSON, text and redirect responses;
- concise request matching and common response helpers;
- cache-control and redirect headers are carried through the native HTTP ABI;
- security-first middleware policy validation;
- API endpoint contracts for JSON/text bodies, authentication requirements and
  bounded request sizes;
- browser-compatible WebSocket upgrade/session primitives with bounded frames,
  message limits, protocol selection and close-code validation;
- SEO, AEO and GEO fundamentals: canonical/robots/social metadata, reciprocal
  hreflang, robots.txt and sitemap fragments, WebPage/Breadcrumb/FAQ/Q&A/
  Organization/LocalBusiness JSON-LD helpers, and server-first answer content;
- a CSS-only motion profile with strong ease-out, stagger support,
  `scroll-behavior: smooth` and `prefers-reduced-motion` handling.
- explicit client-library adapters for GSAP, Lenis, Three.js, Lottie, Noqeri-UI,
  shadcn/ui and Mantine; adapters emit preload/script tags only for runtime
  assets and keep component registries opt-in;
- progressive page shells with document prefetch, View Transitions when
  supported, reduced-motion handling, and server-first HTML/JSON-LD output for
  crawlers and answer-oriented consumers.
- CSS document transitions and route prefetch links that work with ordinary
  anchors when JavaScript is disabled; optional client navigation can then
  reconcile fetched HTML without a full document reload.

The API is deliberately allocation-light and keeps ownership visible. Route
storage is supplied by the application, which makes the same code usable in a
small static binary or a larger service.

## Example

```noqeri
import "../src/tern.noqeri"

let routes: [Route; 4]
let router: Router
router_init(&router, &routes[0], 4 as usize)
router_add(&router, "GET", "/", "home", 1)
router_add(&router, "GET", "/health", "health", 2)

let config: ServerConfig
server_config_default(&config)
config.port = 8080 as u32
let server: Server
server_listen(&server, &config)

while server.open {
    let client: isize = server_accept(&server)
    if client < 0 as isize { break }
    let request: Request
    let response: Response
    request_from_client(client as usize, &request)
    response_html(&response, 200, "<h1>Hello from Tern</h1>")
    response_write(client as usize, &response)
}
server_close(&server)
```

The framework surface is production-oriented, but the current Noqeri single
binary ABI still needs native implementations for `websocketUpgrade`, async
handler values, HTTP/2, multipart extraction and callback-composed middleware.
Those symbols are explicit in Tern so the ABI can evolve without a JavaScript
or Node.js fallback; the package does not claim those runtime capabilities are
already linked by the current SDK binary. Third-party client libraries remain
application-owned assets: pin them, provide integrity metadata where the
deployment supports it, and keep the server-rendered HTML meaningful with
JavaScript disabled.

The search contract and examples live in SEO_AEO_GEO.md.

For crawl control use `seo_robots_txt_policy(true, sitemap)` to permit crawlers
or `seo_robots_txt_policy(false, "")` to disallow the site. `seo_llms_txt`
provides a small answer-oriented discovery document; it does not override
`robots.txt` or guarantee indexing.

## Native websites

For a complete no-JavaScript website, use Tern's primitives with Noqeri's
native web compiler (`noqeri-web build`, `serve-app`, or `compile`). The browser
receives ordinary HTML/CSS. Motion is progressive enhancement and never hides
content when motion is disabled.

Use `page_transition_css(280, "slide")` in the page shell for JavaScript-free
cross-document transitions on supporting browsers. The ordinary anchor remains
the fallback. With the optional client enabled, Tern negotiates outlet-only HTML and keeps the surrounding layout alive. See [persistent navigation](docs/NAVIGATION.md).

## Optional scroll scenes

See [Lenis + GSAP scroll scenes](docs/SCROLL.md) for the self-hosted client runtime and its native-build asset staging. The default SSR remains script-free.

## Hybrid rendering

The optional public rendering gateway uses Zig for monotonic cache policy,
libmicrohttpd for HTTP framing and libcurl for origin requests. It supports
manifest-selected SSR, build-time SSG, bounded single-flight ISR, dedicated
partial HTML and split streaming SSR. See [hybrid rendering](docs/HYBRID.md)
for deployment, limits and testing. Ordinary Noqeri SSR remains independent.

## Scurry HTTP & middleware micro-framework (`scurry/`)

`scurry/` sits alongside Tern as an MIT-licensed Express 5-ergonomic native HTTP/1.1 & middleware micro-framework compiled with Noqeri LLVM AOT (`-O3 --thinlto`, C11 portability fallback) + C11 epoll/keep-alive, Rust `#![no_std]` SWAR/security/rate-limiter, and Zig monotonic deadline interop. See [Scurry](scurry/README.md).

## Package format

The package is a canonical `.ndl` Nodule described by `package.noqeri`,
`project.nqon` and `nodules.toml`. Dependencies are declared in `project.nqon`
and consumed in source with `import package "namespace/name"`; exact versions
are resolved by the lockfile. `noqeri pkg pack .` produces the distributable
archive and `noqeri pkg publish` sends it to the Nodules registry.

## License and attribution

Tern is dual-licensed under MIT and Apache License 2.0. Made by Noethric Labs;
creator: Nasong'o Emmanuel.
