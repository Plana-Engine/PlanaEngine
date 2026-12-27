use plana_core::AUDIO_SAMPLE_RATE_HZ;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::math::Vec3;

pub const DEFAULT_HEADPHONE_FILTERS: &str = "engine://audio/headphones/ku100.filters";

pub(crate) const TAPS: usize = 64;
pub(crate) const MAX_DELAY_FRAMES: f32 = 48.0;

const MAGIC: [u8; 4] = *b"PHPF";
const HEADER_BYTES: usize = 20;
const DELAY_UNIT: f32 = 1.0 / 256.0;
const TAP_UNIT: f32 = 1.0 / 8192.0;
/// Of a filter in the file: its delay, then its taps.
const BYTES_PER_FILTER: usize = 2 * (1 + TAPS);

/// How the head changes a sound on its way to one ear.
#[derive(Clone, Copy)]
pub(crate) struct EarFilter {
    pub delay_frames: f32,
    pub taps: [f32; TAPS],
}

/// Head-related filters measured around a head: scripts/content/generate_headphone_filters.py makes the file.
pub struct HeadphoneFilters {
    elevation_count: usize,
    azimuth_count: usize,
    /// The left ear's: rows from straight down to straight up, columns around the head. The right ear mirrors them.
    filters: Vec<EarFilter>,
}

impl EarFilter {
    /// Leaves `gain` of the sound as it is.
    fn plain(gain: f32) -> Self {
        let mut taps = [0.0; TAPS];
        taps[0] = gain;
        Self {
            delay_frames: 0.0,
            taps,
        }
    }

    fn add_scaled(&mut self, other: &Self, weight: f32) {
        self.delay_frames += other.delay_frames * weight;
        for (sum, tap) in self.taps.iter_mut().zip(&other.taps) {
            *sum += tap * weight;
        }
    }

    fn read(bytes: &[u8; BYTES_PER_FILTER]) -> Result<Self> {
        let (values, _) = bytes.as_chunks::<2>();
        let value = |index: usize| f32::from(i16::from_le_bytes(values[index]));
        let delay_frames = value(0) * DELAY_UNIT;
        if !(0.0..=MAX_DELAY_FRAMES).contains(&delay_frames) {
            bail!("headphone filter file has a delay out of range");
        }
        Ok(Self {
            delay_frames,
            taps: std::array::from_fn(|tap| value(1 + tap) * TAP_UNIT),
        })
    }
}

impl HeadphoneFilters {
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        let numbers = bytes.get(MAGIC.len()..HEADER_BYTES).map(|numbers| {
            let (numbers, _) = numbers.as_chunks::<4>();
            [0, 1, 2, 3].map(|index| u32::from_le_bytes(numbers[index]))
        });
        let header = numbers.filter(|&[_, taps, elevations, azimuths]| {
            bytes.starts_with(&MAGIC) && taps as usize == TAPS && elevations >= 2 && azimuths > 0
        });
        let Some([sample_rate, _, elevation_count, azimuth_count]) = header else {
            bail!("not a headphone filter file of this engine version");
        };
        if sample_rate != AUDIO_SAMPLE_RATE_HZ {
            return Err(Error::new(
                ErrorCode::Unsupported,
                format!(
                    "headphone filters are for {sample_rate} Hz, the mixer runs at {AUDIO_SAMPLE_RATE_HZ} Hz"
                ),
            ));
        }
        let (filters, rest) = bytes[HEADER_BYTES..].as_chunks::<BYTES_PER_FILTER>();
        let filter_count = u64::from(elevation_count) * u64::from(azimuth_count);
        if !rest.is_empty() || filters.len() as u64 != filter_count {
            bail!("headphone filter file is cut short or too long");
        }
        Ok(Self {
            elevation_count: elevation_count as usize,
            azimuth_count: azimuth_count as usize,
            filters: filters.iter().map(EarFilter::read).collect::<Result<_>>()?,
        })
    }

    /// The filters of the left and the right ear. `direction` is in the listener's axes, 1 long. A shorter one is
    /// inside the head: the head changes the sound less, and at zero not at all.
    pub(crate) fn at(&self, direction: Vec3) -> [EarFilter; 2] {
        let length = direction.length().min(1.0);
        let mut ears = [EarFilter::plain(1.0 - length); 2];
        if length > 0.0 {
            let elevation_deg = direction
                .y
                .atan2(direction.x.hypot(direction.z))
                .to_degrees();
            let azimuth_deg = (-direction.x).atan2(-direction.z).to_degrees();
            ears[0].add_scaled(&self.left_ear_at(azimuth_deg, elevation_deg), length);
            ears[1].add_scaled(&self.left_ear_at(-azimuth_deg, elevation_deg), length);
        }
        ears
    }

    /// `azimuth_deg` turns left from the front, -180 to 180.
    fn left_ear_at(&self, azimuth_deg: f32, elevation_deg: f32) -> EarFilter {
        let row = (elevation_deg + 90.0) / 180.0 * (self.elevation_count - 1) as f32;
        let column = (azimuth_deg + 360.0) / 360.0 * self.azimuth_count as f32;
        let low_row = (row as usize).min(self.elevation_count - 2);
        let low_column = column as usize;
        let row_blend = row - low_row as f32;
        let column_blend = column - low_column as f32;
        let mut blended = EarFilter::plain(0.0);
        for (row, row_weight) in [(low_row, 1.0 - row_blend), (low_row + 1, row_blend)] {
            for (column, column_weight) in [
                (low_column, 1.0 - column_blend),
                (low_column + 1, column_blend),
            ] {
                let index = row * self.azimuth_count + column % self.azimuth_count;
                blended.add_scaled(&self.filters[index], row_weight * column_weight);
            }
        }
        blended
    }
}
