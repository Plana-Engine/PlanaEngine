//! Which mips of the textures the GPU needs: as many as can be seen, and fewer where its memory is too small.

/// Smaller mips always stay, so that a texture that comes into view is never missing.
const LEAST_TEXELS: u32 = 128;
/// So that an object that moves back and forth does not change its textures each time.
const SPARE_DETAIL: f32 = 1.5;
/// How much of the memory has to be free before the textures become sharper again.
const FREE_SHARE_TO_SHARPEN: f64 = 0.1;
const MOST_HALVINGS: u32 = 16;

/// A mip that a texture on the GPU can start with.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct FirstMip {
    pub mip: u32,
    /// Of this mip and all smaller ones.
    pub bytes: u64,
    short_side: u32,
}

/// From the finest to the coarsest.
#[derive(Clone, Debug)]
pub struct MipChoices(Vec<FirstMip>);

impl MipChoices {
    /// `mips`: at least one, the largest first. Compressed textures can only start with whole blocks.
    pub fn new(mips: &[(u32, u32, usize)], (block_width, block_height): (u32, u32)) -> Self {
        let first_mip = |mip: usize| {
            let (width, height, _) = mips[mip];
            FirstMip {
                mip: mip as u32,
                bytes: mips[mip..].iter().map(|(.., bytes)| *bytes as u64).sum(),
                short_side: width.min(height),
            }
        };
        let can_start = |&mip: &usize| {
            let (width, height, _) = mips[mip];
            width.max(height) >= LEAST_TEXELS
                && width.is_multiple_of(block_width)
                && height.is_multiple_of(block_height)
        };
        let smaller = (1..mips.len()).filter(can_start);
        Self(std::iter::once(0).chain(smaller).map(first_mip).collect())
    }

    pub fn coarsest(&self) -> FirstMip {
        self.0[self.0.len() - 1]
    }

    /// The coarsest that has a texel for each of the pixels that one unit of the texture coordinates covers.
    fn needed(&self, pixels_per_uv: f32) -> FirstMip {
        let fine = self.0.iter().rev();
        let mut fine = fine.filter(|first| first.short_side as f32 >= pixels_per_uv);
        fine.next().copied().unwrap_or(self.0[0])
    }

    fn needed_with_less(&self, pixels_per_uv: f32, halvings: u32) -> FirstMip {
        let most = self.0[0].short_side as f32;
        self.needed(pixels_per_uv.min(most) * (-(halvings as f32)).exp2())
    }
}

/// A texture that has its place on the GPU.
#[derive(Clone, Copy)]
pub struct TextureNeed<'a> {
    pub choices: &'a MipChoices,
    /// Of the nearest surface that shows it.
    pub pixels_per_uv: f32,
    pub current: Option<FirstMip>,
    /// Keeps mips that are not needed, for the case that they soon are.
    pub lingers: bool,
}

impl TextureNeed<'_> {
    pub fn has_too_many(&self) -> bool {
        let enough = self.choices.needed(self.pixels_per_uv * SPARE_DETAIL);
        self.current.is_some_and(|current| current.mip < enough.mip)
    }

    fn choose(&self, halvings: u32, lingers: bool) -> FirstMip {
        let needed = self.choices.needed_with_less(self.pixels_per_uv, halvings);
        let pixels_with_spare = self.pixels_per_uv * SPARE_DETAIL;
        let enough = self.choices.needed_with_less(pixels_with_spare, halvings);
        match self.current {
            Some(current) if current.mip > needed.mip => needed,
            Some(current) if current.mip < enough.mip && !lingers => enough,
            Some(current) => current,
            None => needed,
        }
    }
}

/// Decides how sharp the textures are, so that all of them together fit.
#[derive(Debug, Default)]
pub struct DetailPlan {
    /// How often the sides of all textures are halved, as the memory is too small for what can be seen.
    halvings: u32,
}

impl DetailPlan {
    /// For a texture that is needed as sharp as it can be.
    pub fn sharpest(&self, choices: &MipChoices) -> FirstMip {
        choices.needed_with_less(f32::INFINITY, self.halvings)
    }

