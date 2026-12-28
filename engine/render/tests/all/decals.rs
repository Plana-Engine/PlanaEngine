use plana_core::math::WorldPosition;
use plana_render::decals::decal_draw_order;
use plana_render::scene::Decal;

fn decal(x: f64, sort_order: i32) -> Decal {
    Decal {
        position: WorldPosition::new(x, 0.0, 0.0),
        sort_order,
        ..Decal::default()
    }
}

#[test]
fn decals_draw_by_sort_order_and_keep_the_nearest_within_the_budget() {
    let decals = [decal(5.0, 1), decal(1.0, 0), decal(3.0, 1), decal(9.0, -2)];
    let eye = WorldPosition::default();
    assert_eq!(decal_draw_order(&decals, eye, 8), [3, 1, 0, 2]);
    assert_eq!(decal_draw_order(&decals, eye, 4), [3, 1, 0, 2]);
    assert_eq!(decal_draw_order(&decals, eye, 3), [1, 0, 2]);
    assert_eq!(decal_draw_order(&decals, eye, 1), [1]);
    let far_eye = WorldPosition::new(8.0, 0.0, 0.0);
    assert_eq!(decal_draw_order(&decals, far_eye, 2), [3, 0]);
    assert_eq!(decal_draw_order(&decals, eye, 0), []);
    assert_eq!(decal_draw_order(&[], eye, 4), []);

    let same_distance = [decal(2.0, 0), decal(-2.0, 0), decal(2.0, 0)];
    assert_eq!(decal_draw_order(&same_distance, eye, 2), [0, 1]);
}
