//! Subresource policy. A host is never asked to navigate or submit a form here.
use crate::{ffi::Resource, img, url::Url};
use std::{
    ffi::{c_char, c_void, CStr, CString},
    fs,
    io::{self, Read},
    path::{Path, PathBuf},
};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    Stylesheet,
    Image,
}

/// Supply bytes and a response URL (important for redirected stylesheet imports).
pub struct Asset {
    pub bytes: Vec<u8>,
    pub final_url: String,
    pub mime: Option<String>,
}
impl Asset {
    pub fn new(url: impl Into<String>, bytes: impl Into<Vec<u8>>) -> Self {
        Self {
            bytes: bytes.into(),
            final_url: url.into(),
            mime: None,
        }
    }
}

pub trait Loader {
    fn load(&mut self, kind: Kind, url: &str) -> Option<Asset>;
}
impl<F: FnMut(Kind, &str) -> Option<Asset>> Loader for F {
    fn load(&mut self, kind: Kind, url: &str) -> Option<Asset> {
        self(kind, url)
    }
}
pub struct Offline;
impl Loader for Offline {
    fn load(&mut self, _: Kind, _: &str) -> Option<Asset> {
        None
    }
}

/// For trusted local documents. Resolve symlinks before checking the root.
pub struct Directory(PathBuf);
impl Directory {
    pub fn new(root: impl AsRef<Path>) -> io::Result<Self> {
        let path = root.as_ref().canonicalize()?;
        if !path.is_dir() {
            return Err(io::ErrorKind::InvalidInput.into());
        }
        Ok(Self(path))
    }
}
impl Loader for Directory {
    fn load(&mut self, _: Kind, url: &str) -> Option<Asset> {
        let name = url.strip_prefix("file://")?.split(['#', '?']).next()?;
        if !name.starts_with('/') {
            return None;
        }
        let file = PathBuf::from(String::from_utf8(unescape(name)?).ok()?)
            .canonicalize()
            .ok()?;
        if !file.starts_with(&self.0) || !file.is_file() {
            return None;
        }
        read(&file, 4 << 20)
            .ok()
            .map(|bytes| Asset::new(url, bytes))
    }
}
pub(crate) fn read(path: &Path, cap: usize) -> io::Result<Vec<u8>> {
    let mut buf = Vec::new();
    fs::File::open(path)?
        .take(cap as u64 + 1)
        .read_to_end(&mut buf)?;
    if buf.len() > cap {
        return Err(io::ErrorKind::InvalidData.into());
    }
    Ok(buf)
}

fn unescape(s: &str) -> Option<Vec<u8>> {
    let mut bytes = s.bytes();
    let mut out = Vec::with_capacity(s.len());
    while let Some(b) = bytes.next() {
        out.push(if b == b'%' {
            let mut hex = || (bytes.next()? as char).to_digit(16);
            (hex()? * 16 + hex()?) as u8
        } else {
            b
        })
    }
    Some(out)
}
fn inline(url: &str) -> Option<Asset> {
    if url.len() > 1 << 20 {
        return None;
    }
    let (meta, body) = url[5..].split_once(',')?;
    let bytes = unescape(body)?;
    let mut asset = Asset::new(url, bytes);
    asset.mime = Some(meta.split(';').next()?.into());
    if meta.rsplit(';').next()?.eq_ignore_ascii_case("base64") {
        let mut bits = 0u32;
        let mut n = 0;
        let mut out = Vec::new();
        for b in asset.bytes {
            let val = match b {
                b'A'..=b'Z' => b - b'A',
                b'a'..=b'z' => 26 + b - b'a',
                b'0'..=b'9' => 52 + b - b'0',
                b'+' => 62,
                b'/' => 63,
                b'=' => break,
                _ if b.is_ascii_whitespace() => continue,
                _ => return None,
            };
            bits = (bits << 6) | val as u32;
            n += 6;
            if n >= 8 {
                n -= 8;
                out.push((bits >> n) as u8);
            }
        }
        if n == 6 {
            return None;
        }
        asset.bytes = out;
    }
    Some(asset)
}

