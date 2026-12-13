# Navigation performance contract

Dedicated fragment URLs use the browser HTTP cache according to the origin's response headers. Same-URL negotiated fragments bypass it. Only explicitly public, fresh responses enter the bounded in-memory cache; Age and Date reduce their remaining freshness. Private or personalized fragments must always use private, no-store at the origin, and public dedicated URLs must never vary by session. Invalidation forces subsequent network reloads for the current document rather than trusting stale browser entries.

Opt in to preserving an unchanged top-level component using data-tern-preserve="unique-id". Both old and new markup must match exactly and keys must be unique. This preserves DOM identity, not arbitrary client state across changed server markup. Do not mark authorization-sensitive content or use it as an authorization boundary.

Lenis smooth scrolling is opt-in with data-tern-smooth-scroll. Its animation loop stops while hidden and is disposed on pagehide. Standard CSS and native scrolling remain the default.
