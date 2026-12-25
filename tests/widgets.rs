//! Run under Xvfb. Use real Protolith window IDs and public event types.
use lodestone::protolith::x11::{Connection, Event, MouseButton, WindowOptions};
use lodestone::{Action, Document, View, Viewport};
#[test]
#[ignore = "requires X11, run under xvfb-run"]
fn form_post_and_scroll() {
    let mut display = Connection::open().unwrap();
    let window = display.create_window(WindowOptions::new(400, 240)).unwrap();
    let markup="<form method=post action='/save'><input name=user value='Jane Doe'><p><input type=checkbox name=ok value=1></p><p><button type=submit>Save</button></p></form><div style='height:1300px'>long</div>";
    let mut ui = View::new(Document::html(markup, Viewport::new(400, 240)).unwrap()).unwrap();
    ui.draw().unwrap();
    let controls: Vec<_> = ui.control_rects().collect();
    assert_eq!(controls.len(), 3, "{controls:?}");
    let mut click = |r: lodestone::protolith::Rect| {
        let x = r.x + r.width as i32 / 2;
        let y = r.y + r.height as i32 / 2;
        let mut result = Action::Idle;
        for pressed in [true, false] {
            let event = Event::Button {
                window,
                button: MouseButton::Left,
                pressed,
                x,
                y,
                root_x: x,
                root_y: y,
                modifiers: Default::default(),
                time: 42,
            };
            result = ui.handle(&event).unwrap();
            ui.draw().unwrap();
        }
        result
    };
    click(controls[0]);
    drop(click);
    for key in [
        lodestone::protolith::x11::Key::End,
        lodestone::protolith::x11::Key::Character('X'),
    ] {
        ui.handle(&Event::Key {
            window,
            key,
            keysym: 0,
            keycode: 0,
            pressed: true,
            repeat: false,
            modifiers: Default::default(),
        })
        .unwrap();
    }
    ui.draw().unwrap();
    let controls: Vec<_> = ui.control_rects().collect();
    let mut click = |r: lodestone::protolith::Rect| {
        let x = r.x + r.width as i32 / 2;
        let y = r.y + r.height as i32 / 2;
        let mut result = Action::Idle;
        for pressed in [true, false] {
            result = ui
                .handle(&Event::Button {
                    window,
                    button: MouseButton::Left,
                    pressed,
                    x,
                    y,
                    root_x: x,
                    root_y: y,
                    modifiers: Default::default(),
                    time: 56,
                })
                .unwrap();
            ui.draw().unwrap();
        }
        result
    };
    click(controls[1]);
    let action = click(controls[2]);
    let Action::Submit(form) = action else {
        panic!("submit: {action:?}")
    };
    assert!(form.post);
    assert_eq!(form.action, "/save");
    assert_eq!(form.encoded, b"user=Jane+DoeX&ok=1");
    assert!(ui.scrollbar(true).is_some());
    let old = ui.document().offset();
    ui.handle(&Event::Scroll {
        window,
        x: 250,
        y: 200,
        dx: 0,
        dy: 1,
        modifiers: Default::default(),
    })
    .unwrap();
    assert!(ui.document().offset().1 > old.1);
}
