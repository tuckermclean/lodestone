#![doc = include_str!("../README.md")]
#![doc = include_str!("../docs/stele.md")]
//! A single, non-reentrant static Web document. The host owns navigation.
//! All viewport coordinates are device pixels relative to the content origin.
mod budget;
pub use budget::Memory;
mod ffi;
pub mod fonts;
pub use fonts::PageFonts;
pub mod img;
mod resources;
mod ui;
mod url;
use ffi::{Ptr, Span};
pub use protolith;
use protolith::{canvas::Canvas, Rect};
use resources::Resources;
pub use resources::{Asset, Directory, Kind, Loader, Offline};
use std::{
    ffi::{CStr, CString},
    io,
    marker::PhantomData,
    path::Path,
    ptr,
    rc::Rc,
    sync::atomic::{AtomicBool, Ordering},
};
pub use ui::{Action, Submission, View};
pub use url::{Url, UrlParts};

static LIVE: AtomicBool = AtomicBool::new(false);

#[derive(Debug)]
pub enum Error {
    Busy,
    InvalidViewport,
    InvalidDocument,
    Layout,
    Paint,
    Io(io::Error),
}
impl From<io::Error> for Error {
    fn from(e: io::Error) -> Self {
        Self::Io(e)
    }
}
impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Io(e) => e.fmt(f),
            Self::Busy => f.write_str("the C core already has a live document"),
            Self::InvalidViewport => f.write_str("viewport or zoom outside engine bounds"),
            Self::InvalidDocument => {
                f.write_str("document exceeds input limits or failed to parse")
            }
            Self::Layout => f.write_str("layout failed"),
            Self::Paint => f.write_str("paint failed"),
        }
    }
}
impl std::error::Error for Error {}
pub type Result<T> = std::result::Result<T, Error>;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Viewport {
    pub width: u32,
    pub height: u32,
    pub zoom: u16,
}
impl Viewport {
    pub fn new(width: u32, height: u32) -> Self {
        Self {
            width,
            height,
            zoom: 100,
        }
    }
    fn validate(self) -> Result<()> {
        if !(1..=32767).contains(&self.width)
            || !(1..=4096).contains(&self.height)
            || self.width * self.height > 3840 * 2160
            || !(50..=200).contains(&self.zoom)
        {
            return Err(Error::InvalidViewport);
        }
        Ok(())
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Paint {
    Complete,
    Interrupted,
}

/// A deferred image key. The host can return bytes later on the document thread.
#[derive(Debug)]
pub struct ImageRequest {
    ticket: u64,
    pub url: String,
}

struct Lease {
    _fonts: Option<fonts::ActiveFonts>,
}
impl Drop for Lease {
    fn drop(&mut self) {
        drop(self._fonts.take());
        LIVE.store(false, Ordering::Release)
    }
}

/// Single live document. Never move to another thread or retain DOM handles.
/// The C engine owns the parsed document. Rust keeps the loader at a stable address.
pub struct Document<'a> {
    raw: Ptr,
    resources: Box<Resources<'a>>,
    view: Viewport,
    rgb: Vec<u8>,
    rows: Vec<u8>,
    spans: Vec<Span>,
    canvas: Canvas,
    x: i32,
    y: i32,
    damage: i32,
    // The working RGB backing can be newer than the committed canvas after a cancellation.
    raster_y: i32,
    last_offset: Option<(i32, i32)>,
    _thread: PhantomData<Rc<()>>,
    _lease: Lease,
}
impl Drop for Document<'_> {
    fn drop(&mut self) {
        unsafe { ffi::m13_close(self.raw) }
    }
}
impl Document<'static> {
    /// Render HTML with only embedded resources. No ambient network or file access.
    pub fn html(html: impl AsRef<[u8]>, view: Viewport) -> Result<Self> {
        Self::open(html, "file:///index.html", view, Offline)
    }
    /// Local styles and images are confined to the file's canonical parent.
    pub fn file(path: impl AsRef<Path>, view: Viewport) -> Result<Self> {
        Self::file_with_fonts(path, view, PageFonts::default())
    }

    /// Load a file using an explicit, already resolved font set.
    pub fn file_with_fonts(
        path: impl AsRef<Path>,
        view: Viewport,
        fonts: PageFonts,
    ) -> Result<Self> {
        let path = path.as_ref().canonicalize()?;
        let loader = Directory::new(path.parent().ok_or(Error::InvalidDocument)?)?;
        let mut url = String::from("file://");
        for byte in path.to_str().ok_or(Error::InvalidDocument)?.bytes() {
            if byte.is_ascii_alphanumeric() || b"/-._~".contains(&byte) {
                url.push(byte as char)
            } else {
                url.push_str(&format!("%{byte:02X}"))
            }
        }
        Self::open_with_fonts(resources::read(&path, 8 << 20)?, &url, view, loader, fonts)
    }
}
impl<'a> Document<'a> {
    /// Parse and lay out a static document. Resource callbacks are synchronous.
    pub fn open(
        html: impl AsRef<[u8]>,
        base: &str,
        view: Viewport,
        loader: impl Loader + 'a,
    ) -> Result<Self> {
        Self::open_with_fonts(html, base, view, loader, PageFonts::default())
    }
    /// Select font data before creating any DOM, layout, row or scroll cache.
    pub fn open_with_fonts(
        html: impl AsRef<[u8]>,
        base: &str,
        view: Viewport,
        loader: impl Loader + 'a,
        fonts: PageFonts,
    ) -> Result<Self> {
        view.validate()?;
        let base_c = CString::new(base).map_err(|_| Error::InvalidDocument)?;
        let html = html.as_ref();
        if html.len() > budget::config_kib("M20_DOC_BUDGET_KIB", 4096).clamp(1, 8192) * 1024 {
            return Err(Error::InvalidDocument);
        }
        let mut resources = Box::new(Resources::new(base, loader));
        LIVE.compare_exchange(false, true, Ordering::Acquire, Ordering::Relaxed)
            .map_err(|_| Error::Busy)?;
        let lease = Lease {
            _fonts: Some(fonts::ActiveFonts::install(fonts)),
        };
        // C copies the source and base during open. Only the boxed fetch context escapes.
        let raw = unsafe {
            ffi::m32_open(
                html.as_ptr(),
                html.len(),
                view.width as i32,
                view.height as i32,
                base_c.as_ptr(),
                resources::fetch,
                (&mut *resources as *mut Resources).cast(),
                std::env::var_os("M25_EAGER_IMAGES").is_none().into(),
                view.zoom.into(),
                1,
            )
        };
        if raw.is_null() {
            return Err(Error::InvalidDocument);
        }
        let mut doc = Self {
            raw,
            resources,
            view,
            rgb: vec![255; (view.width * view.height * 3) as usize],
            rows: vec![1; view.height as usize],
            spans: vec![Span::default(); view.height as usize],
            canvas: Canvas::new(view.width, view.height),
            x: 0,
            y: 0,
            damage: -1,
            raster_y: -1,
            last_offset: None,
            _thread: PhantomData,
            _lease: lease,
        };
        doc.sample_memory();
        Ok(doc)
    }
    pub fn viewport(&self) -> Viewport {
        self.view
    }
    pub fn base(&self) -> &str {
        self.resources.base.as_str()
    }
    pub fn extent(&self) -> (i32, i32) {
        unsafe { (ffi::m32_width(self.raw), ffi::m13_height(self.raw)) }
    }
    pub fn scroll_limit(&self) -> (i32, i32) {
        let (w, h) = self.extent();
        (
            (w - self.view.width as i32).max(0),
            (h - self.view.height as i32).max(0),
        )
    }
    pub fn offset(&self) -> (i32, i32) {
        (self.x, self.y)
    }
    pub fn scroll_to(&mut self, x: i32, y: i32) {
        self.x = unsafe { ffi::m32_pan(self.raw, x) };
        self.y = y.clamp(0, self.scroll_limit().1);
    }
    pub fn scroll_by(&mut self, dx: i32, dy: i32) {
        self.scroll_to(self.x.saturating_add(dx), self.y.saturating_add(dy))
    }
    pub fn scroll_at(&mut self, x: i32, y: i32, dx: i32, dy: i32) {
        if unsafe { ffi::m32_scroll_block(self.raw, self.y, x, y, dx, dy) } == 0 {
            self.scroll_by(dx, dy)
        }
    }
    pub fn resize(&mut self, view: Viewport) -> Result<()> {
        view.validate()?;
        if view == self.view {
            return Ok(());
        }
        if unsafe {
            ffi::m32_resize(
                self.raw,
                view.width as i32,
                view.height as i32,
                view.zoom.into(),
                &mut self.y,
            )
        } == 0
        {
            return Err(Error::Layout);
        }
        self.view = view;
        self.scroll_to(self.x, self.y);
        self.rgb
            .resize((view.width * view.height * 3) as usize, 255);
        self.rows.resize(view.height as usize, 1);
        self.spans.resize(view.height as usize, Span::default());
        self.canvas = Canvas::new(view.width, view.height);
        self.last_offset = None;
        self.invalidate();
        Ok(())
    }
    pub fn zoom(&mut self, percent: u16) -> Result<()> {
        self.resize(Viewport {
            zoom: percent,
            ..self.view
        })
    }
    /// Re-read system headroom at idle or after a host memory-pressure notification.
    pub fn sample_memory(&mut self) -> usize {
        let bytes = Memory::system().map_or(0, Memory::cache_bytes);
        self.cache_budget(bytes)
    }
    /// Returns the cache occupancy after immediate eviction to the new limit.
    pub fn cache_budget(&mut self, bytes: usize) -> usize {
        unsafe { ffi::m33_cache_budget(self.raw, bytes.min(8 << 20), self.y) }
    }
    pub fn fast_edges(&mut self, on: bool) {
        unsafe { ffi::m41_set_fast_paint(self.raw, on.into()) };
        self.invalidate()
    }
    pub fn invalidate(&mut self) {
        self.damage = -1;
        self.raster_y = -1;
    }
    pub fn hover(&mut self, x: i32, y: i32) -> bool {
        unsafe { ffi::m37_hover(self.raw, self.y, x, y) > 0 }
    }
    pub fn hit(&self, x: i32, y: i32) -> Option<String> {
        let mut buf = [0; 4097];
        let n = unsafe { ffi::m13_hit(self.raw, self.y, x, y, buf.as_mut_ptr(), buf.len()) };
        (n > 0).then(|| String::from_utf8_lossy(&buf[..n as usize]).into_owned())
    }
    pub fn fragment(&mut self, id: &str) -> bool {
        let Ok(id) = CString::new(id.trim_start_matches('#')) else {
            return false;
        };
        let pos = unsafe { ffi::m19_fragment(self.raw, id.as_ptr()) };
        if pos < 0 {
            return false;
        }
        self.scroll_to(self.x, pos);
        true
    }
    pub fn next_image(&mut self) -> Option<ImageRequest> {
        let mut href = ptr::null();
        let ticket = unsafe { ffi::m25_next_image(self.raw, &mut href) };
        if ticket == 0 {
            return None;
        }
        let href = unsafe { CStr::from_ptr(href) }.to_string_lossy();
        Some(ImageRequest {
            ticket,
            url: self.resources.base.resolve(&href).0,
        })
    }
    /// Resolve one ticket. A missing or rejected image is still retired.
    pub fn finish_image(&mut self, request: ImageRequest, asset: Option<Asset>) -> Result<()> {
        let value = asset.and_then(|a| self.resources.prepare(Kind::Image, a));
        let change = unsafe {
            ffi::m25_finish_image(
                self.raw,
                request.ticket,
                value.as_ref().map_or(ptr::null(), |r| r),
            )
        };
        self.image_damage(change)
    }
    fn image_damage(&mut self, change: i32) -> Result<()> {
        if change == -2 && unsafe { ffi::m30_relayout_images(self.raw) } == 0 {
            return Err(Error::Layout);
        }
        if change != 0 {
            self.damage |= change.max(-1);
        }
        Ok(())
    }
    /// Convenience pump for local browsing. Stele can use next_image and finish_image instead.
    pub fn load_next_image(&mut self) -> Result<bool> {
        let Some(request) = self.next_image() else {
            return Ok(false);
        };
        let response = self.resources.get(Kind::Image, &request.url);
        let change = unsafe {
            ffi::m25_finish_image(
                self.raw,
                request.ticket,
                response.as_ref().map_or(ptr::null(), |r| r),
            )
        };
        self.image_damage(change)?;
        Ok(true)
    }

