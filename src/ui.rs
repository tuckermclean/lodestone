//! Protolith widgets bound to layout boxes. No window ownership or network policy.
use crate::{
    ffi::{self, Ptr},
    Document, Result, Viewport,
};
use protolith::{
    canvas::Canvas,
    font::{Font, Terminus},
    ui::{Button, FieldStyle, List, Orientation, Response, Slider, Style, TextField, Toggle},
    x11::{Event, Key, MouseButton},
    Rect,
};
use std::{
    ffi::{c_char, CStr, CString},
    ptr,
};

const BAR: u32 = 14;
const FONT: Terminus = Terminus::REGULAR_16;

#[derive(Debug, PartialEq, Eq)]
pub enum Action {
    Idle,
    Redraw,
    Follow(String),
    Submit(Submission),
    InvalidForm,
    UnsupportedEncoding,
}
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Submission {
    pub post: bool,
    pub action: String,
    pub encoded: Vec<u8>,
}

unsafe extern "C" fn save(
    ctx: Ptr,
    post: i32,
    action: *const c_char,
    data: *const c_char,
    len: usize,
) {
    let slot = &mut *ctx.cast::<Option<Submission>>();
    *slot = Some(Submission {
        post: post != 0,
        action: string(action),
        encoded: std::slice::from_raw_parts(data.cast::<u8>(), len).to_vec(),
    })
}
unsafe fn string(s: *const c_char) -> String {
    if s.is_null() {
        String::new()
    } else {
        CStr::from_ptr(s).to_string_lossy().into_owned()
    }
}
fn submit(doc: Ptr, node: Ptr) -> Action {
    let mut result: Option<Submission> = None;
    match unsafe {
        ffi::m32_submit(
            doc,
            node,
            save,
            (&mut result as *mut Option<Submission>).cast(),
        )
    } {
        -1 => Action::InvalidForm,
        -2 => Action::UnsupportedEncoding,
        _ => result.map_or(Action::Idle, Action::Submit),
    }
}

// The widget owns all cursor motion and selection. Replace each password
// glyph at the font boundary so editing never draws plaintext to a surface.
struct Mask;
impl Font for Mask {
    fn line_height(&self) -> u32 {
        FONT.line_height()
    }
    fn advance(&self, _: char) -> u32 {
        FONT.advance('*')
    }
    fn draw_char(&self, c: &mut Canvas, _: char, x: i32, y: i32, color: u32) -> u32 {
        FONT.draw_char(c, '*', x, y, color)
    }
}

