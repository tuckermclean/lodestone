//! Private ABI for the assembled engine. Nodes stay internal to the owning document.
use std::ffi::{c_char, c_void};

pub type Ptr = *mut c_void;
#[repr(C)]
pub struct Resource {
    pub data: *const u8,
    pub len: usize,
    pub width: u32,
    pub height: u32,
    pub final_url: *const c_char,
}
#[repr(C)]
#[derive(Default, Clone, Copy)]
pub struct Span {
    pub left: u16,
    pub right: u16,
    pub far_left: u16,
    pub far_right: u16,
}
type Fetch = unsafe extern "C" fn(Ptr, u32, *const c_char, *mut Resource) -> i32;
type Keep = unsafe extern "C" fn(Ptr) -> i32;
type Save = unsafe extern "C" fn(Ptr, i32, *const c_char, *const c_char, usize);
extern "C" {
    pub fn m32_open(
        body: *const u8,
        len: usize,
        w: i32,
        h: i32,
        base: *const c_char,
        fetch: Fetch,
        ctx: Ptr,
        defer: i32,
        zoom: i32,
        interactive: i32,
    ) -> Ptr;
    pub fn m13_close(d: Ptr);
    pub fn m13_height(d: Ptr) -> i32;
    pub fn m32_width(d: Ptr) -> i32;
    pub fn m32_resize(d: Ptr, w: i32, h: i32, zoom: i32, scroll: *mut i32) -> i32;
    pub fn m32_pan(d: Ptr, x: i32) -> i32;
    pub fn m41_paint_pixels(
        d: Ptr,
        y: i32,
        previous: i32,
        data: *mut u8,
        len: usize,
        damage: i32,
        keep: Keep,
        ctx: Ptr,
        pending: *mut u8,
        spans: *mut Span,
    ) -> i32;
    pub fn m33_cache_budget(d: Ptr, bytes: usize, scroll: i32) -> usize;
    pub fn m13_hit(d: Ptr, scroll: i32, x: i32, y: i32, dst: *mut u8, cap: usize) -> i32;
    pub fn m19_fragment(d: Ptr, id: *const c_char) -> i32;
    pub fn m37_hover(d: Ptr, scroll: i32, x: i32, y: i32) -> i32;
    pub fn m32_scroll_block(d: Ptr, scroll: i32, x: i32, y: i32, dx: i32, dy: i32) -> i32;
    pub fn m32_block_bar(d: Ptr, scroll: i32, x: i32, y: i32) -> i32;
    pub fn m25_next_image(d: Ptr, url: *mut *const c_char) -> u64;
    pub fn m25_finish_image(d: Ptr, ticket: u64, response: *const Resource) -> i32;
    pub fn m30_relayout_images(d: Ptr) -> i32;
    pub fn m41_set_fast_paint(d: Ptr, enabled: i32);
    pub fn m32_control(d: Ptr, scroll: i32, x: i32, y: i32) -> Ptr;
    pub fn m32_control_kind(node: Ptr) -> i32;
    pub fn m32_value(node: Ptr) -> *const c_char;
    pub fn m32_edit(d: Ptr, node: Ptr, value: *const c_char, caret: usize);
    pub fn m32_tab(d: Ptr, node: Ptr, reverse: i32) -> Ptr;
    pub fn m32_check(d: Ptr, node: Ptr);
    pub fn m32_submit(d: Ptr, node: Ptr, save: Save, ctx: Ptr) -> i32;
    pub fn lode_control_rect(d: Ptr, n: Ptr, y: i32, rect: *mut i32) -> i32;
    pub fn lode_next(d: Ptr, n: Ptr) -> Ptr;
    pub fn lode_attr(n: Ptr, name: *const c_char) -> *const c_char;
    pub fn lode_label(n: Ptr) -> *const c_char;
    pub fn lode_radio(doc: Ptr, node: Ptr);
    pub fn lode_options(
        node: Ptr,
        send: unsafe extern "C" fn(Ptr, Ptr, *const c_char, i32),
        ctx: Ptr,
    );
    pub fn lode_choose(doc: Ptr, select: Ptr, option: Ptr);
    pub fn lode_checked(n: Ptr) -> i32;
}
