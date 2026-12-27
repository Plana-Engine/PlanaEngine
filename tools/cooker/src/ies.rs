//! Reads IES light profiles and bakes them into an image.

use crate::texture::{DecodedImage, Pixels};
use plana_core::bail;
use plana_core::error::{Error, Result};
use plana_core::math;

const BAKED_VERTICAL_TEXELS: u32 = 128;
const BAKED_HORIZONTAL_TEXELS: u32 = 64;
const PHOTOMETRIC_TYPE_C: f32 = 1.0;

#[derive(Clone, Debug, Default)]
pub struct IesProfile {
    pub vertical_angles_deg: Vec<f32>,
    pub horizontal_angles_deg: Vec<f32>,
    /// All vertical angles of the first horizontal angle, then of the next.
    pub candela: Vec<f32>,
}

/// How much of the text's start is one number. A plus sign or a space before it is not part of one.
fn number_length(text: &str) -> usize {
    let bytes = text.as_bytes();
    let digits = |at: usize| {
        bytes[at.min(bytes.len())..]
            .iter()
            .take_while(|byte| byte.is_ascii_digit())
            .count()
    };
    let sign = usize::from(bytes.first() == Some(&b'-'));
    let starts_with = |name: &str| {
        bytes[sign..]
            .get(..name.len())
            .is_some_and(|b| b.eq_ignore_ascii_case(name.as_bytes()))
    };
    if let Some(name) = ["infinity", "inf", "nan"]
        .into_iter()
        .find(|name| starts_with(name))
    {
        return sign + name.len();
    }
    let whole = digits(sign);
    let mut end = sign + whole;
    let mut fraction = 0;
    if bytes.get(end) == Some(&b'.') {
        fraction = digits(end + 1);
        end += usize::from(whole + fraction > 0) + fraction;
    }
    if whole + fraction == 0 {
        return 0;
    }
    if bytes
        .get(end)
        .is_some_and(|byte| byte.eq_ignore_ascii_case(&b'e'))
    {
        let exponent_sign =
            usize::from(bytes.get(end + 1).is_some_and(|byte| b"+-".contains(byte)));
        let exponent = digits(end + 1 + exponent_sign);
        if exponent > 0 {
            end += 1 + exponent_sign + exponent;
        }
    }
    end
}

struct Numbers<'a>(&'a str);

impl Numbers<'_> {
    fn next(&mut self) -> Option<f32> {
        self.0 = self.0.trim_start_matches([' ', '\t', '\r', '\n', ',']);
        let (number, rest) = self.0.split_at(number_length(self.0));
        let value: f32 = number.parse().ok()?;
        let digits = number.split(['e', 'E']).next().unwrap_or_default();
        let too_small = value == 0.0 && digits.contains(|letter| ('1'..='9').contains(&letter));
        if !value.is_finite() || too_small {
            return None;
        }
        self.0 = rest;
        Some(value)
    }

    /// How many numbers a list holds; nothing when the text is too short to hold that many.
    fn to_count(&self, value: f32) -> Option<usize> {
        (value >= 0.0 && value <= self.0.len() as f32).then_some(value as usize)
    }

    fn read(&mut self, count: usize) -> Option<Vec<f32>> {
        (0..count).map(|_| self.next()).collect()
    }
}

/// Where `value` lies in the ascending angles: the angle below it and how far it is to the next one.
fn find_angle_span(angles: &[f32], value: f32) -> (usize, f32) {
    if angles.len() == 1 || value <= angles[0] {
        return (0, 0.0);
    }
    if value >= angles[angles.len() - 1] {
        return (angles.len() - 1, 0.0);
    }
    let index = angles.partition_point(|&angle| angle <= value) - 1;
    let span = angles[index + 1] - angles[index];
    (
        index,
        if span > 0.0 {
            (value - angles[index]) / span
        } else {
            0.0
        },
    )
}

fn fold_horizontal_angle(profile: &IesProfile, horizontal_deg: f32) -> f32 {
    let first = profile.horizontal_angles_deg[0];
    let last = profile.horizontal_angles_deg[profile.horizontal_angles_deg.len() - 1];
    let angle = horizontal_deg - 360.0 * (horizontal_deg / 360.0).floor();
    if last <= 90.0 {
        let angle = angle % 180.0;
        return if angle > 90.0 { 180.0 - angle } else { angle };
    }
    #[allow(clippy::float_cmp)] // files write these two angles exactly
    if first == 90.0 && last == 270.0 {
        return match angle {
            angle if angle < 90.0 => 180.0 - angle,
            angle if angle > 270.0 => 540.0 - angle,
            angle => angle,
        };
    }
    if last <= 180.0 && angle > 180.0 {
        360.0 - angle
    } else {
        angle
    }
}