enum Native {
    Field(TextField, bool),
    Submit(Button, String),
    Check(Toggle),
    Choices(List, Vec<Ptr>),
}
struct Control {
    node: Ptr,
    widget: Native,
}
impl Control {
    // The node is owned by this View's live DOM. Geometry is re-read after layout.
    unsafe fn new(node: Ptr) -> Option<Self> {
        let zero = Rect::default();
        let widget = match ffi::m32_control_kind(node) {
            1 => {
                let mut field = TextField::new(zero);
                field.edit.set_text(&string(ffi::m32_value(node)));
                let masked = string(ffi::lode_attr(node, b"type\0".as_ptr().cast()))
                    .eq_ignore_ascii_case("password");
                Native::Field(field, masked)
            }
            2 => Native::Submit(Button::new(zero), string(ffi::lode_label(node))),
            3 | 5 => Native::Check(Toggle::new(zero, ffi::lode_checked(node) != 0)),
            4 => {
                unsafe extern "C" fn receive(ctx: Ptr, node: Ptr, label: *const c_char, on: i32) {
                    let (list, nodes) = &mut *ctx.cast::<(List, Vec<Ptr>)>();
                    list.items.push(string(label));
                    if on != 0 {
                        list.select(Some(nodes.len()))
                    }
                    nodes.push(node);
                }
                let mut items: (List, Vec<Ptr>) = (List::new(zero, 18), Vec::new());
                ffi::lode_options(node, receive, (&mut items as *mut (List, Vec<Ptr>)).cast());
                Native::Choices(items.0, items.1)
            }
            _ => return None,
        };
        Some(Self { node, widget })
    }
    fn rect(&self) -> Rect {
        match &self.widget {
            Native::Field(w, _) => w.rect(),
            Native::Submit(w, _) => w.rect(),
            Native::Check(w) => w.rect(),
            Native::Choices(w, _) => w.rect(),
        }
    }
    fn place(&mut self, rect: Rect) {
        match &mut self.widget {
            Native::Field(w, _) => w.set_rect(rect),
            Native::Submit(w, _) => w.set_rect(rect),
            Native::Check(w) => w.set_rect(rect),
            Native::Choices(w, _) => {
                w.set_rect(rect);
                if let Some(i) = w.selected() {
                    w.set_top(i)
                }
            }
        }
    }
    fn focus(&mut self, on: bool) {
        match &mut self.widget {
            Native::Field(w, _) => w.set_focused(on),
            Native::Submit(w, _) => w.set_focused(on),
            Native::Check(w) => w.set_focused(on),
            Native::Choices(w, _) => w.set_focused(on),
        }
    }
    fn draw(&mut self, c: &mut Canvas, style: &Style) {
        let rect = self.rect();
        if rect.intersect(&c.bounds()).width == 0 || rect.intersect(&c.bounds()).height == 0 {
            return;
        }
        c.set_clip(rect.intersect(&c.bounds()));
        match &mut self.widget {
            Native::Field(w, masked) => w.draw(
                c,
                if *masked { &Mask } else { &FONT },
                &FieldStyle::default(),
            ),
            Native::Submit(w, label) => w.draw(c, &FONT, label, style),
            Native::Check(w) => w.draw(c, &FONT, "", style),
            Native::Choices(w, _) => w.draw(c, &FONT, style),
        }
        c.reset_clip();
    }
    fn handle(&mut self, doc: Ptr, event: &Event) -> Action {
        let response = match &mut self.widget {
            Native::Field(w, masked) => {
                let response = w.handle(event, if *masked { &Mask } else { &FONT });
                if response == Response::Changed {
                    if let Ok(value) = CString::new(w.edit.text()) {
                        unsafe { ffi::m32_edit(doc, self.node, value.as_ptr(), w.edit.cursor()) }
                    }
                }
                response
            }
            Native::Submit(w, _) => w.handle(event),
            Native::Choices(w, items) => {
                let old = w.selected();
                let result = w.handle(event);
                if old != w.selected() {
                    if let Some(&choice) = w.selected().and_then(|i| items.get(i)) {
                        unsafe { ffi::lode_choose(doc, self.node, choice) }
                    }
                }
                result
            }
            Native::Check(w) => {
                let before = w.is_on();
                let response = w.handle(event);
                if w.is_on() != before {
                    unsafe {
                        if ffi::m32_control_kind(self.node) == 5 {
                            ffi::lode_radio(doc, self.node)
                        } else {
                            ffi::m32_check(doc, self.node)
                        }
                    }
                }
                response
            }
        };
        match response {
            Response::Submit | Response::Clicked
                if matches!(self.widget, Native::Field(..) | Native::Submit(..)) =>
            {
                submit(doc, self.node)
            }
            Response::Ignored => Action::Idle,
            _ => Action::Redraw,
        }
    }
}

struct Bar {
    widget: Slider,
    vertical: bool,
}
impl Bar {
    fn new(vertical: bool) -> Self {
        let axis = if vertical {
            Orientation::Vertical
        } else {
            Orientation::Horizontal
        };
        Self {
            widget: Slider::new(Rect::default(), axis, 0).with_step(32),
            vertical,
        }
    }
    fn layout(&mut self, total: u32, visible: u32, position: i32) {
        let max = total.saturating_sub(visible);
        if self.widget.max() != max
            || self.widget.rect().width.max(self.widget.rect().height) != visible
        {
            self.widget = Self::new(self.vertical)
                .widget
                .with_thumb(thumb(visible, visible, max));
        }
        self.widget.set_max(max);
        let rect = if max == 0 {
            Rect::default()
        } else if self.vertical {
            Rect::new(0, 0, BAR, visible)
        } else {
            Rect::new(0, 0, visible, BAR)
        };
        self.widget.set_rect(rect);
        // Vertical Protolith sliders increase upwards.
        self.widget.set_value(if self.vertical {
            max.saturating_sub(position as u32)
        } else {
            position as u32
        });
    }
    fn offset(&self) -> i32 {
        let value = self.widget.value();
        (if self.vertical {
            self.widget.max() - value
        } else {
            value
        }) as i32
    }
}