    /// Resume a cancelled paint. The host sees only the last complete frame until commit.
    pub fn paint_while(&mut self, mut keep: impl FnMut() -> bool) -> Result<Paint> {
        unsafe extern "C" fn poll<F: FnMut() -> bool>(arg: Ptr) -> i32 {
            std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| (*arg.cast::<F>())()))
                .unwrap_or(false)
                .into()
        }
        fn run<F: FnMut() -> bool>(d: &mut Document, keep: &mut F) -> i32 {
            // Buffers exactly match the validated viewport and outlive this synchronous paint.
            unsafe {
                ffi::m41_paint_pixels(
                    d.raw,
                    d.y,
                    d.raster_y,
                    d.rgb.as_mut_ptr(),
                    d.rgb.len(),
                    std::mem::take(&mut d.damage),
                    poll::<F>,
                    (keep as *mut F).cast(),
                    d.rows.as_mut_ptr(),
                    d.spans.as_mut_ptr(),
                )
            }
        }
        if std::env::var_os("M14_FULL_REDRAW").is_some() {
            self.invalidate()
        }
        self.spans.fill(Span::default());
        let result = run(self, &mut keep);
        // C shifts the backing and dirty mask before its first cancellation check.
        self.raster_y = self.y;
        match result {
            -2 => {
                // Preserve completed rows in RGB. They must all reach the next
                // committed Canvas even if they compare clean on resumption.
                self.last_offset = None;
                return Ok(Paint::Interrupted);
            }
            y if y < 0 => {
                self.invalidate();
                return Err(Error::Paint);
            }
            y => self.y = y,
        }
        self.raster_y = self.y;
        let shifted = self.last_offset != Some(self.offset());
        self.last_offset = Some(self.offset());
        let w = self.view.width as usize;
        for (i, span) in self.spans.iter_mut().enumerate() {
            if shifted {
                *span = Span {
                    left: 0,
                    right: w as u16,
                    ..Span::default()
                };
            }
            for (start, end) in [(span.left, span.right), (span.far_left, span.far_right)] {
                if end <= start {
                    continue;
                }
                let a = i * w + start as usize;
                let b = i * w + end as usize;
                for (rgb, pixel) in self.rgb[a * 3..b * 3]
                    .chunks_exact(3)
                    .zip(&mut self.canvas.pixels_mut()[a..b])
                {
                    *pixel = u32::from_be_bytes([0, rgb[0], rgb[1], rgb[2]]);
                }
            }
        }
        Ok(Paint::Complete)
    }
    pub fn canvas(&self) -> &Canvas {
        &self.canvas
    }
    pub fn paint(&mut self) -> Result<&Canvas> {
        self.paint_while(|| true)?;
        Ok(&self.canvas)
    }
    pub fn render(&mut self) -> Result<&Canvas> {
        self.paint()?;
        while self.load_next_image()? {
            self.paint()?;
        }
        Ok(self.canvas())
    }
    /// Run a visitor for the changed spans in the last completed paint.
    pub fn damage(&self, mut visit: impl FnMut(Rect)) {
        for (y, row) in self.spans.iter().enumerate() {
            for (a, b) in [(row.left, row.right), (row.far_left, row.far_right)] {
                if b > a {
                    visit(Rect::new(a.into(), y as i32, (b - a).into(), 1));
                }
            }
        }
    }
}
