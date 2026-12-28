//! What the header of a file says about its samples.

use jxl_oxide::image::{BitDepth, ExtraChannelType, ImageMetadata};
use jxl_oxide::{InitializeResult, JxlImage};

type Error = Box<dyn std::error::Error + Send + Sync>;

fn is_8_bits(depth: &BitDepth) -> bool {
    matches!(depth, BitDepth::IntegerSample { bits_per_sample: 8 })
}

/// The comparison is made with 8 bits, where a deeper sample can look right without being so.
fn check_metadata(metadata: &ImageMetadata) -> Result<(), Error> {
    if !is_8_bits(&metadata.bit_depth) {
        return Err("the file does not hold 8-bit integers".into());
    }
    let [alpha] = metadata.ec_info.as_slice() else {
        let none = metadata.ec_info.is_empty();
        return if none { Ok(()) } else { Err("the file holds channels besides colour and alpha".into()) };
    };
    match alpha.ty {
        ExtraChannelType::Alpha { .. } if !is_8_bits(&alpha.bit_depth) => {
            Err("the alpha does not hold 8-bit integers".into())
        }
        ExtraChannelType::Alpha { alpha_associated: true } => Err("the colours are multiplied by the alpha".into()),
        ExtraChannelType::Alpha { .. } => Ok(()),
        _ => Err("the file holds channels besides colour and alpha".into()),
    }
}

/// Reads only the header, with jxl-oxide, since not every decoder tells how deep an alpha is.
pub fn check(data: &[u8]) -> Result<(), Error> {
    let mut image = JxlImage::builder().build_uninit();
    image.feed_bytes(data)?;
    match image.try_init()? {
        InitializeResult::Initialized(image) => check_metadata(&image.image_header().metadata),
        InitializeResult::NeedMoreData(_) => Err("the file ends too early".into()),
    }
}