/// Render and interact with page controls. The host retains the surrounding chrome.
pub struct View<'a> {
    document: Document<'a>,
    canvas: Canvas,
    controls: Vec<Control>,
    focus: Option<usize>,
    bars: [Bar; 2],
    pressed: Option<(i32, i32)>,
    style: Style,
    previous: Vec<Rect>,
    updates: Vec<Rect>,
}
impl<'a> View<'a> {
    pub fn new(document: Document<'a>) -> Result<Self> {
        let vp = document.viewport();
        let mut controls = Vec::new();
        let mut node = ptr::null_mut();
        loop {
            node = unsafe { ffi::lode_next(document.raw, node) };
            if node.is_null() {
                break;
            }
            if let Some(c) = unsafe { Control::new(node) } {
                controls.push(c)
            }
        }
        let mut view = Self {
            previous: vec![],
            updates: vec![],
            document,
            canvas: Canvas::new(vp.width, vp.height),
            controls,
            focus: None,
            bars: [Bar::new(false), Bar::new(true)],
            pressed: None,
            style: Style::default(),
        };
        view.fit()?;
        Ok(view)
    }
    pub fn document(&self) -> &Document<'a> {
        &self.document
    }
    pub fn document_mut(&mut self) -> &mut Document<'a> {
        &mut self.document
    }
    pub fn resize(&mut self, width: u32, height: u32) -> Result<()> {
        let vp = Viewport {
            width,
            height,
            zoom: self.document.viewport().zoom,
        };
        vp.validate()?;
        self.canvas = Canvas::new(width, height);
        self.previous.clear();
        self.updates.clear();
        self.fit()
    }
    fn fit(&mut self) -> Result<()> {
        let (w, h) = (self.canvas.width(), self.canvas.height());
        let zoom = self.document.viewport().zoom;
        let mut size = Viewport {
            width: w,
            height: h,
            zoom,
        };
        for _ in 0..3 {
            self.document.resize(size)?;
            let (x, y) = self.document.scroll_limit();
            let next = Viewport {
                width: w.saturating_sub(if y > 0 { BAR } else { 0 }).max(1),
                height: h.saturating_sub(if x > 0 { BAR } else { 0 }).max(1),
                zoom,
            };
            if next == size {
                break;
            }
            size = next;
        }
        self.place();
        Ok(())
    }
    fn place(&mut self) {
        let d = &self.document;
        let v = d.viewport();
        let (w, h) = d.extent();
        let (x, y) = d.offset();
        for (i, (total, len, value)) in [(w, v.width, x), (h, v.height, y)].into_iter().enumerate()
        {
            let bar = &mut self.bars[i];
            bar.layout(total.max(0) as u32, len, value);
            let mut r = bar.widget.rect();
            if i == 1 {
                r.x = v.width as i32
            } else {
                r.y = v.height as i32
            }
            bar.widget.set_rect(r);
        }
        for c in &mut self.controls {
            let mut r = [0; 4];
            let found = unsafe { ffi::lode_control_rect(d.raw, c.node, y, r.as_mut_ptr()) };
            c.place(if found != 0 {
                Rect::new(r[0], r[1], r[2] as u32, r[3] as u32)
            } else {
                Rect::default()
            });
        }
    }
    pub fn finish_loading(&mut self) -> Result<()> {
        self.document.render()?;
        self.fit()
    }
    pub fn draw(&mut self) -> Result<&Canvas> {
        self.document.paint()?;
        Ok(self.compose())
    }
    /// Composite the last completed paint, including controls, for staged publication.
    pub fn compose(&mut self) -> &Canvas {
        self.place();
        let mut damage = std::mem::take(&mut self.previous);
        self.document.damage(|rect| {
            if let Some(last) = damage.last_mut() {
                if last.x == rect.x
                    && last.width == rect.width
                    && last.y + last.height as i32 == rect.y
                {
                    last.height += 1;
                    return;
                }
            }
            damage.push(rect)
        });
        let c = &mut self.canvas;
        let source = self.document.canvas();
        if self.updates.is_empty() && damage.is_empty() {
            damage.push(c.bounds());
        }
        for rect in &damage {
            let rect = source.bounds().intersect(rect);
            if rect.width != 0 && rect.height != 0 {
                c.blit(&source.frame(), rect, rect.x, rect.y)
            }
        }
        self.updates = damage;

        let mut dirty = false;
        for ctrl in &mut self.controls {
            if ctrl.rect().width > 0 {
                c.set_clip(source.bounds());
                ctrl.draw(c, &self.style);
                self.previous.push(ctrl.rect().intersect(&source.bounds()));
                dirty = true;
            }
        }
        if dirty {
            c.reset_clip()
        }
        for bar in &self.bars {
            if bar.widget.max() > 0 {
                bar.widget.draw(c, &self.style);
                self.previous.push(bar.widget.rect())
            }
        }
        self.updates.extend_from_slice(&self.previous);
        c
    }
    pub fn damage(&self) -> impl Iterator<Item = Rect> + '_ {
        self.updates
            .iter()
            .copied()
            .filter(|r| r.width > 0 && r.height > 0)
    }
    pub fn canvas(&self) -> &Canvas {
        &self.canvas
    }
    /// Control bounds in viewport coordinates, useful for accessibility and tests.
    pub fn control_rects(&self) -> impl Iterator<Item = Rect> + '_ {
        self.controls
            .iter()
            .map(Control::rect)
            .filter(|r| r.width > 0 && r.height > 0)
    }
    pub fn scrollbar(&self, vertical: bool) -> Option<Rect> {
        let bar = &self.bars[usize::from(vertical)].widget;
        (bar.max() != 0).then(|| bar.rect())
    }
    fn focus(&mut self, next: Option<usize>) {
        if self.focus == next {
            return;
        }
        if let Some(i) = self.focus {
            self.controls[i].focus(false)
        }
        self.focus = next;
        if let Some(i) = next {
            self.controls[i].focus(true)
        }
    }
    /// Forward Protolith events in view coordinates. Navigation stays with the host.
    pub fn handle(&mut self, event: &Event) -> Result<Action> {
        let d = &mut self.document;
        let raw = d.raw;
        let (x0, y0) = d.offset();
        let v = d.viewport();
        for bar in &mut self.bars {
            if bar.widget.max() > 0 && bar.widget.handle(event) != Response::Ignored {
                if bar.vertical {
                    d.scroll_to(x0, bar.offset())
                } else {
                    d.scroll_to(bar.offset(), y0)
                }
                return Ok(Action::Redraw);
            }
        }
        match *event {
            Event::Scroll {
                x,
                y,
                dx,
                dy,
                modifiers,
                ..
            } => {
                if modifiers.ctrl {
                    d.zoom((v.zoom as i32 - 25 * dy.signum()).clamp(50, 200) as u16)?;
                    self.fit()?;
                } else {
                    let (dx, dy) = if modifiers.shift { (dy, dx) } else { (dx, dy) };
                    d.scroll_at(x, y, dx.saturating_mul(48), dy.saturating_mul(48));
                }
                return Ok(Action::Redraw);
            }
            Event::Key {
                key: Key::Tab,
                pressed: true,
                modifiers,
                ..
            } => {
                let start = self
                    .focus
                    .map_or(ptr::null_mut(), |i| self.controls[i].node);
                let node = unsafe { ffi::m32_tab(raw, start, modifiers.shift.into()) };
                let next = self.controls.iter().position(|c| c.node == node);
                self.focus(next);
                if let Some(i) = next {
                    let r = self.controls[i].rect();
                    if r.y < 0 || r.y + r.height as i32 > v.height as i32 {
                        self.document.scroll_by(0, r.y - 8)
                    }
                }
                return Ok(Action::Redraw);
            }
            Event::Button {
                button: MouseButton::Left,
                pressed: true,
                x,
                y,
                ..
            } => {
                let target = unsafe { ffi::m32_control(raw, y0, x, y) };
                let next = self
                    .controls
                    .iter()
                    .position(|c| c.node == target || c.rect().contains(x, y));
                self.focus(next);
                if next.is_none() {
                    if unsafe { ffi::m32_block_bar(raw, y0, x, y) } != 0 {
                        return Ok(Action::Redraw);
                    }
                    self.pressed = Some((x, y));
                }
            }
            Event::Button {
                button: MouseButton::Left,
                pressed: false,
                x,
                y,
                ..
            } => {
                if let Some((a, b)) = self.pressed.take() {
                    if x.abs_diff(a) <= 4 && y.abs_diff(b) <= 4 {
                        if let Some(href) = d.hit(x, y) {
                            if href.starts_with('#') {
                                d.fragment(&href);
                                return Ok(Action::Redraw);
                            }
                            return Ok(Action::Follow(href));
                        }
                    }
                }
            }
            Event::Motion { x, y, .. } => {
                if d.hover(x, y) {
                    return Ok(Action::Redraw);
                }
            }
            Event::PointerLeft { .. } => {
                if d.hover(-1, -1) {
                    return Ok(Action::Redraw);
                }
            }
            _ => {}
        }
        if let Some(i) = self.focus {
            let result = self.controls[i].handle(raw, event);
            if result == Action::Redraw && matches!(self.controls[i].widget, Native::Check(_)) {
                for c in &mut self.controls {
                    if let Native::Check(w) = &mut c.widget {
                        w.set_on(unsafe { ffi::lode_checked(c.node) != 0 });
                    }
                }
            }
            if result != Action::Idle {
                return Ok(result);
            }
        }
        if let Event::Key {
            key,
            pressed: true,
            modifiers,
            ..
        } = *event
        {
            let page = (v.height as i32 - 24).max(1);
            let doc = &mut self.document;
            match key {
                Key::PageDown => doc.scroll_by(0, page),
                Key::PageUp => doc.scroll_by(0, -page),
                Key::Down => doc.scroll_by(0, 32),
                Key::Up => doc.scroll_by(0, -32),
                Key::Right => doc.scroll_by(32, 0),
                Key::Left => doc.scroll_by(-32, 0),
                Key::Home => doc.scroll_to(0, 0),
                Key::End => doc.scroll_to(0, i32::MAX),
                Key::Character(c @ ('+' | '=' | '-' | '0')) if modifiers.ctrl => {
                    let zoom = match c {
                        '0' => 100,
                        '-' => v.zoom.saturating_sub(25),
                        _ => v.zoom + 25,
                    };
                    doc.zoom(zoom.clamp(50, 200))?;
                    self.fit()?;
                }
                _ => return Ok(Action::Idle),
            }
            return Ok(Action::Redraw);
        }
        Ok(Action::Idle)
    }
}

