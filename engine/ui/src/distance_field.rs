//! The distance to a letter's edge, made from the letter's coverage of each pixel.

use plana_core::math::Vec2;

const COVERAGE_PER_LEVEL: f32 = 1.0 / 256.0;
const FULL_COVERAGE: f32 = 255.0 * COVERAGE_PER_LEVEL;
const FAR_PIXELS: f32 = 1.0e6;

/// 128 is the edge of the letter, 255 is the spread inside it, 0 is the spread outside.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct GlyphDistanceField {
    pub levels: Vec<u8>,
    pub width: usize,
    pub height: usize,
}

/// How much of each pixel a letter covers, row by row.
#[derive(Clone, Copy, Debug)]
pub struct GlyphCoverage<'a> {
    pub levels: &'a [u8],
    pub width: usize,
}

impl GlyphDistanceField {
    /// Reaches `spread_pixels` past the coverage on every side.
    pub fn new(coverage: GlyphCoverage, spread_pixels: usize) -> Self {
        DistanceTransform::new(coverage, spread_pixels).encode(spread_pixels)
    }
}

#[derive(Clone, Copy)]
struct NearestEdge {
    offset: Vec2,
    distance: f32,
}

/// Where the edge crosses a partly covered pixel: a straight edge across the gradient that leaves this much covered.
fn distance_to_edge(direction: Vec2, coverage: f32) -> f32 {
    let major = direction.x.abs().max(direction.y.abs());
    let minor = direction.x.abs().min(direction.y.abs());
    if minor == 0.0 {
        return 0.5 - coverage;
    }
    let corner_coverage = minor / major * 0.5;
    if coverage < corner_coverage {
        f32::midpoint(major, minor) - (2.0 * major * minor * coverage).sqrt()
    } else if coverage > 1.0 - corner_coverage {
        (2.0 * major * minor * (1.0 - coverage)).sqrt() - f32::midpoint(major, minor)
    } else {
        (0.5 - coverage) * major
    }
}

/// The anti-aliased Euclidean distance transform of Gustavson and Strand (2011).
struct DistanceTransform {
    width: usize,
    height: usize,
    covered: Vec<f32>,
    edges: Vec<NearestEdge>,
}

impl DistanceTransform {
    fn new(source: GlyphCoverage, spread_pixels: usize) -> Self {
        let width = source.width + 2 * spread_pixels;
        let height = source.levels.len() / source.width.max(1) + 2 * spread_pixels;
        let mut covered = vec![0.0; width * height];
        let rows = covered.chunks_exact_mut(width).skip(spread_pixels);
        for (row, levels) in rows.zip(source.levels.chunks_exact(source.width.max(1))) {
            for (pixel, level) in row[spread_pixels..].iter_mut().zip(levels) {
                *pixel = f32::from(*level) * COVERAGE_PER_LEVEL;
            }
        }
        let far = NearestEdge {
            offset: Vec2::new(FAR_PIXELS, 0.0),
            distance: FAR_PIXELS,
        };
        let mut transform = Self {
            width,
            height,
            edges: vec![far; covered.len()],
            covered,
        };
        transform.find_edge_pixels();
        transform.spread_edges();
        transform
    }

    fn encode(&self, spread_pixels: usize) -> GlyphDistanceField {
        let levels_per_pixel = 128.0 / spread_pixels as f32;
        let level = |(covered, edge): (&f32, &NearestEdge)| {
            let levels = (edge.distance * levels_per_pixel).floor();
            let signed = if *covered < 0.5 { -levels } else { levels };
            (128.0 + signed).clamp(0.0, 255.0) as u8
        };
        GlyphDistanceField {
            levels: self.covered.iter().zip(&self.edges).map(level).collect(),
            width: self.width,
            height: self.height,
        }
    }

    fn is_edge(&self, at: usize) -> bool {
        let coverage = self.covered[at];
        if coverage < FULL_COVERAGE {
            return coverage > 0.0;
        }
        [at - self.width, at, at + self.width]
            .iter()
            .any(|&middle| self.covered[middle - 1..=middle + 1].contains(&0.0))
    }

    fn coverage_gradient(&self, at: usize) -> Vec2 {
        let difference = |along: usize, across: usize| {
            let step = |ahead: usize, behind: usize| self.covered[ahead] - self.covered[behind];
            step(at + along - across, at - along - across)
                + std::f32::consts::SQRT_2 * step(at + along, at - along)
                + step(at + along + across, at - along + across)
        };
        Vec2::new(difference(1, self.width), difference(self.width, 1))
    }

    fn find_edge_pixels(&mut self) {
        for y in 1..self.height - 1 {
            for at in y * self.width + 1..(y + 1) * self.width - 1 {
                if !self.is_edge(at) {
                    continue;
                }
                let direction = self.coverage_gradient(at).normalize_or_zero();
                let distance = distance_to_edge(direction, self.covered[at]);
                let has_direction = direction != Vec2::ZERO;
                self.edges[at] = NearestEdge {
                    offset: direction * distance,
                    distance: if has_direction { distance.abs() } else { 0.0 },
                };
            }
        }
    }

    fn take_from_neighbor(&mut self, at: usize, neighbor: usize, step: Vec2) {
        let neighbor = self.edges[neighbor];
        if neighbor.distance - 1.0 >= self.edges[at].distance {
            return;
        }
        let offset = neighbor.offset + step;
        let distance = offset.length();
        if distance < self.edges[at].distance {
            self.edges[at] = NearestEdge { offset, distance };
        }
    }

    /// `next_y` is the row above or below, which already has its distances.
    fn spread_row_from(&mut self, y: usize, next_y: usize) {
        let (row, next_row) = (y * self.width, next_y * self.width);
        let step_y = next_y as f32 - y as f32;
        for x in 1..self.width - 1 {
            for (step_x, next_x) in [(-1.0, x - 1), (0.0, x), (1.0, x + 1)] {
                self.take_from_neighbor(row + x, next_row + next_x, Vec2::new(step_x, step_y));
            }
            self.take_from_neighbor(row + x, row + x - 1, Vec2::new(-1.0, 0.0));
        }
        for x in (0..self.width - 1).rev() {
            self.take_from_neighbor(row + x, row + x + 1, Vec2::new(1.0, 0.0));
        }
    }

    fn spread_edges(&mut self) {
        for y in 1..self.height {
            self.spread_row_from(y, y - 1);
        }
        for y in (0..self.height - 1).rev() {
            self.spread_row_from(y, y + 1);
        }
    }
}
