//! A linear color as a person picks it.

use std::fmt::Write as _;

use plana_core::math::{Vec3, Vec4};
use plana_core::srgb;

/// Hue, saturation and value on the screen's scale, and the brightness that multiplies them past white.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct PickedColor {
    /// 0 to 1, as the next three; 0 and 1 are both red.
    pub hue: f32,
    pub saturation: f32,
    pub value: f32,
    pub alpha: f32,
    /// 1 or more.
    pub brightness: f32,
}

impl Default for PickedColor {
    fn default() -> Self {
        Self {
            hue: 0.0,
            saturation: 0.0,
            value: 1.0,
            alpha: 1.0,
            brightness: 1.0,
        }
    }
}

impl PickedColor {
    /// The color on the screen, without its brightness.
    pub fn to_screen(self) -> Vec3 {
        let channel = |turn: f32| {
            let sixths = (self.hue * 6.0 + turn) % 6.0;
            let pure = ((sixths - 3.0).abs() - 1.0).clamp(0.0, 1.0);
            self.value * (1.0 - self.saturation * (1.0 - pure))
        };
        Vec3::new(channel(0.0), channel(4.0), channel(2.0))
    }
    pub fn to_linear(self) -> Vec4 {
        let linear = self.to_screen().to_array().map(srgb::to_linear);
        (Vec3::from(linear) * self.brightness).extend(self.alpha)
    }

    /// The linear color as picked. What it does not tell by itself, the hue of a grey and the saturation of a black, is
    /// that of `self`.
    #[must_use]
    pub fn pick_linear(self, linear: Vec4) -> Self {
        let brightness = brightness_of(linear);
        // The rounding of a written value must not move what the person picked.
        let off = (self.to_linear() - linear).abs();
        if largest_channel(off.truncate()).max(off.w) <= 0.0002 * brightness {
            return self;
        }
        Self {
            alpha: linear.w,
            brightness,
            ..self.pick_screen(show_linear(linear).truncate())
        }
    }
    fn pick_screen(self, shown: Vec3) -> Self {
        let value = largest_channel(shown);
        let mut picked = Self { value, ..self };
        if value <= 0.0 {
            return picked;
        }
        let spread = value - shown.x.min(shown.y).min(shown.z);
        picked.saturation = spread / value;
        if spread <= 0.0 {
            return picked;
        }
        let Vec3 { x: r, y: g, z: b } = shown;
        let sixths = if r >= value {
            ((g - b) / spread).rem_euclid(6.0)
        } else if g >= value {
            2.0 + (b - r) / spread
        } else {
            4.0 + (r - g) / spread
        };
        picked.hue = sixths / 6.0;
        picked
    }

    /// "#ff8000", with two more digits for the alpha.
    pub fn to_hex_text(self, with_alpha: bool) -> String {
        let shown = self.to_screen().extend(self.alpha).to_array();
        let channels = if with_alpha { &shown[..] } else { &shown[..3] };
        let mut text = "#".to_owned();
        for channel in channels {
            let byte = (channel.clamp(0.0, 1.0) * 255.0).round() as u8;
            write!(text, "{byte:02x}").expect("a String takes all text");
        }
        text
    }
    /// `self` with the color that the text names. The text may leave out the '#' and the alpha; "#f80" is short for
    /// "#ff8800".
    pub fn read_hex_text(self, typed: &str) -> Option<Self> {
        let typed = typed.trim();
        let digits = typed.strip_prefix('#').unwrap_or(typed).chars();
        let digits: Option<Vec<u32>> = digits.map(|digit| digit.to_digit(16)).collect();
        let bytes: Vec<u32> = match &digits?[..] {
            digits @ [_, _, _] => digits.iter().map(|digit| digit * 17).collect(),
            digits if [6, 8].contains(&digits.len()) => {
                let pairs = digits.as_chunks::<2>().0.iter();
                pairs.map(|[high, low]| high * 16 + low).collect()
            }
            _ => return None,
        };
        let channel = |place: usize| bytes.get(place).map(|byte| *byte as f32 / 255.0);
        let picked = self.pick_screen(Vec3::new(channel(0)?, channel(1)?, channel(2)?));
        Some(Self {
            alpha: channel(3).unwrap_or(self.alpha),
            ..picked
        })
    }
}

fn largest_channel(color: Vec3) -> f32 {
    color.x.max(color.y).max(color.z)
}
fn brightness_of(linear: Vec4) -> f32 {
    largest_channel(linear.truncate()).max(1.0)
}

/// How a swatch shows a linear color: one brighter than white keeps its hue.
pub fn show_linear(linear: Vec4) -> Vec4 {
    let shown = linear.truncate().max(Vec3::ZERO) / brightness_of(linear);
    let shown = shown.to_array().map(srgb::from_linear);
    Vec3::from(shown).extend(linear.w.clamp(0.0, 1.0))
}
