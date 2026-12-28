//! Codecs written in Rust behind the interface of bench.h.

use std::ffi::{c_char, c_int, c_void};
use std::io::Cursor;
use std::panic::catch_unwind;

type Error = Box<dyn std::error::Error + Send + Sync>;

#[repr(C)]
#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Status {
    Ok = 0,
    Failed,
    Unsupported,
}

#[repr(C)]
pub struct Bytes {
    data: *mut u8,
    size: usize,
    release: Option<unsafe extern "C" fn(*mut Bytes)>,
    owner: *mut c_void,
}

#[repr(C)]
pub struct Decoded {
    pixels: Bytes,
    width: u32,
    height: u32,
    channels: u32,
}

#[repr(C)]
pub struct Picture {
    pixels: *const u8,
    size: usize,
    width: u32,
    height: u32,
    channels: u32,
}

#[repr(C)]
pub struct Task {
    picture: *const Picture,
    directory: *const c_char,
    context: *mut c_void,
    level: c_int,
    threads: u32,
}

type Write = unsafe extern "C" fn(*const Task, *mut Bytes) -> Status;
type Read = unsafe extern "C" fn(*const Task, *const Bytes, *mut Decoded) -> Status;

#[repr(C)]
pub struct Codec {
    version: unsafe extern "C" fn() -> *const c_char,
    reader: Option<unsafe extern "C" fn() -> *const c_char>,
    revision: u32,
    write_most: u32,
    read_most: u32,
    load: Option<unsafe extern "C" fn(*mut c_void) -> bool>,
    write: Write,
    read: Read,
}

unsafe extern "C" {
    fn bench_jxl_reader() -> *const c_char;
    fn bench_png_reader() -> *const c_char;
    fn bench_read_jxl(task: *const Task, file: *const Bytes, out: *mut Decoded) -> Status;
    fn bench_read_png(task: *const Task, file: *const Bytes, out: *mut Decoded) -> Status;
}

/// What a writer is asked for.
struct Job<'a> {
    pixels: &'a [u8],
    width: u32,
    height: u32,
    channels: u32,
    level: i32,
    threads: usize,
}

struct Image {
    pixels: Vec<u8>,
    width: u32,
    height: u32,
    channels: u32,
}

unsafe extern "C" fn release(bytes: *mut Bytes) {
    drop(unsafe { Box::from_raw((*bytes).owner.cast::<Vec<u8>>()) });
}

fn hold(data: Vec<u8>) -> Bytes {
    let mut owner = Box::new(data);
    Bytes { data: owner.as_mut_ptr(), size: owner.len(), release: Some(release), owner: Box::into_raw(owner).cast() }
}

unsafe fn write_with(task: *const Task, out: *mut Bytes, write: fn(&Job) -> Result<Vec<u8>, Error>) -> Status {
    let job = unsafe {
        let picture = &*(*task).picture;
        Job {
            pixels: std::slice::from_raw_parts(picture.pixels, picture.size),
            width: picture.width,
            height: picture.height,
            channels: picture.channels,
            level: (*task).level,
            threads: (*task).threads as usize,
        }
    };
    match catch_unwind(std::panic::AssertUnwindSafe(|| write(&job))) {
        Ok(Ok(data)) => {
            unsafe { *out = hold(data) };
            Status::Ok
        }
        Ok(Err(why)) => {
            eprintln!("bench: {why}");
            Status::Failed
        }
        Err(_) => Status::Failed,
    }
}

unsafe fn read_with(
    task: *const Task,
    file: *const Bytes,
    out: *mut Decoded,
    read: fn(&[u8], u32, usize) -> Result<Image, Error>,
) -> Status {
    let (data, channels, threads) = unsafe {
        (std::slice::from_raw_parts((*file).data, (*file).size), (*(*task).picture).channels, (*task).threads as usize)
    };
    match catch_unwind(|| read(data, channels, threads)) {
        Ok(Ok(image)) => {
            let Image { pixels, width, height, channels } = image;
            unsafe { *out = Decoded { pixels: hold(pixels), width, height, channels } };
            Status::Ok
        }
        Ok(Err(why)) => {
            eprintln!("bench: {why}");
            Status::Failed
        }
        Err(_) => Status::Failed,
    }
}

