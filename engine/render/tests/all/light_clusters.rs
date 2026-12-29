use plana_core::math::{Mat3, Quat, Vec2, Vec3};
use plana_core::random::RandomStream;
use plana_render::camera::ViewShape;
use plana_render::light_clusters::{
    ClusterBounds, ClusterGrid, ClusterShape, ClusterView, Clusters, Sphere, TurnedBox,
};

fn perspective(half_slope_y: f32, aspect: f32, far_plane_m: f32) -> ClusterView {
    ClusterView {
        shape: ViewShape {
            half_slope: Vec2::new(half_slope_y * aspect, half_slope_y),
            ..ViewShape::default()
        },
        near_plane_m: 0.1,
        far_plane_m,
    }
}

fn sphere(center: Vec3, radius_m: f32) -> Sphere {
    Sphere { center, radius_m }
}

fn built(grid: ClusterGrid, view: &ClusterView, shapes: &[impl ClusterShape]) -> Clusters {
    let mut clusters = Clusters::new(grid);
    clusters.build(view, shapes);
    clusters
}

fn random_vec(random: &mut RandomStream) -> Vec3 {
    let mut next = || random.next_f32_in(-1.0, 1.0);
    Vec3::new(next(), next(), next())
}

/// Somewhere in front of the camera, more or less in the view.
fn random_center(random: &mut RandomStream) -> Vec3 {
    let at = random_vec(random);
    let depth = 0.5 + (at.z + 1.0) * 30.0;
    Vec3::new(at.x * depth * 0.6, at.y * depth * 0.45, -depth)
}

