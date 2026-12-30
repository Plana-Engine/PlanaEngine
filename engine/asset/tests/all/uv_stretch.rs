use plana_asset::uv_stretch::meters_per_uv;
use plana_core::math::{Vec2, Vec3};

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
    let step = 0.25_f32.exp2();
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
