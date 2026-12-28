use jxl_oxide::{JxlImage, JxlThreadPool};
use reader_common::Decoded;
use std::process::ExitCode;

type Error = Box<dyn std::error::Error + Send + Sync>;

/// No colour encoding is asked for, so the samples stay in the colour space of the file.
fn decode(data: &[u8], threads: usize) -> Result<Decoded, Error> {
    let pool = if threads > 1 { JxlThreadPool::rayon(Some(threads)) } else { JxlThreadPool::none() };
    let image = JxlImage::builder().pool(pool).read(data)?;
    if !image.is_loading_done() {
        return Err("the file ends too early".into());
    }
    if image.num_loaded_keyframes() != 1 {
        return Err(format!("the file holds {} pictures", image.num_loaded_keyframes()).into());
    }
    let frame = image.render_frame(0)?;
    let mut stream = frame.stream();
    let (width, height, channels) = (stream.width() as usize, stream.height() as usize, stream.channels() as usize);
    let mut pixels = vec![0u8; width * height * channels];
    stream.write_to_buffer(&mut pixels);
    Ok(Decoded { pixels, width, height, channels })
}

fn main() -> ExitCode {
    reader_common::run("jxl-oxide 0.12.6", decode)
}
