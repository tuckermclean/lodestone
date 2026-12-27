use lodestone::fonts::{Family, Request, Server, Source};
use lodestone::protolith::x11::Connection;
use lodestone::{Document, Offline, PageFonts, Viewport};

const PAGE: &str = r#"<!doctype html>
<style>body {margin:0;font:16px sans-serif} a {color:#000}</style>
<a href="next">WiWiWiiiiii</a> gyp<br>čćžšđ 123<br>WiWiWiWiWi"#;

fn open(fonts: PageFonts) -> Document<'static> {
    Document::open_with_fonts(
        PAGE,
        "file:///index.html",
        Viewport::new(320, 180),
        Offline,
        fonts,
    )
    .unwrap()
}

fn layout(mut d: Document<'_>) -> (Vec<u32>, Vec<i32>) {
    let px = d.paint().unwrap().pixels().to_vec();
    let hits = (0..200).filter(|&x| d.hit(x, 7).is_some()).collect();
    d.invalidate();
    assert!(d.paint().unwrap().pixels() == px);
    (px, hits)
}

#[test]
#[ignore = "run with xvfb-run and the core 'fixed' font"]
fn x11_snapshot_drives_layout_and_paint() {
    // One document at a time. The second must retain its own server strike
    // after the cache, mutable connection borrow and display are gone.
    let control = layout(open(PageFonts::default()));
    assert!(!control.1.is_empty());
    let request = Request {
        family: Family::Sans,
        size_64: 16 * 64,
        bold: false,
        italic: false,
    };
    let mut fonts = PageFonts::default();
    {
        let mut connection = Connection::open().unwrap();
        let mut server = Server::new(connection.client(), 256 * 1024);
        let metrics = fonts.bind_x11(&mut server, "fixed", request);
        assert_eq!(metrics.source, Source::Server);
        let requests = server.requests();
        assert_eq!(
            metrics.key,
            fonts.bind_x11(&mut server, "fixed", request).key
        );
        assert_eq!(server.requests(), requests);
        server.clear();
        assert_eq!(server.cache_bytes(), 0);
    }
    assert!(fonts.storage_bytes() > 0);
    let mut d = open(fonts);
    let pixels = d.paint().unwrap().pixels().to_vec();
    let hits: Vec<_> = (0..200).filter(|&x| d.hit(x, 7).is_some()).collect();
    assert!(!hits.is_empty());
    assert_ne!(
        hits, control.1,
        "hit regions must follow the server advances"
    );
    assert!(pixels != control.0, "the live font must change page pixels");
    d.zoom(125).unwrap();
    d.paint().unwrap();
    d.zoom(100).unwrap();
    assert!(d.paint().unwrap().pixels() == pixels);
    drop(d);

    // A document may reuse the same style/glyph cache indices. A missing
    // server name must restore the built-in data, even after a live face.
    let mut fallback = PageFonts::default();
    let mut display = Connection::open().unwrap();
    let mut server = Server::new(display.client(), 256 * 1024);
    let m = fallback.bind_x11(&mut server, "__lodestone_missing_face__", request);
    assert!(m.fallback);
    assert_eq!(m.source, Source::Builtin);
    assert!(layout(open(fallback)) == control);
    assert!(layout(open(PageFonts::default())) == control);
}

#[test]
fn builtins_match_the_original_reader() {
    // Captured with the private C strikes before removing both tables.
    // FNV over XRGB words is independent of host endianness and pointer size.
    let mut d = Document::html(include_str!("reading.html"), Viewport::new(512, 280)).unwrap();
    for (zoom, y, anchor, w, h, expected) in [
        (100, 0, 0, 512, 541, 0xb1fd0bab),
        (125, 83, 0, 512, 678, 0x1b374bc5),
        (50, 0, 9, 512, 289, 0x6851d545),
        (200, 64, 0, 792, 1115, 0x736e33c5),
        (100, 0, 33, 512, 541, 0xb1fd0bab),
    ] {
        d.zoom(zoom).unwrap();
        assert_eq!(d.offset(), (0, anchor), "anchor at {zoom}%");
        d.scroll_to(0, y);
        assert_eq!(d.extent(), (w, h), "wrapping at {zoom}%");
        if zoom == 100 {
            assert_eq!(d.hit(17, 15).as_deref(), Some("article.html"))
        }
        let hash = d
            .paint()
            .unwrap()
            .pixels()
            .iter()
            .fold(0x811c9dc5u32, |h, px| (h ^ px).wrapping_mul(16777619));
        assert_eq!(hash, expected, "frame at {zoom}%");
    }
}
