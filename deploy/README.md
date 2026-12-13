# Production transport

The public-only gateway now retains a bounded pool of 16 idle libcurl handles; each request exclusively leases a handle and resets its per-request options. libcurl can reuse connections when the origin supports persistent HTTP. Existing origin allowlist, response validation, deadlines and credential rejection are unchanged.

Deploy Caddy using deploy/Caddyfile, with TERN_DOMAIN set to a hostname with valid DNS, TERN_PORT pointing to the loopback Tern gateway, and TCP 80/443 plus UDP 443 exposed. Caddy terminates TLS and negotiates HTTP/1.1, HTTP/2 and HTTP/3. This is an edge configuration, not a native QUIC implementation. Do not route authenticated endpoints through this public-only listener. Validate the configuration and verify negotiated protocols against a running TLS deployment before claiming production HTTP/3 support.

The existing gateway is still blocking per downstream request. Pooling is not asynchronous I/O or Rill integration.
