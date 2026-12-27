use plana_core::math::{Vec3, Vec4, WorldPosition};
use plana_render::scene::{
    BuiltinMesh, ObjectShape, Placement, RenderScene, SceneObject, ShadingOverride,
};

use crate::pictures::{assert_no_complaints, engine_assets, open_renderer, sunlit_shapes};

const HIDDEN_BOXES: u32 = 30;

fn add_box(scene: &mut RenderScene, (x, y, z): (f64, f64, f64), size: Vec3, is_toon: bool) {
    let placement = Placement {
        position: WorldPosition::new(x, y, z),
        scale: size,
        ..Placement::default()
    };
    let shape = ObjectShape::Builtin {
        mesh: BuiltinMesh::Box,
        checker: false,
    };
    let id = scene.objects.len() as u64 + 1;
    let mut object = SceneObject::new(id, shape, placement);
    object.tint_color = Vec4::new(0.2, 0.5, 0.9, 1.0);
    if is_toon {
        object.shading = ShadingOverride::Toon;
    }
    scene.objects.push(object);
}

fn boxes(with_wall: bool, culls: bool) -> RenderScene {
    let mut scene = sunlit_shapes();
    scene.objects.clear();
    scene.camera.world_origin = WorldPosition::default();
    scene.camera.forward = Vec3::FORWARD;
    scene.post_process.occlusion_culling_enabled = culls;
    if with_wall {
        add_box(
            &mut scene,
            (0.0, 0.0, -3.0),
            Vec3::new(10.0, 10.0, 0.2),
            false,
        );
    }
    let size = Vec3::new(0.3, 0.3, 0.3);
    add_box(&mut scene, (0.6, -0.4, -2.0), size, false);
    add_box(&mut scene, (-0.6, -0.4, -2.0), size, true);
    for index in 0..HIDDEN_BOXES {
        let x = -1.25 + 0.5 * f64::from(index % 6);
        let y = -1.0 + 0.5 * f64::from(index / 6);
        let z = -6.0 - f64::from(index % 4);
        add_box(&mut scene, (x, y, z), size, index % 2 == 0);
    }
    scene
}

#[test]
fn what_a_wall_hides_is_not_drawn_and_comes_back_at_once() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut draw = |scene: &RenderScene, frames| {
        for _ in 0..frames {
            renderer.draw(scene, &engine_assets(), (320, 240)).unwrap();
        }
        let counts = renderer.read_occlusion_counts().unwrap();
        (renderer.read_picture().unwrap(), counts)
    };
    // Toon surfaces know the brightness of the display from the frame before.
    let (wall, _) = draw(&boxes(true, false), 3);
    let (wall_culled, counts) = draw(&boxes(true, true), 3);
    // Not `assert_eq`, which would print every pixel.
    let is_same = wall == wall_culled;
    assert!(is_same);
    assert_eq!((counts.hidden, counts.came_into_sight), (HIDDEN_BOXES, 0));

    // Entries of the boxes have moved up by one, so the last one is another box than before.
    let (open_culled, counts) = draw(&boxes(false, true), 1);
    let (open, _) = draw(&boxes(false, false), 1);
    let is_same = open == open_culled;
    assert!(is_same);
    let is_same = open == wall;
    assert!(!is_same);
    assert_eq!(counts.hidden, 0);
    assert!(counts.came_into_sight >= HIDDEN_BOXES - 1, "{counts:?}");
    assert_no_complaints();
}