fn sample_vertical_column(
    profile: &IesProfile,
    horizontal: usize,
    vertical: usize,
    blend: f32,
) -> f32 {
    let count = profile.vertical_angles_deg.len();
    let low = profile.candela[horizontal * count + vertical];
    let high = profile.candela[horizontal * count + (vertical + 1).min(count - 1)];
    low + (high - low) * blend
}

/// Reads the lamp tilt block that TILT=INCLUDE puts before the header; the bake does not use it.
fn skip_tilt(tilt: &str, numbers: &mut Numbers) -> Result<()> {
    match tilt {
        "NONE" => Ok(()),
        "INCLUDE" => {
            let _geometry = numbers.next();
            let pairs = numbers
                .next()
                .and_then(|count| numbers.to_count(count))
                .and_then(|count| numbers.read(count * 2));
            if pairs.is_none() {
                bail!("IES profile: TILT=INCLUDE data is cut short");
            }
            Ok(())
        }
        _ => bail!("IES profile: TILT={tilt} names a separate tilt file, which is not read"),
    }
}

pub fn parse_ies_profile(text: &str) -> Result<IesProfile> {
    let Some((_, tilt)) = text.split_once("TILT=") else {
        bail!("IES profile: no TILT= line");
    };
    let Some((tilt, numbers)) = tilt.split_once('\n') else {
        bail!("IES profile: nothing after the TILT= line");
    };
    let mut numbers = Numbers(numbers);
    skip_tilt(tilt.trim_end_matches(['\r', ' ']), &mut numbers)?;
    let Some(header) = numbers.read(13) else {
        bail!("IES profile: the header numbers after TILT are cut short");
    };
    let candela_multiplier = header[2];
    let photometric_type = header[5];
    #[allow(clippy::float_cmp)] // a whole number in the file
    if photometric_type != PHOTOMETRIC_TYPE_C {
        bail!("IES profile: photometric type {photometric_type} is not supported (only type C, 1)");
    }
    let vertical = numbers.to_count(header[3]).filter(|&count| count >= 2);
    let horizontal = numbers.to_count(header[4]).filter(|&count| count >= 1);
    let Some((vertical, horizontal)) = vertical.zip(horizontal) else {
        bail!(
            "IES profile: {} vertical and {} horizontal angles; needs at least 2 and 1, and all of them in the file",
            header[3],
            header[4]
        );
    };
    let cut_short = || Error::invalid("IES profile: the angle or candela lists are cut short");
    let mut profile = IesProfile {
        vertical_angles_deg: numbers.read(vertical).ok_or_else(cut_short)?,
        horizontal_angles_deg: numbers.read(horizontal).ok_or_else(cut_short)?,
        candela: numbers.read(vertical * horizontal).ok_or_else(cut_short)?,
    };
    if !profile.vertical_angles_deg.is_sorted() || !profile.horizontal_angles_deg.is_sorted() {
        bail!("IES profile: angles must be listed in ascending order");
    }
    for candela in &mut profile.candela {
        *candela = math::max(*candela * candela_multiplier, 0.0);
    }
    if peak(&profile) <= 0.0 {
        bail!("IES profile: every candela value is zero");
    }
    Ok(profile)
}

fn peak(profile: &IesProfile) -> f32 {
    profile.candela.iter().copied().fold(0.0, f32::max)
}

pub fn sample_ies_profile(profile: &IesProfile, vertical_deg: f32, horizontal_deg: f32) -> f32 {
    let angles = &profile.vertical_angles_deg;
    if vertical_deg < angles[0] || vertical_deg > angles[angles.len() - 1] {
        return 0.0;
    }
    let (vertical, vertical_blend) = find_angle_span(angles, vertical_deg);
    let (horizontal, horizontal_blend) = find_angle_span(
        &profile.horizontal_angles_deg,
        fold_horizontal_angle(profile, horizontal_deg),
    );
    let next_horizontal = (horizontal + 1).min(profile.horizontal_angles_deg.len() - 1);
    let low = sample_vertical_column(profile, horizontal, vertical, vertical_blend);
    let high = sample_vertical_column(profile, next_horizontal, vertical, vertical_blend);
    low + (high - low) * horizontal_blend
}

pub fn bake_ies_profile_image(profile: &IesProfile) -> DecodedImage {
    let width = BAKED_VERTICAL_TEXELS;
    let height = if profile.horizontal_angles_deg.len() == 1 {
        1
    } else {
        BAKED_HORIZONTAL_TEXELS
    };
    let peak = peak(profile);
    let mut pixels = Vec::with_capacity(width as usize * height as usize * 4);
    for row in 0..height {
        let horizontal_deg = (row as f32 + 0.5) * 360.0 / height as f32;
        for column in 0..width {
            let vertical_deg = (column as f32 + 0.5) * 180.0 / width as f32;
            let value = sample_ies_profile(profile, vertical_deg, horizontal_deg) / peak;
            pixels.extend([value, value, value, 1.0]);
        }
    }
    DecodedImage {
        width,
        height,
        pixels: Pixels::Rgba32F(pixels),
    }
}
