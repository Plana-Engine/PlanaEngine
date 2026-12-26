/// A stream of random numbers that is the same for the same keys.
#[derive(Clone, Copy, Debug, Default)]
pub struct RandomStream {
    state: u64,
}

const STEP: u64 = 0x9E37_79B9_7F4A_7C15;

fn mix(value: u64) -> u64 {
    let value = (value ^ (value >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
    let value = (value ^ (value >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
    value ^ (value >> 31)
}

impl RandomStream {
    pub fn new(state: u64) -> Self {
        Self { state }
    }

    pub fn from_keys(keys: &[u64]) -> Self {
        Self { state: keys.iter().fold(STEP, |mixed, key| mix(mixed ^ key)) }
    }

    pub fn next_u64(&mut self) -> u64 {
        self.state = self.state.wrapping_add(STEP);
        mix(self.state)
    }

    #[allow(clippy::cast_precision_loss)]
    pub fn next_f32(&mut self) -> f32 {
        (self.next_u64() >> 40) as f32 * (1.0 / 16_777_216.0)
    }

    pub fn next_f32_in(&mut self, low: f32, high: f32) -> f32 {
        low + (high - low) * self.next_f32()
    }

    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
    pub fn next_i32_in(&mut self, low: i32, high: i32) -> i32 {
        if high <= low {
            return low;
        }
        let span = (i64::from(high) - i64::from(low) + 1) as u64;
        (i64::from(low) + (self.next_u64() % span) as i64) as i32
    }
}