pub(crate) struct Resources<'a> {
    pub loader: Box<dyn Loader + 'a>,
    pub base: Url,
    pub scratch: Vec<u8>,
    css_base: Option<CString>,
    css_bytes: usize,
}
impl<'a> Resources<'a> {
    pub fn new(base: &str, loader: impl Loader + 'a) -> Self {
        Self {
            loader: Box::new(loader),
            base: Url::new(base),
            scratch: vec![],
            css_base: None,
            css_bytes: 0,
        }
    }
    pub fn get(&mut self, kind: Kind, href: &str) -> Option<Resource> {
        let url = self.base.resolve(href);
        let a = if url.scheme() == "data" {
            inline(url.as_str())?
        } else {
            self.loader.load(kind, url.as_str())?
        };
        self.prepare(kind, a)
    }
    pub fn prepare(&mut self, kind: Kind, a: Asset) -> Option<Resource> {
        if a.bytes.len() > 4 << 20 {
            return None;
        }
        let mut w = 0;
        let mut h = 0;
        self.css_base = None;
        self.scratch = match kind {
            Kind::Stylesheet => {
                if a.bytes.len() > 2 << 20
                    || self.css_bytes + a.bytes.len()
                        > crate::budget::config_kib("M19_CSS_BUDGET_KIB", 4096).clamp(1, 4096)
                            * 1024
                {
                    return None;
                }
                self.css_bytes += a.bytes.len();
                self.css_base = Some(CString::new(a.final_url).ok()?);
                a.bytes
            }
            Kind::Image if img::sniff_format(&a.bytes).is_some() => {
                let image = img::decode_bytes(&a.bytes, a.mime.as_deref())
                    .ok()?
                    .into_iter()
                    .next()?
                    .image;
                (w, h) = (image.width, image.height);
                if w == 0 || h == 0 || u64::from(w) * u64::from(h) * 4 != image.pixels.len() as u64
                {
                    return None;
                }
                let mut data = image.pixels;
                for p in data.chunks_exact_mut(4) {
                    p.swap(0, 2);
                    let alpha = u16::from(p[3]);
                    for c in &mut p[..3] {
                        *c = ((u16::from(*c) * alpha + 127) / 255) as u8;
                    }
                }
                data
            }
            Kind::Image
                if a.bytes.len() <= 256 * 1024
                    && a.bytes.windows(4).take(1024).any(|win| win == b"<svg") =>
            {
                a.bytes
            }
            _ => return None,
        };
        Some(Resource {
            data: self.scratch.as_ptr(),
            len: self.scratch.len(),
            width: w,
            height: h,
            final_url: self
                .css_base
                .as_ref()
                .map_or(std::ptr::null(), |s| s.as_ptr()),
        })
    }
}

// The C side copies the response before the next call. Do not unwind through C.
pub(crate) unsafe extern "C" fn fetch(
    ctx: *mut c_void,
    kind: u32,
    url: *const c_char,
    out: *mut Resource,
) -> i32 {
    let kind = match kind {
        1 => Kind::Stylesheet,
        2 => Kind::Image,
        _ => return 0,
    };
    let resources = &mut *ctx.cast::<Resources>();
    let url = CStr::from_ptr(url).to_string_lossy();
    match std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| resources.get(kind, &url))) {
        Ok(Some(value)) => {
            out.write(value);
            1
        }
        _ => 0,
    }
}

#[no_mangle]
unsafe extern "C" fn m13_resolve(
    base: *const c_char,
    href: *const c_char,
    dst: *mut u8,
    len: usize,
) -> i32 {
    if base.is_null() || href.is_null() || dst.is_null() {
        return 0;
    }
    let base = CStr::from_ptr(base).to_string_lossy();
    let href = CStr::from_ptr(href).to_string_lossy();
    let Ok(url) = std::panic::catch_unwind(|| Url::new(base.as_ref()).resolve(&href)) else {
        return 0;
    };
    let bytes = url.as_str().as_bytes();
    if bytes.len() >= len {
        return 0;
    }
    std::ptr::copy_nonoverlapping(bytes.as_ptr(), dst, bytes.len());
    *dst.add(bytes.len()) = 0;
    1
}
