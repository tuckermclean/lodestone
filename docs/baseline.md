# Source and decision record

The measured experiment is preserved at [i486-experimental-baseline](https://github.com/tuckermclean/weststar-sdl-browser/tree/i486-experimental-baseline/experiments/i486)
(commit `98b3eb13dcd7d11615818d81418cbe9c6a4543a7`). Follow DECISIONS.md, HANDOFF.md, INTEGRATION.md there for the wider history and original guest regime. This repository
starts a new baseline with Rust in charge of presentation.

## Source map

| Path | Derivation | Responsibility |
|---|---|---|
| core/core, DOM, HTML, XML, forms and CSS support | Weststar W07e and M09 compact sources | String/collection support, offline HTML and form semantics |
| core/lexbor | [Lexbor](https://github.com/lexbor/lexbor/tree/a3ef34984689fe514716ccc561234a5a8266db4d) | HTML parser, DOM support and POSIX port. Apache-2.0 and NOTICE in tree |
| core/engine.c, images.inc | M25 source, M27 tuning and M28 incremental edits through M42 | Live document, view, cache, interaction, anchors, pending images, band cancellation and damage |
| core/css-generated.c, layout-generated.c, css_media.c | M11 compact cascade, M23 base and M27 reading sequence | Assembly output is now normal editable C. Incremental restyle disabled locally as in the experiment, without setting the caller's environment |
| core/paint-profile.c, gfx | M04b surfaces, M23 base, M27/M35 through M42 | CSS and SVG software paint, edge policy, clipping and damage. Protolith supplies widget presentation. The view bridge also walks inline atomic boxes |
| core/text-fast.c, src/fonts.rs | W04b, T01, M13a2, M35, Protolith #30 | Lodestone maps CSS and zoom to Protolith metrics and glyph masks. See licenses/ |
| core/svg-static.c, fallbacks.c | M21 and M25 | Static SVG and explicit boundaries for excluded browser capabilities |
| src/img and src/url.rs | Stele snapshot `b6c7f8bbe3553d831e42b978259e194244d9fa2a` | Static image decoding and relative URLs. Keep the Stele copyright and license |
| src/ffi.rs, lib.rs, resources.rs, ui.rs | New host boundary | Loader, lease, staged canvas, input, widgets and navigation events |
| tools/profile.py and tools/evidence | M43 profiler and public guest control | Versioned event adapter and read-only reference data |

The upstream engine headers retain their original licensing notices. The
top-level third-party inventory covers the larger upstream browser and
includes optional components outside this build. See the build script for
the compilation boundary. There is no vendored Protolith checkout.

## Why the code works this way

* Building a fresh document for each strip made scrolling expensive. Keep
  the DOM, styles and layout alive across paints. Rust owns the fetch context
  and bands. The old CD shell, patched platform crate and package scripts
  are absent from the build.
* Whole-scene zoom forced slow glyph transforms. Reflow at the new reading
  scale and scale absolute lengths, bitmap glyphs, viewport queries and
  intrinsic images consistently. Keep document anchors through reflow.
* Text can appear before fixed-size images. The ticket interface lets the
  browser overlap transfers, cancel navigation and retire failed assets.
  A change in intrinsic size may rebuild layout. Preserve the old complete
  canvas through interruptions. Present only committed spans.
* Full redraws hid stale pixels but were expensive. Exercise old and new
  hover/focus extents, clipping, scroll position, late pictures and memory
  pressure against a full redraw. The staging revision allows Protolith to
  publish after host input polling.
* Keep CSS tests generic. The earlier Acid2 and Zen Garden changes fixed
  selectors, hit testing, geometry, shadows and gradients. Avoid URL or
  fixture-specific behavior. Editing page content invalidates comparisons.

## Repeating work

The 32 MiB experimental guest booted with swap disabled. A 16 MiB guest
reset before the shell. Those trials describe a different executable. The
new library has a fresh C/Rust boundary and different widgets, allocators
and backing stores. Measure it separately. First check native/Xvfb tests
and i486 QEMU pixel comparisons. Then repeat the 86Box DX2-66 800×600
RGB565 regime in a Stele host, matching the content viewport, replay,
initial scroll and zoom. Include the four Page Downs and Back. Keep input
markers separate from renderer timers and record guest peak memory. Timing
results in the old browser do not transfer automatically.
