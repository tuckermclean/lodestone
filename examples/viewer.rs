//! Local X11 host. Only the host decides what a link or form does.
use lodestone::protolith::{
    x11::{Connection, Event, Key, WindowOptions},
    Pending,
};
use lodestone::{Action, Document, Paint, View, Viewport};

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let path = std::env::args_os()
        .nth(1)
        .unwrap_or_else(|| "examples/demo.html".into());
    let mut client = Connection::open()?;
    let window =
        client.create_window(WindowOptions::new(800, 600).title("Lodestone · Opening document"))?;
    let mut view = View::new(Document::file(path, Viewport::new(800, 600))?)?;
    client.set_title(window, "Lodestone")?;
    let mut repaint = true;
    let mut next = None;
    let mut loading = true;
    let mut full = true;
    loop {
        if next.is_none() {
            next = client.poll_event()?
        }
        if let Some(event) = next.take() {
            match event {
                Event::CloseRequested { .. }
                | Event::Key {
                    key: Key::Escape,
                    pressed: true,
                    ..
                } => break,
                Event::Resized { width, height, .. } => {
                    view.resize(width, height)?;
                    full = true;
                    repaint = true;
                }
                _ => match view.handle(&event)? {
                    Action::Idle => {}
                    Action::Follow(href) => println!("Link: {href}"),
                    Action::Submit(form) => println!(
                        "{} {} ({} bytes)",
                        if form.post { "POST" } else { "GET" },
                        form.action,
                        form.encoded.len()
                    ),
                    Action::Redraw => repaint = true,
                    _ => client.set_title(window, "Lodestone · Check form fields or encoding")?,
                },
            }
            continue;
        }
        if repaint {
            let mut poll_error = None;
            let visible = view.document_mut().paint_while(|| {
                if next.is_none() {
                    match client.poll_event() {
                        Ok(event) => next = event,
                        Err(err) => poll_error = Some(err),
                    }
                }
                next.is_none() && poll_error.is_none()
            })?;
            if let Some(err) = poll_error {
                return Err(err.into());
            }
            if visible == Paint::Interrupted {
                continue;
            }
            view.compose();
            let canvas = view.canvas();
            let frame = canvas.frame();
            let mut pending = Pending::default();
            if full {
                client.stage(window, &mut pending, &frame, frame.bounds())?;
            } else {
                for r in view.damage() {
                    client.stage(window, &mut pending, &frame, r)?;
                }
            }
            client.publish(window, pending)?;
            if std::env::var_os("LODESTONE_SMOKE").is_some() {
                break;
            }
            full = false;
            repaint = false;
        } else if loading {
            loading = view.document_mut().load_next_image()?;
            repaint = loading;
        } else {
            next = Some(client.wait_event()?);
        }
    }
    Ok(())
}
