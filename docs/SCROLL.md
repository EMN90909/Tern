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

## Chapter holds and shared detail views

Use `holdChapter(ScrollTrigger, section, {distance: 0.36})` inside a scroll
scene for a short reversible pin after the content has been read. It consumes
scroll distance, not wall-clock time, and is skipped with reduced motion.

Use `createSharedDetail({root,render})` for fullscreen native-dialog views.
The application supplies the panel markup and returns an image, copy region
and close button. Call `open(trigger, sourceImage, options)` to animate the
image rectangle from the original card to its destination; close reverses
that geometry, restores focus and scroll, and releases Lenis. A small positive
wheel/swipe gesture dismisses the view, except when detail text still needs
to scroll. Escape and the close button are always available. Dispose before
removing a route. No React or additional third-party library is required.
