# Tern for Noqeri

Tern is Noqeri's native web application layer, inspired by Axum's explicit
router and request/response model. It is designed for the native toolchain:
Noqeri source in, one native executable out, with no Node.js, npm or browser
JavaScript required for the server-rendered path.

## Current API

`src/tern.noqeri` provides:

- caller-owned bounded route storage and exact method/path matching;
- typed `Request`, `Response`, `Server`, `ServerConfig` and `LayerPolicy`
  records;
- native HTTP listen/accept/respond bridges;
- HTML, JSON, text and redirect responses;
- security-first middleware policy validation;
- SEO, AEO and GEO metadata helpers, including Article JSON-LD;
- a CSS-only motion profile with strong ease-out, stagger support,
  `scroll-behavior: smooth` and `prefers-reduced-motion` handling.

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

The current native HTTP ABI is intentionally small. Handler function values,
async executors, HTTP/2 and middleware callback composition need compiler/runtime
support beyond the existing bootstrap ABI; Tern keeps those future surfaces
explicit rather than shipping a non-working imitation.

## Native websites

For a complete no-JavaScript website, use Tern's primitives with Noqeri's
native web compiler (`noqeri-web build`, `serve-app`, or `compile`). The browser
receives ordinary HTML/CSS. Motion is progressive enhancement and never hides
content when motion is disabled.

## Package format

The package is a canonical `.ndl` Nodule described by `package.noqeri` and
`nodules.toml`. `noqeri pkg pack .` should produce the distributable archive;
`noqeri pkg publish` sends it to the Nodules registry.