/// Looks the shape up in the cluster of each point inside it. Returns how many of the points were in the view.
fn count_found_points<S>(
    clusters: &Clusters,
    view: &ClusterView,
    shapes: &[S],
    mut point_inside: impl FnMut(&S) -> Vec3,
) -> usize {
    let mut in_view = 0;
    for (index, shape) in (0..).zip(shapes) {
        for _ in 0..64 {
            let point = point_inside(shape);
            let depth = -point.z;
            let half = view.shape.half_extent_at(depth);
            let ndc = Vec2::new(point.x / half.x, point.y / half.y);
            let is_deep = depth >= view.near_plane_m && depth <= view.far_plane_m;
            if !is_deep || ndc.x.abs() >= 1.0 || ndc.y.abs() >= 1.0 {
                continue;
            }
            in_view += 1;
            let uv = Vec2::new(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
            let found = clusters.items_of(clusters.cluster_at(uv, depth));
            assert!(found.contains(&index), "shape {index} at {point:?}");
        }
    }
    in_view
}

#[test]
fn a_light_is_only_in_the_clusters_that_it_reaches() {
    let view = perspective(0.5, 16.0 / 9.0, 200.0);
    let empty = built(ClusterGrid::default(), &view, &[] as &[Sphere]);
    assert_eq!(empty.ranges.len(), empty.grid().cluster_count());
    assert_eq!(empty.items.len(), 0);

    let behind = sphere(Vec3::new(0.0, 0.0, 5.0), 1.0);
    let ahead = sphere(Vec3::new(0.0, 0.0, -5.0), 1.0);
    let clusters = built(ClusterGrid::default(), &view, &[ahead, behind]);
    assert!(!clusters.items.contains(&1));
    let at = |x, y, depth_m| clusters.items_of(clusters.cluster_at(Vec2::new(x, y), depth_m));
    assert_eq!(at(0.5, 0.5, 5.0), [0]);
    assert_eq!(at(0.5, 0.5, 60.0).len(), 0);
    assert_eq!(at(0.02, 0.02, 5.0).len(), 0);
}

/// Bullet holes in 2 m of a wall that is 20 m away.
#[test]
fn a_crowded_cluster_keeps_every_shape_in_their_order() {
    let view = perspective(0.5774, 16.0 / 9.0, 1000.0);
    let hole = TurnedBox {
        center: Vec3::new(0.3, 0.2, -20.0),
        half_axes: [Vec3::X * 0.1, Vec3::Y * 0.1, Vec3::Z * 0.1],
    };
    let clusters = built(ClusterGrid::default(), &view, &[hole; 300]);
    let half = view.shape.half_extent_at(20.0);
    let uv = Vec2::new(0.5 + 0.15 / half.x, 0.5 - 0.1 / half.y);
    let found = clusters.items_of(clusters.cluster_at(uv, 20.0));
    assert!(found.iter().copied().eq(0..300));
}

#[test]
fn the_sphere_around_a_cone_contains_it() {
    let apex = Vec3::new(1.0, 2.0, -3.0);
    let direction = Vec3::new(0.3, -1.0, 0.2).normalize();
    let side = direction.cross(Vec3::X).normalize();
    for degrees in [5.0_f32, 25.0, 44.0, 60.0, 85.0] {
        let angle = degrees.to_radians();
        let around = Sphere::around_cone(apex, direction, 6.0, angle);
        let rim = apex + (direction * angle.cos() + side * angle.sin()) * 6.0;
        for point in [apex, rim, apex + direction * 6.0] {
            let distance = (point - around.center).length();
            assert!(
                distance <= around.radius_m * 1.0001 + 1e-4,
                "{degrees} degrees"
            );
        }
        assert!(around.radius_m <= 6.0 * 1.0001);
    }
}

#[test]
fn every_point_in_a_light_finds_it_in_its_cluster() {
    let orthographic = ClusterView {
        shape: ViewShape {
            half_offset: Vec2::new(24.0, 18.0),
            ..ViewShape::default()
        },
        near_plane_m: 0.1,
        far_plane_m: 300.0,
    };
    for view in [perspective(0.47, 4.0 / 3.0, 300.0), orthographic] {
        let mut random = RandomStream::new(0x4D37);
        let lights: Vec<_> = (0..120)
            .map(|_| sphere(random_center(&mut random), random.next_f32_in(0.3, 6.3)))
            .collect();
        let clusters = built(ClusterGrid::default(), &view, &lights);
        let in_view = count_found_points(&clusters, &view, &lights, |light| {
            let offset = random_vec(&mut random);
            let offset = offset * (random.next_f32() * 0.999 / offset.length());
            light.center + offset * light.radius_m
        });
        assert!(in_view > 1000);
    }
}

#[test]
fn every_point_in_a_flat_turned_box_finds_it_in_its_cluster() {
    let grid = ClusterGrid::default();
    let view = perspective(0.47, 4.0 / 3.0, 300.0);
    let mut random = RandomStream::new(0x4D37);
    let half = Vec3::new(1.5, 0.8, 0.08);
    let boxes: Vec<_> = (0..120)
        .map(|_| {
            let axis = random_vec(&mut random).normalize();
            let turn = Quat::from_axis_angle(axis, random.next_f32_in(-3.0, 3.0));
            let axes = Mat3::from_quat(turn);
            TurnedBox {
                center: random_center(&mut random),
                half_axes: [
                    axes.x_axis * half.x,
                    axes.y_axis * half.y,
                    axes.z_axis * half.z,
                ],
            }
        })
        .collect();
    let clusters = built(grid, &view, &boxes);
    let in_view = count_found_points(&clusters, &view, &boxes, |turned| {
        let at = random_vec(&mut random);
        let [x, y, z] = turned.half_axes;
        turned.center + x * at.x + y * at.y + z * at.z
    });
    assert!(in_view > 1000);

    let spheres: Vec<_> = boxes
        .iter()
        .map(|turned| sphere(turned.center, half.length()))
        .collect();
    let of_spheres = built(grid, &view, &spheres);
    assert!(clusters.items.len() * 2 < of_spheres.items.len());
}

/// The sides of a cluster, worked out on their own.
fn bounds_of(
    grid: &ClusterGrid,
    view: &ClusterView,
    [tile_x, tile_y, slice]: [u32; 3],
) -> ClusterBounds {
    let depth = |slice: u32| {
        let share = slice as f32 / grid.slices as f32;
        view.near_plane_m * (view.far_plane_m / view.near_plane_m).powf(share)
    };
    let mut bounds = ClusterBounds {
        min: Vec3::splat(f32::INFINITY),
        max: Vec3::splat(f32::NEG_INFINITY),
    };
    for corner in 0..8 {
        let far_side = |bit: u32| (corner >> bit) & 1;
        let depth = depth(slice + far_side(2));
        let half = view.shape.half_extent_at(depth);
        let across = 2.0 * (tile_x + far_side(0)) as f32 / grid.tiles_x as f32 - 1.0;
        let up = 1.0 - 2.0 * (tile_y + far_side(1)) as f32 / grid.tiles_y as f32;
        let point = Vec3::new(across * half.x, up * half.y, -depth);
        bounds.min = bounds.min.min(point);
        bounds.max = bounds.max.max(point);
    }
    bounds
}

#[test]
fn clusters_are_the_same_as_from_a_look_at_every_tile() {
    let grid = ClusterGrid::default();
    let view = perspective(0.55, 16.0 / 9.0, 250.0);
    let mut random = RandomStream::new(0x4D38);
    let lights: Vec<_> = (0..200)
        .map(|_| {
            let at = random_vec(&mut random);
            let center = Vec3::new(at.x * 40.0, at.y * 25.0, 2.0 - (at.z + 1.0) * 40.0);
            sphere(center, random.next_f32_in(0.05, 12.05))
        })
        .collect();
    let mut clusters = Clusters::new(grid);
    // Nothing of an earlier frame stays.
    clusters.build(&view, &lights[100..]);
    clusters.build(&view, &lights);

    let slice_of = |depth: f32| {
        let slice = depth.max(1.0e-4).ln() * clusters.z_scale + clusters.z_bias;
        (slice.max(0.0) as u32).min(grid.slices - 1)
    };
    let mut cluster = 0;
    for slice in 0..grid.slices {
        for tile_y in 0..grid.tiles_y {
            for tile_x in 0..grid.tiles_x {
                let bounds = bounds_of(&grid, &view, [tile_x, tile_y, slice]);
                let reaches = |light: &Sphere| {
                    let (depth, radius_m) = (-light.center.z, light.radius_m);
                    depth + radius_m >= view.near_plane_m
                        && (slice_of(depth - radius_m)..=slice_of(depth + radius_m))
                            .contains(&slice)
                        && light.touches(&bounds)
                };
                let expected: Vec<_> = (0..)
                    .zip(&lights)
                    .filter(|(_, light)| reaches(light))
                    .map(|(index, _)| index)
                    .collect::<Vec<u32>>();
                assert_eq!(clusters.items_of(cluster), expected, "cluster {cluster}");
                cluster += 1;
            }
        }
    }
}
