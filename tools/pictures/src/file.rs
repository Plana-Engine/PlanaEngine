//! PNG files, with what the picture was taken of inside them.

use std::fs::File;
use std::io::{BufRead, BufReader, Cursor, Seek};
use std::path::Path;

use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_platform::disk::{path_text, write_file_atomic};
use plana_render::Picture;

/// Names the text of the engine's pictures and videos.
pub const METADATA_KEY: &str = "plana_capture";

pub fn encode_png(picture: &Picture, metadata: Option<&Json>) -> Result<Vec<u8>> {
    let mut bytes = Vec::new();
    write_png(&mut bytes, picture, metadata)
        .map_err(|error| Error::new(ErrorCode::Internal, format!("PNG encoding: {error}")))?;
    Ok(bytes)
}

fn write_png(
    bytes: &mut Vec<u8>,
    picture: &Picture,
    metadata: Option<&Json>,
) -> std::result::Result<(), png::EncodingError> {
    let mut encoder = png::Encoder::new(bytes, picture.width, picture.height);
    encoder.set_color(png::ColorType::Rgba);
    if let Some(metadata) = metadata {
        encoder.add_itxt_chunk(METADATA_KEY.to_owned(), metadata.to_canonical_text())?;
    }
    let mut writer = encoder.write_header()?;
    writer.write_image_data(&picture.rgba8)?;
    writer.finish()
}

pub fn save_png(path: &Path, picture: &Picture, metadata: Option<&Json>) -> Result<()> {
    let bytes = encode_png(picture, metadata).context(path_text(path))?;
    write_file_atomic(path, &bytes)
}

/// A gray picture with 16 bits a pixel, such as the heights of a terrain.
pub fn save_gray16_png(path: &Path, width: u32, pixels: &[u16]) -> Result<()> {
    let mut bytes = Vec::new();
    let height = pixels.len() as u32 / width;
    let mut encoder = png::Encoder::new(&mut bytes, width, height);
    encoder.set_color(png::ColorType::Grayscale);
    encoder.set_depth(png::BitDepth::Sixteen);
    let big_endian: Vec<u8> = pixels.iter().flat_map(|it| it.to_be_bytes()).collect();
    encoder
        .write_header()
        .and_then(|mut writer| writer.write_image_data(&big_endian))
        .map_err(|error| Error::new(ErrorCode::Internal, format!("PNG encoding: {error}")))?;
    write_file_atomic(path, &bytes)
}

fn open_png(path: &Path) -> Result<png::Reader<BufReader<File>>> {
    let file = File::open(path).map_err(|error| {
        let message = format!("'{}' could not be read: {error}", path_text(path));
        Error::new(ErrorCode::IoFailed, message)
    })?;
    start_decoding(BufReader::new(file)).map_err(|error| cannot_decode(path, &error))
}

fn start_decoding<R: BufRead + Seek>(
    source: R,
) -> std::result::Result<png::Reader<R>, png::DecodingError> {
    let mut decoder = png::Decoder::new(source);
    decoder.set_transformations(
        png::Transformations::normalize_to_color8() | png::Transformations::ALPHA,
    );
    decoder.read_info()
}

fn cannot_decode(path: &Path, error: &png::DecodingError) -> Error {
    let message = format!("'{}': {error}", path_text(path));
    Error::invalid(message)
}

pub fn read_png(path: &Path) -> Result<Picture> {
    read_pixels(open_png(path)?).map_err(|error| cannot_decode(path, &error))
}

pub fn decode_png(bytes: &[u8]) -> Result<Picture> {
    start_decoding(Cursor::new(bytes))
        .and_then(read_pixels)
        .map_err(|error| Error::invalid(format!("PNG: {error}")))
}

fn read_pixels<R: BufRead + Seek>(
    mut reader: png::Reader<R>,
) -> std::result::Result<Picture, png::DecodingError> {
    let size = reader.output_buffer_size();
    let mut pixels = vec![0; size.ok_or(png::DecodingError::LimitsExceeded)?];
    let info = reader.next_frame(&mut pixels)?;
    let rgba8 = if info.color_type == png::ColorType::GrayscaleAlpha {
        let gray = pixels.as_chunks::<2>().0.iter();
        gray.flat_map(|&[gray, alpha]| [gray, gray, gray, alpha])
            .collect()
    } else {
        pixels
    };
    Ok(Picture {
        width: info.width,
        height: info.height,
        rgba8,
    })
}

/// `None` in a PNG that the engine did not save.
pub fn read_png_metadata(path: &Path) -> Result<Option<String>> {
    let mut reader = open_png(path)?;
    reader
        .finish()
        .map_err(|error| cannot_decode(path, &error))?;
    let mut texts = reader.info().utf8_text.iter();
    texts
        .find(|chunk| chunk.keyword == METADATA_KEY)
        .map(png::text_metadata::ITXtChunk::get_text)
        .transpose()
        .map_err(|error| cannot_decode(path, &error))
}
