//! What the readers written in Rust share: arguments, raw pictures, comparison and one line for each file.

mod header;

use std::ffi::{CStr, c_char};
use std::fmt::Display;
use std::process::ExitCode;
use std::time::Instant;

const HEADER_SIZE: usize = 16;

/// Pixels as a decoder gives them: rows without padding, 1 to 4 channels of 8 bits.
pub struct Decoded {
    pub pixels: Vec<u8>,
    pub width: usize,
    pub height: usize,
    pub channels: usize,
}

unsafe extern "C" {
    fn bench_boxes_check(data: *const u8, size: usize) -> *const c_char;
}

/// The check of the boxes in boxes.h, which all readers share.
fn check_boxes(data: &[u8]) -> Result<(), String> {
    let why = unsafe { bench_boxes_check(data.as_ptr(), data.len()) };
    if why.is_null() {
        return Ok(());
    }
    Err(unsafe { CStr::from_ptr(why) }.to_string_lossy().into_owned())
}

struct Options {
    runs: usize,
    threads: usize,
    pairs: Vec<(String, String)>,
}

fn parse_options() -> Option<Options> {
    let mut options = Options { runs: 1, threads: 1, pairs: Vec::new() };
    let mut paths = Vec::new();
    let mut args = std::env::args().skip(1);
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "-n" => options.runs = args.next()?.parse().ok().filter(|n| (1..=1024).contains(n))?,
            "-t" => options.threads = args.next()?.parse().ok().filter(|n| (1..=1024).contains(n))?,
            "-l" => {
                let list = std::fs::read_to_string(args.next()?).ok()?;
                for line in list.lines().filter(|line| !line.is_empty()) {
                    let (file, raw) = line.split_once('\t')?;
                    options.pairs.push((file.to_string(), raw.to_string()));
                }
            }
            _ => paths.push(arg),
        }
    }
    if paths.len() % 2 != 0 {
        return None;
    }
    options.pairs.extend(paths.chunks_exact(2).map(|pair| (pair[0].clone(), pair[1].clone())));
    (!options.pairs.is_empty()).then_some(options)
}

fn load_raw(path: &str) -> Result<Decoded, String> {
    let mut data = std::fs::read(path).map_err(|e| format!("cannot open the raw picture: {e}"))?;
    if data.len() < HEADER_SIZE || &data[..4] != b"TPIC" {
        return Err("not a raw picture file".to_string());
    }
    let field = |at: usize| u32::from_le_bytes([data[at], data[at + 1], data[at + 2], data[at + 3]]) as usize;
    let (width, height, channels) = (field(4), field(8), field(12));
    let size = width.checked_mul(height).and_then(|n| n.checked_mul(channels));
    if !(3..=4).contains(&channels) || size == Some(0) || size != Some(data.len() - HEADER_SIZE) {
        return Err(format!("header says {width} x {height} with {channels} channels, which does not fit the file"));
    }
    data.drain(..HEADER_SIZE);
    Ok(Decoded { pixels: data, width, height, channels })
}

/// Grey stands for three equal samples and a missing alpha for 255.
fn pixel(p: &[u8]) -> [u8; 4] {
    match *p {
        [v] => [v, v, v, 255],
        [v, a] => [v, v, v, a],
        [r, g, b] => [r, g, b, 255],
        [r, g, b, a] => [r, g, b, a],
        _ => unreachable!("1 to 4 channels"),
    }
}

fn compare(want: &Decoded, got: &Decoded) -> Result<(), String> {
    if (got.width, got.height) != (want.width, want.height) {
        return Err(format!(
            "the size is {} x {} and should be {} x {}",
            got.width, got.height, want.width, want.height
        ));
    }
    if got.pixels.len() != got.width * got.height * got.channels || !(1..=4).contains(&got.channels) {
        return Err(format!("the reader gave {} bytes with {} channels", got.pixels.len(), got.channels));
    }
    if got.channels == want.channels && got.pixels == want.pixels {
        return Ok(());
    }
    let pairs = want.pixels.chunks_exact(want.channels).zip(got.pixels.chunks_exact(got.channels));
    for (i, (want_pixel, got_pixel)) in pairs.enumerate() {
        let (a, b) = (pixel(want_pixel), pixel(got_pixel));
        if a != b {
            return Err(format!(
                "pixel x={} y={} is {},{},{},{} and should be {},{},{},{}",
                i % want.width,
                i / want.width,
                b[0],
                b[1],
                b[2],
                b[3],
                a[0],
                a[1],
                a[2],
                a[3]
            ));
        }
    }
    Ok(())
}

/// Runs `decode(file, threads)` on every pair of the command line and prints one line for each. Outside the clock, the
/// boxes and the header can refuse a file for what its pixels do not show.
pub fn run<E: Display>(name: &str, decode: impl Fn(&[u8], usize) -> Result<Decoded, E>) -> ExitCode {
    let Some(options) = parse_options() else {
        eprintln!("usage: {} [-n runs] [-t threads] [-l list]... [file.jxl picture.raw]...", name);
        return ExitCode::from(2);
    };
    let check = |file: &str, raw: &str| -> Result<f64, String> {
        let want = load_raw(raw)?;
        let data = std::fs::read(file).map_err(|e| format!("cannot open the file: {e}"))?;
        check_boxes(&data)?;
        header::check(&data).map_err(|e| format!("the header: {e}"))?;
        let mut best = f64::INFINITY;
        for _ in 0..options.runs {
            let start = Instant::now();
            let got = decode(&data, options.threads).map_err(|e| format!("{name}: {e}"))?;
            best = best.min(start.elapsed().as_secs_f64() * 1e3);
            compare(&want, &got)?;
        }
        Ok(best)
    };
    let mut failed = 0;
    for (file, raw) in &options.pairs {
        match check(file, raw) {
            Ok(best) => println!("OK\t{file}\t{best:.3} ms"),
            Err(why) => {
                failed += 1;
                println!("FAIL\t{file}\t{why}");
            }
        }
    }
    eprintln!("{name}: {} files, {failed} failed", options.pairs.len());
    if failed == 0 { ExitCode::SUCCESS } else { ExitCode::FAILURE }
}