macro_rules! codec {
    ($symbol:ident, $module:ident, $version:literal, $revision:literal, $most:expr, $read:expr) => {
        codec!($symbol, $module, $version, $revision, $most, $read, u32::MAX);
    };
    ($symbol:ident, $module:ident, $version:literal, $revision:literal, $most:expr, $read:expr, $longest_side:expr) => {
        #[unsafe(no_mangle)]
        #[allow(non_upper_case_globals)]
        pub static $symbol: Codec = {
            unsafe extern "C" fn version() -> *const c_char {
                $version.as_ptr()
            }
            unsafe extern "C" fn write(task: *const Task, out: *mut Bytes) -> Status {
                let picture = unsafe { &*(*task).picture };
                if picture.width.max(picture.height) > $longest_side {
                    return Status::Unsupported;
                }
                unsafe { write_with(task, out, $module::write) }
            }
            let (write_most, read_most) = $most;
            let (reader, read): Reader = $read;
            Codec { version, reader, revision: $revision, write_most, read_most, load: None, write, read }
        };
    };
}

macro_rules! reader {
    ($module:ident) => {{
        unsafe extern "C" fn read(task: *const Task, file: *const Bytes, out: *mut Decoded) -> Status {
            unsafe { read_with(task, file, out, $module::read) }
        }
        (None, read as Read)
    }};
}

/// The threads that a writer and a reader can use.
const FREE: (u32, u32) = (0, 0);
const SERIAL_READER: (u32, u32) = (0, 1);
const SERIAL: (u32, u32) = (1, 1);

/// The version of a shared reader, none for one of the codec's own, and the reader.
type Reader = (Option<unsafe extern "C" fn() -> *const c_char>, Read);
const LIBJXL: Reader = (Some(bench_jxl_reader), bench_read_jxl);
const LIBSPNG: Reader = (Some(bench_png_reader), bench_read_png);

codec!(bench_zune_jpegxl, zune, c"0.5.5", 2, FREE, LIBJXL);
codec!(bench_jxl_encoder, imazen_jxl, c"0.4.1", 1, FREE, LIBJXL);
codec!(bench_jpxl, liminal_jxl, c"0.5.0", 1, FREE, LIBJXL);
codec!(bench_jixel_fast, jixel_fast, c"0.6.0", 1, FREE, LIBJXL);
codec!(bench_jixel, jixel_lossless, c"0.6.0", 1, FREE, LIBJXL);
codec!(bench_mtpng, parallel_png, c"0.4.1", 3, SERIAL_READER, LIBSPNG);
codec!(bench_image_png, image_png, c"0.18.1", 3, SERIAL, reader!(image_png));
codec!(bench_pnjet, tile_png, c"0.2.2", 1, SERIAL, reader!(tile_png));
codec!(bench_zenpng, imazen_png, c"0.2.1", 3, FREE, reader!(imazen_png));
codec!(bench_zenwebp, imazen_webp, c"0.5.2", 1, SERIAL, reader!(imazen_webp), 16383);

/// Whether chunks fill the file to its last byte and the last one is IEND. Not every
/// decoder asks for that.
fn is_whole_png(data: &[u8]) -> bool {
    let mut at = 8;
    while let Some(head) = data.get(at..at + 8) {
        let length = u32::from_be_bytes([head[0], head[1], head[2], head[3]]) as usize;
        at += 12 + length;
        if &head[4..] == b"IEND" {
            return at == data.len() && data.ends_with(&[0xAE, 0x42, 0x60, 0x82]);
        }
    }
    false
}

/// Beside one thread more than it is told, the encoder keeps that of the caller busy, which starts them. With none it
/// stays on the thread of the caller.
mod zune {
    use super::*;
    use zune_core::{bit_depth::BitDepth, colorspace::ColorSpace, options::EncoderOptions};

    pub fn write(job: &Job) -> Result<Vec<u8>, Error> {
        let space = if job.channels == 4 { ColorSpace::RGBA } else { ColorSpace::RGB };
        let options = EncoderOptions::new(job.width as usize, job.height as usize, space, BitDepth::Eight)
            .set_num_threads(job.threads.saturating_sub(2) as u8)
            .set_effort(job.level as u8);
        let mut out = Vec::new();
        zune_jpegxl::JxlSimpleEncoder::new(job.pixels, options)
            .encode(&mut out)
            .map_err(|e| format!("zune-jpegxl: {e:?}"))?;
        Ok(out)
    }
}

mod imazen_jxl {
    use super::*;
    use jxl_encoder::{LosslessConfig, PixelLayout};

