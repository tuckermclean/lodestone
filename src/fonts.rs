//! Protolith supplies the strikes. The host chooses the providers before layout.
//! All matching is local once a document has acquired its font set.
use protolith::font::page::{builtin, Face};
pub use protolith::font::page::{Family, Metrics, Request, Server, Source};
use std::collections::HashMap;
use std::ffi::c_void;

/// Font selection for one document. Default uses Protolith built-ins only.
///
/// Add trusted, exact X11 requests before opening a page. One server face is
/// kept per matching CSS request. Switching sources requires a new layout.
/// Selection never depends on a URL, CSS-provided X font name or DISPLAY.
#[derive(Default)]
pub struct PageFonts {
    faces: HashMap<Request, Face>,
}

impl PageFonts {
    /// Snapshot a font on the host connection. The returned metrics report
    /// whether Protolith used its built-in fallback. An existing binding is
    /// replaced, even on failure. Only explicitly selected CSS requests use X.
    pub fn bind_x11(&mut self, server: &mut Server<'_>, name: &str, request: Request) -> Metrics {
        let face = server.resolve(name, request);
        let metrics = face.metrics();
        self.faces.insert(request, face);
        metrics
    }

    /// Bytes of live glyph storage retained beyond the server lookup cache.
    pub fn storage_bytes(&self) -> usize {
        self.faces.values().map(Face::storage_bytes).sum()
    }
}

// NS_PANGO_SCALE is 1024. The public font API uses 1/64 pixels.
const UNIT: i32 = 16;

/// ABI mirror of PageGlyph in core/text-fast.c. The engine borrows rows
/// from the document's face and never frees or modifies them.
#[repr(C)]
struct PageGlyph {
    rows: *const u8,
    ascent: i32,
    descent: i32,
    advance: i32,
    left: i32,
    top: i32,
    width: i32,
    height: i32,
    stride: i32,
    scale: i32,
    cell: i32,
}

extern "C" {
    fn lode_use_fonts(bank: *mut c_void);
}

pub(crate) struct ActiveFonts {
    // Stable pointer even while Rust moves Document. Only the text adapter
    // can access this box while it holds the engine's exclusive lease.
    _bank: Box<PageFonts>,
}

impl ActiveFonts {
    pub(crate) fn install(fonts: PageFonts) -> Self {
        let mut bank = Box::new(fonts);
        unsafe { lode_use_fonts((&mut *bank as *mut PageFonts).cast()) }
        Self { _bank: bank }
    }
}
impl Drop for ActiveFonts {
    fn drop(&mut self) {
        // Invalidate all C mask borrows before freeing the owned X11 strikes.
        unsafe { lode_use_fonts(std::ptr::null_mut()) }
    }
}

/// One call per glyph-cache miss, including metrics. Caller serializes entry,
/// supplies the installed bank and an aligned out slot, and consumes all
/// masks before releasing the lease. Faces are never removed while live.
#[no_mangle]
unsafe extern "C" fn lode_page_glyph(
    bank: *mut c_void,
    flags: u32,
    em: u32,
    ch: u32,
    out: *mut PageGlyph,
) {
    let request = Request {
        family: match flags & 3 {
            0 => Family::Mono,
            2 => Family::Serif,
            _ => Family::Sans,
        },
        size_64: ((em.min(128 * 1024) + 8) / 16).max(u32::from(em != 0)),
        bold: flags & 4 != 0,
        italic: flags & 8 != 0,
    };
    let bank = &mut *bank.cast::<PageFonts>();
    let face = bank
        .faces
        .entry(request)
        .or_insert_with(|| builtin(request));
    let m = face.metrics();
    let glyph = face.glyph(char::from_u32(ch).unwrap_or(char::REPLACEMENT_CHARACTER));
    // Protolith's built-in mono is a scalable 8x16 cell. An X11 monospace
    // face can have different bearings and native row counts.
    let cell = request.family == Family::Mono && m.source == Source::Builtin;
    // Only a native Protolith 8×16 mask can go through the cell scaler.
    // Empty text and server faces instead use the general bearing/stride path.
    let cell = cell && glyph.width == 8 && glyph.height == 16 && glyph.stride == 1;
    out.write(PageGlyph {
        rows: glyph.rows.as_ptr(),
        ascent: m.ascent_64 * UNIT,
        descent: m.descent_64 * UNIT,
        advance: glyph.advance_64 * UNIT,
        left: glyph.left.into(),
        top: glyph.top.into(),
        width: glyph.width.into(),
        height: glyph.height.into(),
        stride: glyph.stride as i32,
        scale: glyph.scale.into(),
        cell: cell.into(),
    });
}