    /// For each texture the mip that it starts with.
    pub fn choose(&mut self, needs: &[TextureNeed<'_>], available_bytes: u64) -> Vec<FirstMip> {
        let bytes = |chosen: &[FirstMip]| chosen.iter().map(|first| first.bytes).sum::<u64>();
        let choose = |halvings, may_linger: bool| -> Vec<_> {
            let choose = |need: &TextureNeed<'_>| need.choose(halvings, may_linger && need.lingers);
            needs.iter().map(choose).collect()
        };
        if self.halvings == 0 {
            let relaxed = choose(0, true);
            if bytes(&relaxed) <= available_bytes {
                return relaxed;
            }
        }
        let to_sharpen = (available_bytes as f64 * (1.0 - FREE_SHARE_TO_SHARPEN)) as u64;
        let mut halvings = 0;
        loop {
            let chosen = choose(halvings, false);
            let room = if halvings < self.halvings {
                to_sharpen
            } else {
                available_bytes
            };
            if bytes(&chosen) <= room || halvings == MOST_HALVINGS {
                self.halvings = halvings;
                return chosen;
            }
            halvings += 1;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const NO_LIMIT: u64 = u64::MAX;

    /// One byte for each texel.
    fn square(side: u32) -> MipChoices {
        let sides = (0..=side.ilog2()).map(|mip| side >> mip);
        let mips: Vec<_> = sides
            .map(|side| (side, side, (side * side) as usize))
            .collect();
        MipChoices::new(&mips, (4, 4))
    }

    fn need(choices: &MipChoices, pixels_per_uv: f32) -> TextureNeed<'_> {
        TextureNeed {
            choices,
            pixels_per_uv,
            current: None,
            lingers: false,
        }
    }

    fn mips(chosen: &[FirstMip]) -> Vec<u32> {
        chosen.iter().map(|first| first.mip).collect()
    }

    #[test]
    fn a_texture_has_a_texel_for_each_pixel_and_never_less_than_its_smallest_mips() {
        let choices = square(4096);
        let pixels = [f32::INFINITY, 4096.0, 2049.0, 2048.0, 700.0, 3.0, 0.0];
        let needs = pixels.map(|pixels| need(&choices, pixels));
        let chosen = DetailPlan::default().choose(&needs, NO_LIMIT);
        assert_eq!(mips(&chosen), [0, 0, 0, 1, 2, 5, 5]);
        assert_eq!(choices.coarsest().bytes, (128 * 128 * 4 - 1) / 3);
    }

    #[test]
    fn compressed_mips_that_are_no_whole_blocks_are_passed_over() {
        let sizes = [(1000, 500), (500, 250), (250, 125)];
        let choices = MipChoices::new(&sizes.map(|(w, h)| (w, h, 1)), (4, 4));
        assert_eq!(choices.coarsest().mip, 0);
        let uncompressed = MipChoices::new(&sizes.map(|(w, h)| (w, h, 1)), (1, 1));
        assert_eq!(uncompressed.coarsest().mip, 2);
    }

    #[test]
    fn mips_that_are_no_longer_needed_go_after_a_while_but_not_for_a_small_step_back() {
        let choices = square(1024);
        let on_gpu = |pixels, lingers| TextureNeed {
            current: Some(choices.0[0]),
            lingers,
            ..need(&choices, pixels)
        };
        let needs = [
            on_gpu(200.0, true),
            on_gpu(200.0, false),
            on_gpu(500.0, false),
        ];
        assert_eq!(
            mips(&DetailPlan::default().choose(&needs, NO_LIMIT)),
            [0, 1, 0]
        );
        assert!(needs[0].has_too_many() && !needs[2].has_too_many());
    }

    #[test]
    fn too_little_memory_makes_all_textures_coarser_and_leaves_none_out() {
        let choices = square(1024);
        let needs = [f32::INFINITY, 1024.0, 512.0].map(|pixels| need(&choices, pixels));
        let mut plan = DetailPlan::default();
        let all = plan.choose(&needs, NO_LIMIT);
        assert_eq!(mips(&all), [0, 0, 1]);
        let bytes: u64 = all.iter().map(|first| first.bytes).sum();
        assert_eq!(mips(&plan.choose(&needs, bytes - 1)), [1, 1, 2]);
        assert_eq!(plan.sharpest(&choices).mip, 1);
        // Just enough would be too little again with the next texture.
        assert_eq!(mips(&plan.choose(&needs, bytes)), [1, 1, 2]);
        assert_eq!(mips(&plan.choose(&needs, bytes * 2)), [0, 0, 1]);
        assert_eq!(mips(&plan.choose(&needs, 0)), [3, 3, 3]);
    }

    #[test]
    fn what_only_lingers_goes_before_anything_gets_coarser() {
        let choices = square(1024);
        let lingering = TextureNeed {
            current: Some(choices.0[0]),
            lingers: true,
            ..need(&choices, 0.0)
        };
        let needs = [need(&choices, 1024.0), lingering];
        let room = choices.0[0].bytes + choices.coarsest().bytes;
        assert_eq!(mips(&DetailPlan::default().choose(&needs, room)), [0, 3]);
    }
}
