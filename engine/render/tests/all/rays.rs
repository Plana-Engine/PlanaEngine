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

#[test]
fn what_rays_hit_looks_the_same_once_it_moved_into_no_more_memory_than_it_needs() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let mut scene = sunlit_shapes();
    scene.post_process.ray_traced_shadows = true;
    let mut draw = || {
        renderer.forget_last_frame();
        renderer.draw(&scene, &assets, (320, 180)).unwrap();
        let picture = renderer.read_picture().unwrap();
        let memory = renderer.gpu().memory().unwrap();
        (picture, memory.used_bytes)
    };
    let (built, bytes_when_built) = draw();
    let (picture, bytes) = (0..6).map(|_| draw()).last().unwrap();
    assert!(
        bytes <= bytes_when_built,
        "{bytes_when_built} to {bytes} bytes"
    );
    assert_eq!(picture, built);
    assert_no_complaints();
}
