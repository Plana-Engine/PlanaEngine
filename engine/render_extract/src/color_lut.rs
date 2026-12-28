//! The lookup table that a camera's color grading names, read from its .cube file.

use plana_core::asset_path::ColorLutPath;
use plana_core::bail;
use plana_core::error::{Result, ResultContext};
use plana_core::files::Files;
use plana_core::math::Vec3;
use plana_render::settings::ColorLut;
use std::sync::Arc;

/// The numbers of `text`, separated by spaces or tabs.
fn parse_numbers<const COUNT: usize>(text: &str) -> Option<[f32; COUNT]> {
    let mut words = text.split_ascii_whitespace();
    let mut numbers = [0.0; COUNT];
    for number in &mut numbers {
        *number = words
            .next()?
            .parse()
            .ok()
            .filter(|value: &f32| value.is_finite())?;
    }
    Some(numbers)
}

fn parse_row(text: &str, what: &str) -> Result<Vec3> {
    let Some(numbers) = parse_numbers::<3>(text) else {
        bail!(".cube LUT {what} needs three numbers: '{text}'");
    };
    Ok(Vec3::from(numbers))
}

/// The size of a .cube file and its colors as a picture, see `ColorLut::strip_rgba8`.
pub fn parse_cube_lut(text: &str) -> Result<(u32, Vec<u8>)> {
    let mut size = 0;
    // Red runs fastest, then green, then blue.
    let mut colors = Vec::new();
    for line in text.lines().map(str::trim) {
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        if !line.starts_with(|first: char| first.is_ascii_alphabetic()) {
            colors.push(parse_row(line, "data row")?);
            continue;
        }
        let (keyword, value) = line.split_once([' ', '\t']).unwrap_or((line, ""));
        match keyword {
            "LUT_1D_SIZE" => bail!("1D .cube LUTs are not supported (LUT_3D_SIZE required)"),
            "LUT_3D_SIZE" => {
                size = match value.split_ascii_whitespace().next().map(str::parse) {
                    Some(Ok(size @ 2..=64)) => size,
                    _ => bail!("LUT_3D_SIZE must be an integer within [2, 64]"),
                };
            }
            "DOMAIN_MIN" | "DOMAIN_MAX" => {
                let expected = if keyword == "DOMAIN_MIN" { 0.0 } else { 1.0 };
                if parse_row(value, keyword)? != Vec3::splat(expected) {
                    bail!(
                        "the .cube LUT must take colors from 0 to 1 (DOMAIN_MIN 0 0 0, DOMAIN_MAX 1 1 1)"
                    );
                }
            }
            _ => {}
        }
    }
    if size == 0 {
        bail!("missing LUT_3D_SIZE");
    }
    let edge = size as usize;
    let expected = edge * edge * edge;
    if colors.len() != expected {
        bail!(".cube LUT has {} rows, expected {expected}", colors.len());
    }
    let mut strip = Vec::with_capacity(expected * 4);
    for green in 0..edge {
        for blue in 0..edge {
            for color in &colors[(blue * edge + green) * edge..][..edge] {
                let channels = color
                    .to_array()
                    .map(|value| (value.clamp(0.0, 1.0) * 255.0).round());
                strip.extend(channels.map(|value| value as u8));
                strip.push(255);
            }
        }
    }
    Ok((size, strip))
}

/// The table of the last picture, read again when another file is named or files on disk changed.
#[derive(Default)]
pub struct ColorLutCache {
    path: Option<ColorLutPath>,
    changed_files: u64,
    revision: u64,
    lut: Option<ColorLut>,
}

impl ColorLutCache {
    /// `changed_files` counts how often content on disk was replaced. A file that cannot be used is logged once and
    /// leaves the colors as they are, or as the file had them before.
    pub fn read(
        &mut self,
        files: &dyn Files,
        path: &ColorLutPath,
        changed_files: u64,
    ) -> Option<ColorLut> {
        let is_another = self.path.as_ref() != Some(path);
        if is_another {
            self.path = Some(path.clone());
            self.lut = None;
        }
        if is_another || changed_files != self.changed_files {
            self.changed_files = changed_files;
            match self.load(files, path) {
                Ok(lut) => self.lut = Some(lut),
                Err(error) => log::error!("{path:?}: {error}"),
            }
        }
        self.lut.clone()
    }

    /// The file that was read last.
    pub fn path(&self) -> Option<&ColorLutPath> {
        self.path.as_ref()
    }

    fn load(&mut self, files: &dyn Files, path: &ColorLutPath) -> Result<ColorLut> {
        let bytes = files.read(path.as_str()).context("color grading LUT")?;
        let (size, strip) = parse_cube_lut(&String::from_utf8_lossy(&bytes))?;
        if let Some(lut) = &self.lut
            && lut.size == size
            && *lut.strip_rgba8 == *strip
        {
            return Ok(lut.clone());
        }
        self.revision += 1;
        Ok(ColorLut {
            size,
            revision: self.revision,
            strip_rgba8: Arc::from(strip),
        })
    }
}
