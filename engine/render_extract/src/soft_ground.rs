//! The marks of feet and bodies, and the plants that they push aside.

use std::sync::Arc;

use plana_physics::ground_marks::{GroundMark, GroundMarks, MarkShape};
use plana_render::scene::RenderScene;
use plana_render::soft_ground;
use plana_world::SystemParam;
use plana_world::world::params::Res;

use crate::frame::Frame;

#[derive(SystemParam)]
pub(crate) struct SoftGround<'w> {
    marks: Option<Res<'w, GroundMarks>>,
}

/// The marks of the last picture, kept until there are others.
#[derive(Default)]
pub(crate) struct DrawnMarks {
    newest: Option<GroundMark>,
    marks: Arc<soft_ground::GroundMarks>,
}

fn drawn_mark(mark: &GroundMark) -> soft_ground::GroundMark {
    soft_ground::GroundMark {
        center: mark.center,
        half_along_m: mark.half_along_m,
        half_width_m: mark.half_width_m,
        snow_depth_m: mark.snow_depth_m,
        mud_depth_m: mark.mud_depth_m,
        fallen_snow_m: mark.fallen_snow_m,
        shape: match mark.shape {
            MarkShape::LeftFoot => soft_ground::MarkShape::LeftFoot,
            MarkShape::RightFoot => soft_ground::MarkShape::RightFoot,
            MarkShape::Round => soft_ground::MarkShape::Round,
        },
    }
}

impl SoftGround<'_> {
    pub fn extract(&self, frame: &Frame, drawn: &mut DrawnMarks, scene: &mut RenderScene) {
        let Some(marks) = &self.marks else {
            return;
        };
        let newest = marks.newest().copied();
        if drawn.newest != newest || drawn.marks.made_count != marks.made_count() {
            drawn.newest = newest;
            drawn.marks = Arc::new(soft_ground::GroundMarks {
                marks: marks.iter().map(drawn_mark).collect(),
                made_count: marks.made_count(),
            });
        }
        scene.ground_marks = drawn.marks.clone();

        let step_sec = frame.tick.step_sec as f32;
        let now = scene.sim_tick;
        let pushes = marks.plant_pushes().iter();
        scene.plant_pushes = pushes
            .map(|push| soft_ground::PlantPush {
                from: push.from,
                to: push.to,
                velocity_mps: push.velocity_mps,
                half_width_m: push.half_width_m,
                height_m: push.height_m,
                age_sec: now.saturating_sub(push.tick) as f32 * step_sec - frame.behind_sec(),
            })
            .collect();
    }
}
