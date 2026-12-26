use std::sync::LazyLock;

pub fn to_linear(encoded: f32) -> f32 {
    if encoded <= 0.04045 { encoded / 12.92 } else { ((encoded + 0.055) / 1.055).powf(2.4) }
}

pub fn from_linear(linear: f32) -> f32 {
    if linear <= 0.003_130_8 { linear * 12.92 } else { 1.055 * linear.powf(1.0 / 2.4) - 0.055 }
}

pub fn byte_to_linear(encoded: u8) -> f32 {
    static LINEAR_VALUES: LazyLock<[f32; 256]> =
        LazyLock::new(|| std::array::from_fn(|byte| to_linear(byte as f32 / 255.0)));
    LINEAR_VALUES[usize::from(encoded)]
}

const CELL_COUNT: usize = 4096;

struct StepTable {
    /// The smallest value that encodes to each byte.
    smallest_linear: [f32; 257],
    byte_at_cell: Vec<u8>,
}

#[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
fn encode(linear: f32) -> u8 {
    (from_linear(linear) * 255.0).round() as u8
}

static STEPS: LazyLock<StepTable> = LazyLock::new(|| {
    let mut smallest_linear = [0.0; 257];
    for (byte, smallest) in (0..=255_u8).zip(&mut smallest_linear).skip(1) {
        let (mut below, mut reached) = (0_u32, 1.0_f32.to_bits());
        while reached - below > 1 {
            let middle = below + (reached - below) / 2;
            if encode(f32::from_bits(middle)) >= byte {
                reached = middle;
            } else {
                below = middle;
            }
        }
        *smallest = f32::from_bits(reached);
    }
    smallest_linear[256] = f32::INFINITY;
    StepTable {
        smallest_linear,
        byte_at_cell: (0..=CELL_COUNT).map(|cell| encode(cell as f32 / CELL_COUNT as f32)).collect(),
    }
});

/// Encodes without a power per call: the byte is how many of the steps of the rounded curve the value reaches.
#[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
pub fn linear_to_byte(linear: f32) -> u8 {
    let clamped = if linear > 0.0 { linear.min(1.0) } else { 0.0 };
    let mut byte = STEPS.byte_at_cell[(clamped * CELL_COUNT as f32) as usize];
    while clamped >= STEPS.smallest_linear[usize::from(byte) + 1] {
        byte += 1;
    }
    byte
}
