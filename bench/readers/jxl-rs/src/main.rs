use jxl::api::{
    Event, JxlBasicInfo, JxlDataFormat, JxlDecoder, JxlDecoderOptions, JxlOutputBuffer, JxlParallelRunner,
    JxlParallelRunnerFun,
};
use rayon::iter::{IntoParallelIterator, ParallelIterator};
use reader_common::Decoded;
use std::process::ExitCode;

type Error = Box<dyn std::error::Error + Send + Sync>;

struct PoolRunner(rayon::ThreadPool);

impl JxlParallelRunner for PoolRunner {
    fn run(&mut self, num: usize, fun: &JxlParallelRunnerFun) -> jxl::error::Result<()> {
        self.0.install(|| (0..num).into_par_iter().try_for_each(fun))
    }

    fn num_threads(&self) -> usize {
        self.0.current_num_threads()
    }
}

const EARLY_END: &str = "the file ends too early";

/// Reads up to the pixels. The output profile of the decoder is left as it is, which keeps the samples in the colour
/// space of the file.
fn open(input: &mut &[u8]) -> Result<(JxlDecoder, JxlBasicInfo), Error> {
    let mut decoder = JxlDecoder::new(JxlDecoderOptions::default());
    while decoder.process(input, None, None)? != Event::BasicInfo {
        if input.is_empty() {
            return Err(EARLY_END.into());
        }
    }
    let info = decoder.basic_info().ok_or("no basic information")?.clone();
    Ok((decoder, info))
}

/// Fills the buffer with rows of colours and the alpha interleaved with them.
fn fill(
    decoder: &mut JxlDecoder,
    mut input: &[u8],
    height: usize,
    pixels: &mut [u8],
    mut runner: Option<PoolRunner>,
) -> Result<(), Error> {
    let mut frames = 0;
    loop {
        let row = pixels.len() / height;
        let mut out = [JxlOutputBuffer::new(pixels, height, row)];
        let runner = runner.as_mut().map(|r| r as &mut dyn JxlParallelRunner);
        match decoder.process(&mut input, Some(&mut out), runner)? {
            Event::FrameComplete { has_more_frames } => {
                frames += 1;
                if has_more_frames {
                    return Err("the file holds more than one picture".into());
                }
            }
            Event::Complete => break,
            Event::NeedMoreInput { .. } => return Err(EARLY_END.into()),
            _ => {}
        }
    }
    if frames == 1 { Ok(()) } else { Err("the file holds no picture".into()) }
}

fn decode(data: &[u8], threads: usize) -> Result<Decoded, Error> {
    let runner = match threads {
        0 | 1 => None,
        n => Some(PoolRunner(rayon::ThreadPoolBuilder::new().num_threads(n).build()?)),
    };
    let mut input = data;
    let (mut decoder, info) = open(&mut input)?;
    let (width, height) = info.size;
    let mut format = decoder.current_pixel_format().ok_or("no pixel format")?.clone();
    if !info.extra_channels.is_empty() {
        format.color_type = format.color_type.add_alpha().ok_or("the colour type takes no alpha")?;
    }
    format.color_data_format = Some(JxlDataFormat::U8 { bit_depth: 8 });
    format.extra_channel_format.fill(None);
    let channels = format.color_type.samples_per_pixel();
    decoder.set_pixel_format(format)?;
    let mut pixels = vec![0u8; width * height * channels];
    fill(&mut decoder, input, height, &mut pixels, runner)?;
    Ok(Decoded { pixels, width, height, channels })
}

fn main() -> ExitCode {
    reader_common::run("jxl-rs 0.8.0", decode)
}