    pub fn write(job: &Job) -> Result<Vec<u8>, Error> {
        let layout = if job.channels == 4 { PixelLayout::Rgba8 } else { PixelLayout::Rgb8 };
        // The level is the effort, and 100 more for files that are fast to decode.
        let config = LosslessConfig::new().with_effort((job.level % 100) as u8).with_threads(job.threads);
        let config = if job.level >= 100 { config.with_fast_decode() } else { config };
        config.encode(job.pixels, job.width, job.height, layout).map_err(|e| format!("jxl-encoder: {e}").into())
    }
}

mod liminal_jxl {
    use super::*;

    pub fn write(job: &Job) -> Result<Vec<u8>, Error> {
        let encoder = jpxl::Encoder::new().with_lossless_effort(job.level as u8)?.with_threads(job.threads)?;
        Ok(match job.channels {
            4 => encoder.encode_rgba8(job.width, job.height, job.pixels)?,
            _ => encoder.encode_rgb8(job.width, job.height, job.pixels)?,
        })
    }
}

mod jixel_fast {
    use super::*;

    pub fn write(job: &Job) -> Result<Vec<u8>, Error> {
        let meta = jixel::FlMeta { num_threads: job.threads, ..Default::default() };
        let (width, height) = (job.width as usize, job.height as usize);
        jixel::encode_fast_lossless(job.pixels, width, height, jixel::ColorSpace::Rgb, job.channels == 4, &meta)
            .map_err(|e| format!("jixel: {e:?}").into())
    }
}

mod jixel_lossless {
    use super::*;
    use jixel::{DecodingSpeed, EncodeConfig, Speed};

    pub fn write(job: &Job) -> Result<Vec<u8>, Error> {
        // The level is the speed of writing, and 10 more for files that are fast to decode.
        let speed = match job.level % 10 {
            0 => Speed::Fastest,
            1 => Speed::Fast,
            2 => Speed::Medium,
            3 => Speed::Slow,
            4 => Speed::ExtraSlow,
            _ => Speed::UltraFast,
        };
        let decoding = if job.level >= 10 { DecodingSpeed::Fastest } else { DecodingSpeed::Slow };
        let config = EncodeConfig::default()
            .with_lossless(true)
            .with_speed(speed)
            .with_decoding_speed(decoding)
            .with_num_threads(job.threads);
        let (width, height) = (job.width as usize, job.height as usize);
        match job.channels {
            4 => jixel::encode_image_with_alpha(job.pixels, width, height, &config),
            _ => jixel::encode_image(job.pixels, width, height, &config),
        }
        .map_err(|e| format!("jixel: {e:?}").into())
    }
}

/// The caller copies rows and writes the file while the pool codes, so the encoder needs two threads at least.
mod parallel_png {
    use super::*;
    use mtpng::{ColorType, CompressionLevel, Header, encoder};

    pub fn write(job: &Job) -> Result<Vec<u8>, Error> {
        let pool = rayon::ThreadPoolBuilder::new().num_threads((job.threads - 1).max(1)).build()?;
        let mut header = Header::new();
        header.set_size(job.width, job.height)?;
        header.set_color(if job.channels == 4 { ColorType::TruecolorAlpha } else { ColorType::Truecolor }, 8)?;
        let mut options = encoder::Options::new();
        options.set_thread_pool(&pool)?;
        options.set_compression_level(match job.level {
            1 => CompressionLevel::Fast,
            6 => CompressionLevel::Default,
            _ => CompressionLevel::High,
        })?;
        let mut encoder = encoder::Encoder::new(Vec::new(), &options);
        encoder.write_header(&header)?;
        encoder.write_image_rows(job.pixels)?;
        Ok(encoder.finish()?)
    }
}

mod image_png {
    use super::*;
    use png::{BitDepth, ColorType, Compression};

    pub fn write(job: &Job) -> Result<Vec<u8>, Error> {
        let mut out = Vec::new();
        let mut encoder = png::Encoder::new(&mut out, job.width, job.height);
        encoder.set_color(if job.channels == 4 { ColorType::Rgba } else { ColorType::Rgb });
        encoder.set_depth(BitDepth::Eight);
        encoder.set_compression(match job.level {
            0 => Compression::Fastest,
            1 => Compression::Fast,
            2 => Compression::Balanced,
            _ => Compression::High,
        });
        let mut writer = encoder.write_header()?;
        writer.write_image_data(job.pixels)?;
        writer.finish()?;
        Ok(out)
    }

