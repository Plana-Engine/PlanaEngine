use std::f32::consts::FRAC_PI_2;

use plana_anim::components::{FootPlacementRuntime, LocomotionInputRuntime};
use plana_anim::foot_placement::{
    FootPlacementSettings, GroundHit, ShownCharacter, update_foot_placement,
};
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_world::components::Transform;

use crate::{TICK_SEC, assert_near};

/// A floor at 0 with another height for x below zero, the side of the left foot. A ray from inside it ends at its start.
#[derive(Default)]
struct SteppedGround {
    low_y: f64,
    probes: Vec<WorldPosition>,
}

impl SteppedGround {
    fn cast(&mut self, origin: WorldPosition, distance_m: f64) -> Option<GroundHit> {
        self.probes.push(origin);
        let ground_y = if origin.x < 0.0 { self.low_y } else { 0.0 };
        (origin.y - ground_y <= distance_m).then_some(GroundHit {
            position: WorldPosition {
                y: ground_y.min(origin.y),
                ..origin
            },
            normal: Vec3::Y,
        })
    }

    fn stand(
        &mut self,
        ticks: u32,
        input: &LocomotionInputRuntime,
        only_seen_small: bool,
        run: &mut FootPlacementRuntime,
    ) {
        let character = ShownCharacter {
            transform: &Transform::default(),
            avatar: None,
            model_matrices: &[],
            input: Some(input),
            only_seen_small,
        };
        for _ in 0..ticks {
            update_foot_placement(
                &FootPlacementSettings::DEFAULT,
                &character,
                TICK_SEC,
                |origin, distance_m| self.cast(origin, distance_m),
                run,
            );
        }
    }
}

#[test]
fn the_pelvis_and_the_lower_foot_drop_onto_the_ground_that_the_rays_find() {
    let mut run = FootPlacementRuntime::default();
    let mut ground = SteppedGround {
        low_y: -0.1,
        ..SteppedGround::default()
    };
    ground.stand(120, &LocomotionInputRuntime::default(), false, &mut run);
    assert!(run.active);
    assert_near(run.weight, 1.0, 1e-3);
    assert_near(run.pelvis_height_offset_m, -0.1, 1e-3);
    assert_near(run.left_foot_ground_model_m.y, -0.1, 1e-4);
    assert_near(run.right_foot_ground_model_m.y, 0.0, 1e-4);
    let ray_up_m = FootPlacementSettings::DEFAULT.ray_up_margin_m;
    assert_near(ground.probes[0].y as f32, ray_up_m, 1e-5);
}

#[test]
fn a_foot_inside_a_wall_stays_on_the_floor() {
    let mut run = FootPlacementRuntime::default();
    let mut ground = SteppedGround {
        low_y: 2.0,
        ..SteppedGround::default()
    };
    ground.stand(10, &LocomotionInputRuntime::default(), false, &mut run);
    assert_near(run.left_foot_ground_model_m.y, 0.0, 1e-4);
    assert_near(run.right_foot_ground_model_m.y, 0.0, 1e-4);
}

#[test]
fn off_the_ground_or_seen_small_it_blends_out_and_casts_no_rays() {
    for (on_ground, only_seen_small) in [(false, false), (true, true)] {
        let mut run = FootPlacementRuntime::default();
        let mut ground = SteppedGround {
            low_y: -0.2,
            ..SteppedGround::default()
        };
        ground.stand(60, &LocomotionInputRuntime::default(), false, &mut run);
        assert!(run.active);

        ground.probes.clear();
        let input = LocomotionInputRuntime {
            on_ground,
            ..LocomotionInputRuntime::default()
        };
        ground.stand(60, &input, only_seen_small, &mut run);
        assert_eq!(ground.probes.len(), 0);
        assert!(!run.active);
        assert!(run.weight < 1e-3);
        assert_near(run.pelvis_height_offset_m, 0.0, 1e-3);
    }
}

#[test]
fn without_any_ground_it_lets_go_at_once() {
    let mut run = FootPlacementRuntime {
        active: true,
        weight: 1.0,
        pelvis_height_offset_m: -0.2,
        ..FootPlacementRuntime::default()
    };
    let character = ShownCharacter {
        transform: &Transform::default(),
        avatar: None,
        model_matrices: &[],
        input: Some(&LocomotionInputRuntime::default()),
        only_seen_small: false,
    };
    let settings = FootPlacementSettings::DEFAULT;
    update_foot_placement(&settings, &character, TICK_SEC, |_, _| None, &mut run);
    assert_near(run.weight, 0.0, 0.0);
    assert_near(run.pelvis_height_offset_m, 0.0, 0.0);
}

#[test]
fn a_foot_on_a_slope_gets_its_normal_as_the_turned_character_sees_it() {
    let uphill = Vec3::new(0.0, 14_f32.to_radians().cos(), 14_f32.to_radians().sin());
    let transform = Transform {
        rotation: Quat::from_axis_angle(Vec3::Y, FRAC_PI_2),
        ..Transform::default()
    };
    let character = ShownCharacter {
        transform: &transform,
        avatar: None,
        model_matrices: &[],
        input: Some(&LocomotionInputRuntime::default()),
        only_seen_small: false,
    };
    let mut run = FootPlacementRuntime::default();
    let slope = |origin, _| {
        Some(GroundHit {
            position: WorldPosition { y: 0.0, ..origin },
            normal: uphill,
        })
    };
    let settings = FootPlacementSettings::DEFAULT;
    update_foot_placement(&settings, &character, TICK_SEC, slope, &mut run);
    let expected = transform.rotation.inverse() * uphill;
    for normal in [run.left_foot_model_normal, run.right_foot_model_normal] {
        assert!((normal - expected).length() < 1e-5, "{normal:?}");
    }
}

#[test]
fn a_foot_over_the_end_of_a_slope_lies_across_the_edge() {
    let rise = 0.5_f32;
    let foot_run = |edge_z: f64| {
        let ground = |origin: WorldPosition, _| {
            let is_flat = origin.z < edge_z;
            let y = if is_flat {
                0.0
            } else {
                (edge_z - origin.z) * f64::from(rise)
            };
            Some(GroundHit {
                position: WorldPosition { y, ..origin },
                normal: if is_flat {
                    Vec3::Y
                } else {
                    Vec3::new(0.0, 1.0, rise).normalize()
                },
            })
        };
        let character = ShownCharacter {
            transform: &Transform::default(),
            avatar: None,
            model_matrices: &[],
            input: Some(&LocomotionInputRuntime::default()),
            only_seen_small: false,
        };
        let mut run = FootPlacementRuntime::default();
        let settings = FootPlacementSettings::DEFAULT;
        update_foot_placement(&settings, &character, TICK_SEC, ground, &mut run);
        let normal = run.left_foot_model_normal;
        normal.z / normal.y
    };
    assert_near(foot_run(-1.0), rise, 1e-4);
    assert_near(foot_run(-0.075), rise * 0.5, 1e-3);
    assert_near(foot_run(1.0), 0.0, 1e-4);
}
