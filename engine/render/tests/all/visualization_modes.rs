use plana_core::math::WorldPosition;
use plana_core::reflect::NamedEnum;
use plana_render::Picture;
use plana_render::settings::VisualizationMode;

use crate::pictures::{
    assert_looks_like, assert_no_complaints, engine_assets, open_renderer, sunlit_shapes,
};

#[test]
fn each_visualization_mode_shows_its_values() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    // One below the other.
    let mut all = Picture {
        width: 160,
        height: 0,
        rgba8: Vec::new(),
    };
    for &(_, mode) in VisualizationMode::ALL {
        if mode == VisualizationMode::Lit {
            continue;
        }
        renderer.forget_last_frame();
        for moved_m in [0.0, 0.02] {
            let mut scene = sunlit_shapes();
            scene.post_process.visualization_mode = mode;
            scene.camera.world_origin = WorldPosition::new(moved_m, 1.6, 3.6);
            renderer.draw(&scene, &engine_assets(), (160, 90)).unwrap();
        }
        let shown = renderer.read_picture().unwrap();
        all.height += shown.height;
        all.rgba8.extend(shown.rgba8);
    }
    assert_looks_like(&all, "visualization_modes.png");
    assert_no_complaints();
}