    pub fn read(data: &[u8], _: u32, _: usize) -> Result<Image, Error> {
        if !is_whole_png(data) {
            return Err("png: the file ends too early".into());
        }
        let mut decoder = png::Decoder::new(Cursor::new(data));
        decoder.ignore_checksums(false);
        let mut reader = decoder.read_info()?;
        let mut pixels = vec![0; reader.output_buffer_size().ok_or("png: too large")?];
        let info = reader.next_frame(&mut pixels)?;
        reader.finish()?;
        let channels = info.color_type.samples() as u32;
        Ok(Image { pixels, width: info.width, height: info.height, channels })
    }
}

mod tile_png {
    use super::*;

    pub fn write(job: &Job) -> Result<Vec<u8>, Error> {
        let format = if job.channels == 4 { pnjet::Format::Rgba8 } else { pnjet::Format::Rgb8 };
        Ok(pnjet::encode(job.pixels, job.width, job.height, format)?)
    }

    pub fn read(data: &[u8], channels: u32, _: usize) -> Result<Image, Error> {
        let image = pnjet::Decoder::new().with_max_bytes(1 << 32).decode(data)?;
        let (width, height) = (image.width(), image.height());
        Ok(Image { pixels: image.into_pixels(), width, height, channels })
    }
}

mod imazen_png {
    use super::*;
    use enough::Unstoppable;
    use imgref::ImgRef;
    use rgb::FromSlice;
    use zenpng::{Compression, EncodeConfig, PngDecodeConfig};

    pub fn write(job: &Job) -> Result<Vec<u8>, Error> {
        let mut config = EncodeConfig::default()
            .with_compression(match job.level {
                0 => Compression::Fastest,
                1 => Compression::Turbo,
                2 => Compression::Fast,
                3 => Compression::Balanced,
                _ => Compression::Thorough,
            })
            .with_parallel(job.threads > 1)
            .with_preserve_transparent_rgb(true);
        config.max_threads = job.threads;
        let (width, height) = (job.width as usize, job.height as usize);
        match job.channels {
            4 => {
                let image = ImgRef::new(job.pixels.as_rgba(), width, height);
                zenpng::encode_rgba8(image, None, &config, &Unstoppable, &Unstoppable)
            }
            _ => {
                let image = ImgRef::new(job.pixels.as_rgb(), width, height);
                zenpng::encode_rgb8(image, None, &config, &Unstoppable, &Unstoppable)
            }
        }
        .map_err(|e| format!("zenpng: {e}").into())
    }

    /// Checksums are verified, as the other readers of PNG do.
    pub fn read(data: &[u8], _: u32, threads: usize) -> Result<Image, Error> {
        if !is_whole_png(data) {
            return Err("zenpng: the file ends too early".into());
        }
        let config = PngDecodeConfig::strict().with_max_threads(threads);
        let image = zenpng::decode(data, &config, &Unstoppable).map_err(|e| format!("zenpng: {e}"))?.pixels;
        let (width, height, row) = (image.width(), image.height(), image.row_bytes());
        let pixels = image.into_tight_rows().and_then(|tight| tight.into_vec::<u8>());
        let pixels = pixels.map_err(|e| format!("zenpng: {e}"))?;
        Ok(Image { pixels, width, height, channels: row as u32 / width })
    }
}

mod imazen_webp {
    use super::*;
    use zenwebp::{EncodeRequest, LosslessConfig, PixelLayout};

    pub fn write(job: &Job) -> Result<Vec<u8>, Error> {
        let layout = if job.channels == 4 { PixelLayout::Rgba8 } else { PixelLayout::Rgb8 };
        // The level is ten times the quality, which in lossless files is effort, and the method.
        let (quality, method) = ((job.level / 10) as f32, (job.level % 10) as u8);
        let config = LosslessConfig::new().with_method(method).with_quality(quality).with_exact(true);
        EncodeRequest::lossless(&config, job.pixels, layout, job.width, job.height)
            .encode()
            .map_err(|e| format!("zenwebp: {e}").into())
    }

    pub fn read(data: &[u8], channels: u32, _: usize) -> Result<Image, Error> {
        let (pixels, width, height) = match channels {
            4 => zenwebp::oneshot::decode_rgba(data),
            _ => zenwebp::oneshot::decode_rgb(data),
        }
        .map_err(|e| format!("zenwebp: {e}"))?;
        Ok(Image { pixels, width, height, channels })
    }
}
