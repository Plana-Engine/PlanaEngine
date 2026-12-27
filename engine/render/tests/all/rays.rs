use plana_core::math::{Vec3, WorldPosition};
use plana_render::settings::AntiAliasingMode;

use crate::pictures::{
    assert_looks_like, assert_no_complaints, engine_assets, open_renderer, sunlit_shapes,
};

#[test]
fn the_sun_throws_traced_shadows() {
    for moves in [false, true] {
        let Some(mut renderer) = open_renderer() else {
            return;
        };
        for frame in 0..16 {
            let mut scene = sunlit_shapes();
            scene.post_process.anti_aliasing = AntiAliasingMode::Taa;
            scene.post_process.ray_traced_shadows = true;
            if moves {
                let moved_m = 0.02 * f64::from(frame);
                scene.camera.world_origin = WorldPosition::new(moved_m, 1.6, 3.6);
                let mirrored = &mut scene.objects[2].placement;
                mirrored.scale = Vec3::new(-1.0, 1.0, 1.0);
                mirrored.position.y = 0.5 + moved_m;
            }
            renderer.draw(&scene, &engine_assets(), (320, 180)).unwrap();
        }
        let name = if moves {
            "traced_sun_moving.png"
        } else {
            "traced_sun.png"
        };
        assert_looks_like(&renderer.read_picture().unwrap(), name);
    }
    assert_no_complaints();
}
