static TEST: std::sync::Mutex<()> = std::sync::Mutex::new(());
use lodestone::{Asset, Document, Error, Kind, Paint, Viewport};
#[test]
fn session() {
    let _guard = TEST.lock().unwrap_or_else(|e| e.into_inner());
    let size = Viewport::new(320, 200);
    let html=br##"<!doctype html><style>body{margin:0} main{background:#123456;width:620px;height:900px} a{display:block;width:120px;height:45px;background:red}</style><main><a href="next.html">Next</a></main><p id="last">end</p>"##;
    let mut doc = Document::html(html, size).unwrap();
    assert!(matches!(Document::html(html, size), Err(Error::Busy)));
    assert_eq!(doc.paint().unwrap().get(200, 100), Some(0x123456));
    assert_eq!(doc.hit(12, 12).as_deref(), Some("next.html"));
    assert!(doc.extent().0 >= 620);
    assert!(doc.extent().1 >= 900);
    doc.scroll_to(30, 540);
    assert_eq!(doc.paint_while(|| false).unwrap(), Paint::Interrupted);
    doc.paint().unwrap();
    assert_eq!(doc.offset(), (30, 540));
    doc.scroll_to(0, 0);
    doc.paint().unwrap();
    assert!(doc.fragment("last"));
    doc.zoom(125).unwrap();
    doc.resize(Viewport::new(480, 300)).unwrap();
    assert!(doc.zoom(300).is_err());
    drop(doc);
    let mut requests = Vec::new();
    {
        let mut doc=Document::open(r#"<link rel="stylesheet" href="a.css"><body><img src="test.svg" width=32 height=32>"#,"https://host/path/doc",size,|k:Kind,url:&str|{
    requests.push(url.to_string());
    Some(Asset::new(url,if k==Kind::Stylesheet {"body {background: #abcdef}"}else{"<svg width='32' height='32' xmlns='http://www.w3.org/2000/svg'><rect width='32' height='32' fill='red'/></svg>"}))
}).unwrap();
        assert_eq!(doc.render().unwrap().get(140, 115), Some(0xabcdef));
        assert_eq!(doc.canvas().get(16, 16), Some(0xff0000));
    }
    assert_eq!(
        requests,
        vec!["https://host/path/a.css", "https://host/path/test.svg"]
    );
}
#[test]
fn controls_and_bars() {
    let _guard = TEST.lock().unwrap_or_else(|e| e.into_inner());
    let d=Document::html(r#"<style>body{margin:0} input{width:140px;height:26px} button{width:80px;height:26px}</style><form action='/search'><input name='q' value='bird'><p><input type='checkbox' name='check' value='yes'></p><p><button type='submit'>Send</button></p></form><div style="height:920px;width:720px">Long</div>"#,Viewport::new(320,200)).unwrap();
    let mut ui = lodestone::View::new(d).unwrap();
    ui.draw().unwrap();
    let rects: Vec<_> = ui.control_rects().collect();
    assert_eq!(rects.len(), 3, "{rects:?}");
    assert!(ui.scrollbar(true).is_some() && ui.scrollbar(false).is_some());
    ui.resize(900, 1200).unwrap();
    ui.draw().unwrap();
    assert!(ui.scrollbar(true).is_none() && ui.scrollbar(false).is_none());
}

#[test]
fn controls_radio_and_choice() {
    let _guard = TEST.lock().unwrap_or_else(|e| e.into_inner());
    let d=Document::html("<form><input type=radio name=a value=1 checked><input type=radio name=a value=2><p><select name='mode' size='2'><option>Small</option><option selected>Large</option></select></p></form>",Viewport::new(400,300)).unwrap();
    let mut ui = lodestone::View::new(d).unwrap();
    ui.draw().unwrap();
    let rects: Vec<_> = ui.control_rects().collect();
    assert_eq!(rects.len(), 3, "{rects:?}");
}

#[test]
fn local_policy_and_async_images() {
    use lodestone::{Directory, Loader, Memory};
    use std::{fs, path::Path};
    let _guard = TEST.lock().unwrap_or_else(|e| e.into_inner());
    assert_eq!(
        Memory {
            total_kib: 32 * 1024,
            available_kib: 3872
        }
        .cache_bytes(),
        0
    );
    assert!(
        Memory {
            total_kib: 32 * 1024,
            available_kib: 8704
        }
        .cache_bytes()
            <= 32 * 1024 * 1024 / 24
    );
    let mut policy = Directory::new("examples").unwrap();
    assert!(policy
        .load(Kind::Image, "https://example.org/pict.png")
        .is_none());
    let outside = Path::new("Cargo.toml").canonicalize().unwrap();
    let encoded = format!("file://{}", outside.display());
    assert!(policy.load(Kind::Stylesheet, &encoded).is_none());
    let v = Viewport::new(320, 240);
    assert!(Document::html("hi", Viewport::new(u32::MAX, 2)).is_err());
    let mut d = Document::open(
        "<body><img width=60 height=25 src='sun.svg'><p>Hello</p>",
        "https://host.test/dir/a",
        v,
        lodestone::Offline,
    )
    .unwrap();
    d.paint().unwrap();
    let before = d.canvas().pixels().to_vec();
    let req = d.next_image().expect("visible image gets a ticket");
    assert_eq!(req.url, "https://host.test/dir/sun.svg");
    assert!(d.next_image().is_none());
    let a = Asset::new(&req.url, fs::read("examples/coast.svg").unwrap());
    d.finish_image(req, Some(a)).unwrap();
    d.paint().unwrap();
    assert_ne!(before, d.canvas().pixels());
    let settled = d.canvas().pixels().to_vec();
    d.invalidate();
    assert_eq!(d.paint().unwrap().pixels(), settled);
    assert!(d.next_image().is_none());
    drop(d);
    let mut doc = Document::file("examples/demo.html", Viewport::new(800, 600)).unwrap();
    assert!(doc
        .render()
        .unwrap()
        .pixels()
        .iter()
        .any(|p| *p == 0xb3d6d4));
}

#[test]
fn interrupted_frames_commit_only_when_complete() {
    let _guard = TEST.lock().unwrap_or_else(|e| e.into_inner());
    let mut d=Document::html("<!doctype html><style>body{margin:0}div{height:380px;background:red}main{height:700px;background:blue}</style><div>Hello</div><main>Other</main>",Viewport::new(280,280)).unwrap();
    let before = d.paint().unwrap().pixels().to_vec();
    d.scroll_to(0, 380);
    assert_eq!(d.offset().1, 380);
    assert_eq!(d.paint_while(|| false).unwrap(), Paint::Interrupted);
    assert_eq!(before, d.canvas().pixels());
    let settled = d.paint().unwrap().pixels().to_vec();
    assert_ne!(before, settled);
    d.invalidate();
    assert_eq!(settled, d.paint().unwrap().pixels());
    d.cache_budget(0);
    d.scroll_to(0, 0);
    assert_eq!(before, d.paint().unwrap().pixels());
    assert_eq!(d.cache_budget(0), 0);
}
