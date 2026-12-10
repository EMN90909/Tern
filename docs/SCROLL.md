# Optional Lenis + GSAP scroll scenes

Tern can now mount an optional browser scroll scene, without changing native
SSR or requiring Node.js/npm. Run `python3 motion/vendor.py public/tern-scroll`
at build time. The script stages GSAP 3.15.0, ScrollTrigger and Lenis 1.3.30
from exact npm package versions, verifies SHA-512 archive integrity, and copies
the local runtime and Lenis CSS. Serve these files on the same origin.

Load the CSS, then import `mountScrollScene` from `/tern-scroll/scroll.mjs`.
Pass a connected root and a callback receiving `{gsap, ScrollTrigger, lenis, root}`.
Return any scene-specific cleanup from the callback. The mount function itself
returns a synchronous disposer; call it before removing the root or on route
changes. It coordinates Lenis with the GSAP ticker, scopes animations to the
root, respects changes in reduced-motion preferences, and retains native
scrolling on failure. No scroll interception is necessary for touch devices.
Keep semantic content visible before enhancement. The optional dependencies
retain their own licenses; they are not relicensed by Tern.
