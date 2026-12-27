# Stele integration

The dependency should point from Stele to Lodestone. A host supplies bytes,
window events and policy. It receives frames, links and form intents. The
parent application keeps HTTP, redirects, credentials, cookies, back/forward,
downloads and the decision to load a different document.

## Page font selection

The default constructors use Protolith bitmap fonts, including on X11.
For a user-selected X11 core font, create a `fonts::Server` on the host
connection with a byte budget, then call `PageFonts::bind_x11` before
layout. Pass the set by value to `Document::open_with_fonts` (after the
loader) or `Document::file_with_fonts`. See the [viewer](../examples/viewer.rs).

Bind each exact family, effective size in 1/64 px after zoom, weight
(normal or bold) and slant (regular or italic). Use trusted host names
only. Unbound sizes and styles use built-ins. Check the returned
`Metrics.source` for fallback when a server request fails.

Layout, hit testing and paint share the resolved face. The document keeps
its snapshot after the connection closes, so repaint needs no X11 font
queries. Count `PageFonts::storage_bytes()` separately from the render
cache budget. Open a new document to change the bindings.

## A minimal host

```rust
use lodestone::{Asset, Document, Kind, View, Viewport};

let mut page = Document::open(
    r#"<link rel="stylesheet" href="reader.css"><h1>Log</h1>"#,
    "https://example.test/a/index.html",
    Viewport::new(640, 400),
    |kind: Kind, url: &str| match (kind, url) {
        (Kind::Stylesheet, "https://example.test/a/reader.css") =>
            Some(Asset::new(url, "h1 { color: navy }")),
        _ => None,
    },
)?;
page.cache_budget(512 * 1024);
let mut view = View::new(page)?;
view.draw()?;
assert_eq!(view.canvas().width(), 640);
# Ok::<(), lodestone::Error>(())
```

1. **Own the host policy.** Pass the final document URL including its
   scheme and a loader. The callback may borrow a Stele resource cache.
   Supply the final stylesheet URL after redirects. Validate the origin
   before every request and redirect. CSS imports and intrinsic images
   can run synchronously during open, resize or reflow. Avoid unbounded
   work in that callback. Map missing resources to None. The default offline
   loader only accepts inline data. The directory loader canonicalizes
   paths beneath a trusted root. Do not use it for a writable adversarial tree.
2. **Map first.** Put up status and editable chrome before parsing. Wait for
   the host's actual content size and pass just those dimensions. Keep the
   host's chrome and accelerators first in the input order. Reserve one
   navigation slot until commit or failure. The core cannot be re-entered
   from a loader, image decoder, paint predicate or event observer.
3. **Make text visible.** Draw the first styled viewport. Use the image
   request queue on the document, move the URL and ticket into network
   work, then return the ticket and an asset or None to the document owner.
   Each request is consumed once. Drop outstanding work on navigation.
   A size change can force layout. Refit the scrollbars as content grows.
   Keep the requested zoom and offset together with each viewport.
4. **Keep the host responsive.** Forward content-relative Protolith events
   to the view. Re-exported `lodestone::protolith` supplies the identical type
   definitions. Align Stele's git URL and revision with Cargo.toml. Different
   revisions have distinct Rust window, frame and event types.
   For a long repaint call `view.document_mut().paint_while` with a fast
   nonblocking input poll. Save the event, return false and process it
   once C returns. An interrupted frame keeps the old canvas visible.
   After completion call `view.compose()`, stage `view.damage()` against
   `view.canvas().frame()` and publish one Protolith Pending. Use a full
   stage on first presentation, window recreation, resize or a failed
   transfer. The [X11 example](../examples/viewer.rs) is the working loop.
   The framebuffer host can consume the same committed Protolith Frame.
5. **Dispatch actions.** Follow supplies the document href. Resolve it
   against the effective base before applying navigation policy. Same-page
   fragments are handled internally. Submit carries the form action,
   POST flag and encoded fields. Resolve empty actions to the current URL.
   Attach the encoded query for GET or supply the bytes as an
   application/x-www-form-urlencoded body for POST. Handle invalid forms and
   unsupported encodings in the host. Never print password data. The core
   supports simple static controls. File uploads, rich text, script-driven
   widgets and arbitrary multipart submission are outside this interface.
6. **Keep Back useful.** Stele can retain cacheable HTML, CSS and encoded
   images plus an optional preview, zoom and anchor. Release the live
   document before opening the next one. Preserve no-store and revalidation
   rules. Cookies and credentials never enter profile events. Under pressure
   evict previews and distant rows before the current page's assets.
   Call `sample_memory()` during idle or use `cache_budget(0)` to trim.
   The screen canvas, RGB workspace, decoded images, fonts, tabs and server
   pixmap have independent costs. The row budget only covers retained bands.

## ABI rules

The Rust owner holds a stable, boxed loader context until C destroys the DOM.
Resource buffers stay valid through the next fetch callback. Decoded images
are converted from straight RGBA to premultiplied BGRA. Encoded SVG has zero
dimensions, with bounds enforced inside the software renderer. Keep this
distinction if Stele later supplies its own decoded image cache.
The C callback may not retain memory from a subsequent response.

A document lease serializes global CSS and painter state. Raw widget and DOM
addresses stay private. Box pointers can change after every relayout, and
control geometry is read again after paint. Widgets own edit/drag state and
write values into the live DOM for form collection. The CSS painter provides
their bounds. Rust routes input and draws through Protolith. C contains no X11
window, raw display connection, Rust vendor patch or network client.

## Work still in the host

Use per-navigation ids for host fetch, first visible text, image settlement,
history and publication. Preserve the [counter interface](../tools/PROFILING.md)
for a later profile window. Long parsing, synchronous CSS and layout work can
still block the caller. If the address bar must respond during these phases,
keep engine work on a dedicated document thread or guest process and send
only owned data back. Keep the browser's network policy and UI thread outside
the C callbacks. Stele can run one document worker per process when it needs
parallel page lifetimes.
