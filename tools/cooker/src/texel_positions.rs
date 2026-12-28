//! For maps that the cook draws itself: where on the model each of their texels lies.

use plana_core::math::{Vec2, Vec3};

#[derive(Clone, Copy, Debug, Default)]
pub struct UvVertex {
    pub position_m: Vec3,
    pub uv: Vec2,
}

/// Calls `visit` with each texel of a square map that lies in a triangle, and with the shares of the triangle's corners.
pub fn visit_texels(uvs: [Vec2; 3], map_size: usize, mut visit: impl FnMut(usize, Vec3)) {
    let [a, b, c] = uvs.map(|uv| uv * map_size as f32 - Vec2::splat(0.5));
    let area = (b - a).perp_dot(c - a);
    if area.is_nan() || area.abs() < 1e-6 {
        return;
    }
    let low = a.min(b.min(c));
    let high = a.max(b.max(c));
    // A coordinate below 0 becomes 0 as an unsigned integer.
    let rows = (low.y.ceil() as usize..map_size).take_while(|&y| y as f32 <= high.y);
    for y in rows {
        let columns = (low.x.ceil() as usize..map_size).take_while(|&x| x as f32 <= high.x);
        for x in columns {
            let point = Vec2::new(x as f32, y as f32);
            let second = (point - a).perp_dot(c - a) / area;
            let third = (b - a).perp_dot(point - a) / area;
            if second >= 0.0 && third >= 0.0 && second + third <= 1.0 {
                visit(
                    y * map_size + x,
                    Vec3::new(1.0 - second - third, second, third),
                );
            }
        }
    }
}

/// The place of each texel of a square map, row by row; None for a texel outside the triangles.
pub fn find_texel_positions(triangles: &[[UvVertex; 3]], map_size: usize) -> Vec<Option<Vec3>> {
    let mut positions_m = vec![None; map_size * map_size];
    for corners in triangles {
        let [a, b, c] = corners.map(|corner| corner.position_m);
        visit_texels(
            corners.map(|corner| corner.uv),
            map_size,
            |texel, shares| {
                positions_m[texel] = Some(a * shares.x + b * shares.y + c * shares.z);
            },
        );
    }
    positions_m
}

/// Spreads the values over the edges of the UV islands, where filtering reads past them. The rest gets the value of
/// `outside`.
pub fn pad_islands(mut values: Vec<Option<f32>>, map_size: usize, outside: f32) -> Vec<f32> {
    const PASSES: usize = 6;
    for _ in 0..PASSES {
        let before = values.clone();
        for (texel, value) in values.iter_mut().enumerate() {
            if value.is_some() {
                continue;
            }
            let (x, y) = (texel % map_size, texel / map_size);
            let neighbors = [
                (x > 0).then(|| texel - 1),
                (x + 1 < map_size).then(|| texel + 1),
                (y > 0).then(|| texel - map_size),
                (y + 1 < map_size).then(|| texel + map_size),
            ];
            let mut sum = 0.0;
            let mut count = 0;
            for neighbor in neighbors.into_iter().flatten().filter_map(|at| before[at]) {
                sum += neighbor;
                count += 1;
            }
            *value = (count > 0).then_some(sum / count as f32);
        }
    }
    values
        .into_iter()
        .map(|value| value.unwrap_or(outside))
        .collect()
}
