# Lodestone

Lodestone turns static HTML, CSS and images into a scrollable, interactive
Protolith canvas. It is a Rust library with the 486 experiment's C parser,
cascade, layout and software painter inside. Stele supplies the browser around
it. Document layout, image handling and controls also work with no display.

[Run it](#run-it) · [Embed it](#embed-it) · [Stele host contract](docs/stele.md) · [Source map](docs/baseline.md) · [Profiling](tools/PROFILING.md)

[![Native and i486](https://github.com/tuckermclean/lodestone/actions/workflows/check.yml/badge.svg)](https://github.com/tuckermclean/lodestone/actions/workflows/check.yml)

## Run it

On Linux install stable Rust, a C11 compiler supporting GNU extensions, binutils,
Git and Python 3 for profiling. The first Cargo build downloads the locked
Rust dependencies and compiles the checked-in C sources. It needs neither the
original repositories nor a generated experiment directory.

```sh
cargo build --locked --examples
target/debug/examples/render > demo.ppm
target/debug/examples/viewer examples/demo.html
LODESTONE_X11_FONT=fixed target/debug/examples/viewer examples/demo.html
```

The local X11 viewer accepts a file path. Try the wheel, Shift+wheel, Ctrl+wheel,
Page Up/Down, Tab, a checkbox and the submit button. The host logs a form's
destination and byte count without sending the data. The renderer writes an
800×600 PPM to stdout. Diagnostics go to stderr.

Protolith supplies the built-in sans, serif and monospace page fonts.
The optional viewer setting above selects an X11 font for regular 16 px
sans text. See [page font selection](docs/stele.md#page-font-selection).

![An offline field notebook rendered by the library](docs/demo.png)

## Embed it

```rust
use lodestone::{Document, View, Viewport};

let page = Document::html(
    "<style>main { color: navy }</style><main>Hello from Stele</main>",
    Viewport::new(800, 600),
)?;
let mut view = View::new(page)?;
view.finish_loading()?;
let canvas = view.draw()?;
assert_eq!(canvas.width(), 800);
# Ok::<(), lodestone::Error>(())
```

Use `Document::html` for inline assets, `Document::file` for a local page
with a directory loader, and `Document::open` for a host callback. The
[local host](examples/viewer.rs) shows event handling, interruptible paint,
first presentation before image completion, and staged X11 updates.
The [headless example](examples/render.rs) uses the same control composition.
`Document` alone gives layout, hit testing and the CSS canvas. Use `View`
to include native controls.

* HTML parsing via Lexbor, embedded and linked CSS, layout and reflow,
  links, fragments, hover, horizontal and vertical scrolling, zoom from
  50% through 200%, static SVG, PNG, JPEG, GIF and WebP.
* Text and password fields, toggles, submit buttons, option lists and
  overflow sliders use upstream Protolith. A link or a form results in
  an action returned to the embedding host. No automatic form submission.
* The engine retains a live layout, can yield between paint operations and
  reuses scroll bands. Host applications can drain deferred images one at
  a time, hand off tickets, trim caches and visit damaged rectangles.
* The C core still has process globals. **One live document per process**
  is enforced. Drop the view before opening a replacement. Use process
  isolation for simultaneous live documents.

This is a static reader. JavaScript, Web APIs, a network stack, navigation
history, browser chrome and cookie storage are outside the library.
Use trusted fixtures or an isolated rendering process. The original native
code and software codecs have finite input budgets, partial CSS support,
bitmap fonts and first-frame presentation. They have not been audited as
a sandbox for arbitrary hostile sites. The host is responsible for
origin checks, redirects, credentials, transport and request limits.

## Verify

```sh
cargo fmt --check
cargo test --locked --all-targets
xvfb-run -a -s '-screen 0 800x600x16' cargo test --locked --test widgets -- --ignored
python3 tools/profile.py --check target/debug/examples/viewer
python3 tools/profile.py --detail -- target/debug/examples/render > trial.jsonl
```

[CI](.github/workflows/check.yml) builds both examples for Linux and for
static i486 musl, runs X11 under Xvfb and compares the entire native and
486 guest PPMs. [Build and test on a 486](docs/i486.md) describes the
toolchain, CPU model and limits of this check. [Regression tests](tests/)
cover widget events, URL-encoded forms, resizing, boxes, resource policy,
SVG, cancellation and memory-pressure behavior.

GPL-3.0-or-later. See [LICENSE](LICENSE), [upstream notices](THIRD-PARTY-LICENSES.md),
[Lexbor](core/lexbor/LICENSE), [font notices](licenses/) and
[the extraction record](docs/baseline.md).
