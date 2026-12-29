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

#[cfg(test)]
mod tests {
    use super::*;

    fn square(size_m: Vec2, uv_size: Vec2) -> [[(Vec3, Vec2); 3]; 2] {
        let corner = |x: f32, y: f32| {
            let share = Vec2::new(x, y);
            ((share * size_m).extend(0.0), share * uv_size)
        };
        let (a, b, c, d) = (
            corner(0.0, 0.0),
            corner(1.0, 0.0),
            corner(1.0, 1.0),
            corner(0.0, 1.0),
        );
        [[a, b, c], [a, c, d]]
    }

    fn is_about(measured: Option<f32>, meters: f32) -> bool {
        let step = (1.0 / STEPS_PER_DOUBLING).exp2();
        measured.is_some_and(|measured| (meters..=meters * step * 1.001).contains(&measured))
    }

    #[test]
    fn the_direction_that_is_stretched_most_counts() {
        let wall = square(Vec2::new(6.0, 3.1), Vec2::new(3.0, 3.0));
        assert!(is_about(meters_per_uv(wall.into_iter()), 2.0));
        let strip = square(Vec2::new(1.0, 20.5), Vec2::ONE);
        assert!(is_about(meters_per_uv(strip.into_iter()), 20.5));
    }

    #[test]
    fn a_small_cap_without_a_picture_does_not_count_but_a_whole_mesh_without_one_does() {
        let wall = square(Vec2::splat(4.1), Vec2::ONE);
        let cap = square(Vec2::splat(0.4), Vec2::ZERO);
        let both = wall.into_iter().chain(cap);
        assert!(is_about(meters_per_uv(both), 4.1));
        assert_eq!(meters_per_uv(cap.into_iter()), None);
        assert_eq!(meters_per_uv(std::iter::empty()), None);
    }
}