// The C painter supplies CSS track geometry and consumes XRGB immediately.
// Its image surface is still private, so nested overflow respects the painter's clip.
#[no_mangle]
unsafe extern "C" fn lode_draw_slider(
    dst: *mut u32,
    w: i32,
    h: i32,
    vertical: i32,
    page: u32,
    max: u32,
    offset: u32,
) -> i32 {
    if dst.is_null()
        || w <= 0
        || h <= 0
        || max == 0
        || offset > max
        || i64::from(w) * i64::from(h) > 262144
    {
        return 0;
    }
    let (w, h) = (w as u32, h as u32);
    let (axis, size, value) = if vertical != 0 {
        (Orientation::Vertical, h, max - offset)
    } else {
        (Orientation::Horizontal, w, offset)
    };
    let mut c = Canvas::new(w, h);
    let mut slider = Slider::new(c.bounds(), axis, max).with_thumb(thumb(size, page, max));
    slider.set_value(value);
    slider.draw(&mut c, &Style::default());
    for (i, p) in c.pixels().iter().enumerate() {
        dst.add(i).write_unaligned(*p | 0xff00_0000);
    }
    1
}

fn thumb(track: u32, page: u32, max: u32) -> u32 {
    let denom = u64::from(page) + u64::from(max);
    if denom == 0 {
        return track;
    }
    ((u64::from(track) * u64::from(page) / denom) as u32)
        .max(BAR)
        .min(track)
}
