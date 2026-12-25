//! Headless rendering to a binary PPM. Uses precisely the same widgets as X11.
use lodestone::{Document, View};
use std::io::{self, Write};
fn main() -> Result<(), Box<dyn std::error::Error>> {
    let mut args = std::env::args_os().skip(1);
    let path = args.next().unwrap_or_else(|| "examples/demo.html".into());
    let mut view = View::new(Document::file(path, lodestone::Viewport::new(800, 600))?)?;
    view.finish_loading()?;
    let canvas = view.draw()?;
    let mut output = io::BufWriter::new(io::stdout().lock());
    writeln!(output, "P6\n{} {}\n255", canvas.width(), canvas.height())?;
    for pixel in canvas.pixels() {
        output.write_all(&pixel.to_be_bytes()[1..])?;
    }
    output.flush()?;
    Ok(())
}
