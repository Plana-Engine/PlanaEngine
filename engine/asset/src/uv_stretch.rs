//! How large the texture of a mesh lies on its surface.

use plana_core::math::{Vec2, Vec3};

/// The part of the surface that may be stretched further: seams and caps, whose texels are smeared anyway.
const IGNORED_SHARE: f32 = 0.02;
const STEPS_PER_DOUBLING: f32 = 4.0;
const SMALLEST_LOG2: f32 = -10.0;
const STEPS: usize = 80;

/// How many meters the texture reaches from one edge to the other, along the direction in which it is stretched most.
fn texture_length_m(corners: [(Vec3, Vec2); 3]) -> f32 {
    let [(origin, uv_origin), first, second] = corners;
    let (edge1, edge2) = (first.0 - origin, second.0 - origin);
    let (uv1, uv2) = (first.1 - uv_origin, second.1 - uv_origin);
    let uv_area = uv1.perp_dot(uv2);
    let along_u = (edge1 * uv2.y - edge2 * uv1.y) / uv_area;
    let along_v = (edge2 * uv1.x - edge1 * uv2.x) / uv_area;
    // The larger singular value of the two.
    let (u, v) = (along_u.length_squared(), along_v.length_squared());
    let shared = along_u.dot(along_v);
    let longest = 0.5 * (u + v + ((u - v).powi(2) + 4.0 * shared * shared).sqrt());
    longest.sqrt()
}

/// How many meters the texture of these triangles reaches from one edge to the other, on nearly all of their surface.
/// `None` for a surface without texture coordinates.
pub fn meters_per_uv(triangles: impl Iterator<Item = [(Vec3, Vec2); 3]>) -> Option<f32> {
    let mut areas = [0.0_f32; STEPS + 1];
    for corners in triangles {
        let [a, b, c] = corners.map(|corner| corner.0);
        let step = (texture_length_m(corners).log2() - SMALLEST_LOG2) * STEPS_PER_DOUBLING;
        // What is infinite or no number, as the coordinates are all the same, counts as stretched beyond measure.
        let step = if step < STEPS as f32 {
            step.max(0.0) as usize
        } else {
            STEPS
        };
        areas[step] += (b - a).cross(c - a).length();
    }
    let ignored = areas.iter().sum::<f32>() * IGNORED_SHARE;
    let mut stretched_more = 0.0;
    let most = areas.iter().enumerate().rev().find(|(_, area)| {
        stretched_more += **area;
        stretched_more > ignored
    });
    let (step, _) = most.filter(|&(step, _)| step < STEPS)?;
    Some(((step + 1) as f32 / STEPS_PER_DOUBLING + SMALLEST_LOG2).exp2())
}
