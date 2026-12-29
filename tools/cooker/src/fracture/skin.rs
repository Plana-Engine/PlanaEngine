//! The triangles of the model itself, shared out among the pieces.

use plana_core::math::{DVec3, Vec2, Vec3, Vec4, safe_normalize};

use crate::fracture::pattern::Pattern;
use crate::mesh::RawVertex;

#[derive(Clone, Copy)]
pub struct SkinVertex {
    /// Where the cuts are planes.
    pub bent: DVec3,
    pub raw: RawVertex,
    pub color: Vec4,
    pub uv1: Vec2,
}

impl SkinVertex {
    /// The same for both pieces at a cut, whichever end they ask from.
    fn between(a: &Self, b: &Self, share: f64) -> Self {
        let mix = share as f32;
        let blend = |a: Vec3, b: Vec3| a + (b - a) * mix;
        let normal = blend(a.raw.normal.into(), b.raw.normal.into());
        let [ax, ay, az, side] = a.raw.tangent;
        let [bx, by, bz, _] = b.raw.tangent;
        let tangent = blend(Vec3::new(ax, ay, az), Vec3::new(bx, by, bz));
        let tangent = safe_normalize(tangent, Vec3::X);
        let uv0 = Vec2::from(a.raw.uv0).lerp(b.raw.uv0.into(), mix);
        Self {
            bent: a.bent + (b.bent - a.bent) * share,
            raw: RawVertex {
                position: blend(a.raw.position.into(), b.raw.position.into()).to_array(),
                normal: safe_normalize(normal, Vec3::Y).to_array(),
                tangent: [tangent.x, tangent.y, tangent.z, side],
                uv0: uv0.to_array(),
            },
            color: a.color.lerp(b.color, mix),
            uv1: a.uv1.lerp(b.uv1, mix),
        }
    }
}

#[derive(Clone, Copy)]
pub struct SkinTriangle {
    pub corners: [SkinVertex; 3],
    /// In the list of all parts of the model.
    pub part: usize,
}

/// The plane halfway between two seeds. What lies behind it, seen from the first, is the other's.
#[derive(Clone, Copy)]
pub struct CutPlane {
    pub normal: DVec3,
    pub offset: f64,
}

impl CutPlane {
    pub fn between(own: DVec3, other: DVec3) -> Self {
        let normal = (other - own).normalize();
        Self {
            normal,
            offset: normal.dot((own + other) * 0.5),
        }
    }
    pub fn height(&self, bent: DVec3) -> f64 {
        self.normal.dot(bent) - self.offset
    }
}

pub fn nearest_seed(seeds: &[DVec3], bent: DVec3) -> usize {
    let nearer = |&a: &usize, &b: &usize| {
        let distance = |seed: usize| seeds[seed].distance_squared(bent);
        distance(a).total_cmp(&distance(b))
    };
    (0..seeds.len()).min_by(nearer).unwrap_or(0)
}

/// Splits the edges that cross a cut until they are short, so that they follow its bends. Both triangles at an edge
/// split it at the same point.
fn split_at_cuts(
    triangle: &SkinTriangle,
    seeds: &[DVec3],
    pattern: &Pattern,
    out: &mut Vec<SkinTriangle>,
) {
    /// Halves a triangle of several meters down to centimeters along each of its edges.
    const MOST_SPLITS: u32 = 24;
    let length = |a: &SkinVertex, b: &SkinVertex| {
        let [a, b] = [a, b].map(|end| pattern.stretch(Vec3::from(end.raw.position).as_dvec3()));
        a.distance(b)
    };
    let middle = |a: &SkinVertex, b: &SkinVertex| {
        let mut middle = SkinVertex::between(a, b, 0.5);
        middle.bent = pattern.bend(Vec3::from(middle.raw.position).as_dvec3());
        middle
    };
    let is_long = |a: &SkinVertex, b: &SkinVertex| {
        // Bent, a straight edge can leave the room of its two ends and come back.
        length(a, b) > pattern.finest_edge_m()
            && [b.bent, middle(a, b).bent]
                .iter()
                .any(|&bent| nearest_seed(seeds, bent) != nearest_seed(seeds, a.bent))
    };
    let mut waiting = vec![(triangle.corners, 0)];
    while let Some(([a, b, c], splits)) = waiting.pop() {
        let edges = [[a, b, c], [b, c, a], [c, a, b]];
        let long = edges
            .iter()
            .filter(|[a, b, _]| splits < MOST_SPLITS && is_long(a, b));
        let longest = long.max_by(|[a, b, _], [c, d, _]| length(a, b).total_cmp(&length(c, d)));
        match longest {
            Some([a, b, c]) => {
                let middle = middle(a, b);
                let halves = [[*a, middle, *c], [middle, *b, *c]];
                waiting.extend(halves.map(|half| (half, splits + 1)));
            }
            None => out.push(SkinTriangle {
                corners: [a, b, c],
                part: triangle.part,
            }),
        }
    }
}

/// The part of a triangle in front of the plane.
fn clip(corners: &[SkinVertex], plane: &CutPlane) -> Vec<SkinVertex> {
    let mut kept = Vec::with_capacity(corners.len() + 1);
    for (index, corner) in corners.iter().enumerate() {
        let next = &corners[(index + 1) % corners.len()];
        let (here, there) = (plane.height(corner.bent), plane.height(next.bent));
        if here <= 0.0 {
            kept.push(*corner);
        }
        if (here <= 0.0) != (there <= 0.0) {
            kept.push(if here <= 0.0 {
                SkinVertex::between(corner, next, here / (here - there))
            } else {
                SkinVertex::between(next, corner, there / (there - here))
            });
        }
    }
    kept
}

/// The triangles of each piece.
pub fn share_out(
    triangles: &[SkinTriangle],
    seeds: &[DVec3],
    pattern: &Pattern,
) -> Vec<Vec<SkinTriangle>> {
    let mut pieces = vec![Vec::new(); seeds.len()];
    let mut split = Vec::new();
    for triangle in triangles {
        split_at_cuts(triangle, seeds, pattern, &mut split);
    }
    for triangle in split {
        let nearest = triangle
            .corners
            .map(|corner| nearest_seed(seeds, corner.bent));
        // The room of a seed is convex.
        if nearest[0] == nearest[1] && nearest[1] == nearest[2] {
            pieces[nearest[0]].push(triangle);
            continue;
        }
        let [a, b, c] = triangle.corners.map(|corner| corner.bent);
        let middle = (a + b + c) / 3.0;
        let radius = [a, b, c].map(|corner| corner.distance(middle));
        let radius = radius.into_iter().fold(0.0, f64::max);
        let closest = seeds[nearest_seed(seeds, middle)].distance(middle);
        let is_near = |seed: &usize| seeds[*seed].distance(middle) <= closest + 2.0 * radius;
        let near: Vec<usize> = (0..seeds.len()).filter(is_near).collect();
        for &own in &near {
            let mut kept = triangle.corners.to_vec();
            for &other in near.iter().filter(|other| **other != own) {
                kept = clip(&kept, &CutPlane::between(seeds[own], seeds[other]));
            }
            for index in 2..kept.len() {
                pieces[own].push(SkinTriangle {
                    corners: [kept[0], kept[index - 1], kept[index]],
                    part: triangle.part,
                });
            }
        }
    }
    pieces
}
