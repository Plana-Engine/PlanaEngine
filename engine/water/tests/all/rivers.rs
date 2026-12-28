use std::f32::consts::FRAC_PI_2;

use plana_core::asset_path::{MeshPath, WaterFlowPath};
use plana_core::math::{Quat, Vec2, Vec3};
use plana_physics::components::{Collider, ColliderShapeKind};
use plana_water::components::{River, StillWater};
use plana_world::components::Transform;
use plana_world::entity::EntityId;

use crate::{ContentFolder, Game, assert_near, place, quad, triangles_model};

/// A channel 3 m wide that falls from z = 0 to z = 10, closed at its head and on both sides, with a block in the middle.
fn channel() -> Vec<Vec3> {
    let plate = |[low_x, low_z]: [f32; 2], [high_x, high_z]: [f32; 2], height_m| {
        quad([
            Vec3::new(low_x, height_m, low_z),
            Vec3::new(low_x, height_m, high_z),
            Vec3::new(high_x, height_m, high_z),
            Vec3::new(high_x, height_m, low_z),
        ])
    };
    let bed = quad([
        Vec3::new(0.0, 0.5, 0.0),
        Vec3::new(0.0, 0.0, 10.0),
        Vec3::new(4.0, 0.0, 10.0),
        Vec3::new(4.0, 0.5, 0.0),
    ]);
    [
        bed,
        plate([0.0, 0.0], [0.5, 10.0], 3.0),
        plate([3.5, 0.0], [4.0, 10.0], 3.0),
        plate([0.0, 0.0], [4.0, 0.5], 3.0),
        plate([1.5, 4.0], [2.5, 5.0], 2.0),
    ]
    .concat()
}

/// A cooked model faces the other way than its glTF, so the head of the channel is at -Z.
fn cook_channel() -> ContentFolder {
    let content = ContentFolder::new();
    content.cook(
        "channel.glb",
        triangles_model(&channel()),
        "game://models/channel",
    );
    let water = r#"{"terrain": "game://models/channel", "cell_size_m": 0.25,
        "sources": [{"position_xz_m": [-2.0, -1.5], "radius_m": 0.8, "flow_cubic_m_per_sec": 0.6}]}"#;
    content.cook("channel.water.json", water, "game://water/channel");
    content
}

fn river() -> River {
    let flow = WaterFlowPath::new("game://water/channel");
    River { flow: Some(flow) }
}

#[test]
fn a_river_carries_a_floating_body_down_the_channel_it_was_baked_in() {
    let content = cook_channel();
    let mut game = Game::with_content(&content);
    // Turned to run down +X, high above the origin.
    let river = game.spawn("River", [100.0, 50.0, 0.0], river());
    let turn = Quat::from_axis_angle(Vec3::Y, -FRAC_PI_2);
    let mut transform = game.world.get_mut::<Transform>(river).unwrap();
    transform.edit(|transform| transform.rotation = turn);
    game.tick(1);

    let upstream = game.water_at(place([106.0, 50.5, -2.0]));
    assert_eq!(upstream.water, river);
    assert!(upstream.velocity_mps.x > 0.3);
    assert!(upstream.surface.y > 50.0);

    let collider = Collider {
        half_extents_m: Vec3::splat(0.1),
        ..Collider::default()
    };
    let float = game.spawn_body([106.0, 50.5, -2.0], collider, 1.0);
    let mut ticks = 0;
    while game.position(float).x < 109.0 {
        game.tick(1);
        ticks += 1;
        assert!(ticks < 60 * 20, "{:?}", game.position(float));
    }
    let position = game.position(float);
    let surface_y = game.water_at(position).surface.y;
    assert_near(position.y, surface_y + 0.075, 0.06);
}

/// The river runs into a pool. Everything starts in the river before `DRIFT_START_Z`, close enough together to touch.
struct Drift {
    game: Game,
    floats: [EntityId; 4],
}
const DRIFT_START_Z: f64 = -3.5;

impl Drift {
    fn new(content: &ContentFolder) -> Self {
        let mut game = Game::with_content(content);
        let bed = Collider {
            shape: ColliderShapeKind::StaticTriangleMesh,
            mesh_asset_path: Some(MeshPath::new("game://models/channel/mesh_0")),
            ..Collider::default()
        };
        game.spawn("Channel", [0.0; 3], bed);
        game.spawn("River", [0.0; 3], river());
        let pool = StillWater {
            half_extents_xz_m: Vec2::splat(10.0),
            depth_m: 6.0,
        };
        game.spawn("Pool", [-2.0, 0.1, -20.0], pool);
        let mut spawn_box = |at: [f64; 3], size_m: f32, mass_kg: f32| {
            let collider = Collider {
                half_extents_m: Vec3::splat(0.5 * size_m),
                ..Collider::default()
            };
            game.spawn_body(at, collider, mass_kg)
        };
        let boxes = [
            spawn_box([-1.2, 1.5, -2.5], 0.3, 12.0),
            spawn_box([-1.3, 1.9, -2.6], 0.2, 3.0),
            spawn_box([-2.8, 1.5, -3.5], 0.25, 8.0),
        ];
        let person = game.spawn_character([-2.8, 0.6, -2.2]);
        let [first, second, third] = boxes;
        let floats = [first, second, third, person];
        Self { game, floats }
    }

    fn state(&self) -> Vec<Transform> {
        let transform = |entity: &EntityId| self.game.world.expect::<Transform>(*entity).clone();
        self.floats.iter().map(transform).collect()
    }

    /// Plays one part; the person falls at the start of the sixth.
    fn play_part(&mut self, part: usize) -> Vec<Transform> {
        if part == 5 {
            self.game.let_fall(self.floats[3]);
        }
        self.game.tick(60);
        self.state()
    }
}

#[test]
fn boxes_and_a_ragdoll_drift_the_same_every_time_and_after_a_rewind() {
    const PARTS: usize = 12;
    let content = cook_channel();
    let mut drift = Drift::new(&content);
    let mut states = Vec::new();
    let mut saved = Vec::new();
    for part in 0..PARTS {
        saved.push(drift.game.world.capture_snapshot().unwrap());
        states.push(drift.play_part(part));
    }
    for place in drift.state() {
        let position = place.position;
        assert!(position.z < DRIFT_START_Z - 1.0, "{position:?}");
        assert!(position.y > -1.0, "{position:?}");
    }

    // Once to boxes in the river, and once to a ragdoll that has drifted for a while.
    for back in [4, 8] {
        drift.game.world.restore_snapshot(&saved[back]).unwrap();
        for (part, expected) in states.iter().enumerate().skip(back) {
            assert!(
                drift.play_part(part) == *expected,
                "part {part} after {back}"
            );
        }
    }

    let one_thread = rayon::ThreadPoolBuilder::new().num_threads(1).build();
    one_thread.unwrap().install(|| {
        let mut again = Drift::new(&content);
        for (part, expected) in states.iter().enumerate() {
            assert!(again.play_part(part) == *expected, "part {part}");
        }
    });
}
