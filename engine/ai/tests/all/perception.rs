use plana_ai::perception::{NoiseRequest, Perceivable, Perception, PerceptionRuntime};
use plana_core::files::MemoryFiles;
use plana_core::json::Json;
use plana_core::math::{Quat, Vec3};
use plana_core::string_id::StringId;
use plana_physics::character::CharacterMovement;
use plana_physics::components::Collider;
use plana_world::components::Transform;
use plana_world::entity::EntityId;

use crate::{Scene, place};

struct Senses {
    scene: Scene,
    observer: EntityId,
}

impl Senses {
    fn new() -> Self {
        let mut scene = Scene::new(MemoryFiles::default());
        let observer = scene.spawn("Observer", [0.0; 3]);
        scene.world.insert(observer, Perception::default());
        Self { scene, observer }
    }

    fn spawn_target(&mut self, at: [f64; 3]) -> EntityId {
        let target = self.scene.spawn("Target", at);
        self.scene.world.insert(target, Perceivable::default());
        target
    }

    fn spawn_wall(&mut self, z: f64) -> EntityId {
        let wall = self.scene.spawn("Wall", [0.0, 1.5, z]);
        let collider = Collider {
            half_extents_m: Vec3::new(2.0, 1.5, 0.1),
            ..Collider::default()
        };
        self.scene.world.insert(wall, collider);
        wall
    }

    fn perceived(&self) -> &PerceptionRuntime {
        self.scene.world.expect(self.observer)
    }

    fn sees(&mut self) -> Option<EntityId> {
        self.scene.tick();
        self.scene.world.entities().resolve(&self.perceived().seen)
    }

    /// How loud the observer hears a noise with a range of 10 m.
    fn hears(&mut self, source: EntityId, at: [f64; 3]) -> f32 {
        let noise = NoiseRequest {
            source: Some(self.scene.make_ref(source)),
            position: place(at),
            range_m: 10.0,
        };
        self.scene.world.send_request(noise);
        self.scene.tick();
        self.perceived().heard_level_fraction
    }
}

fn assert_level(level: f32, expected: f32) {
    assert!(
        (level - expected).abs() < 1e-5,
        "{level}, expected {expected}"
    );
}

#[test]
fn an_observer_sees_the_nearest_in_its_sight_cone() {
    let mut senses = Senses::new();
    let far = senses.spawn_target([0.0, 0.0, -10.0]);
    assert_eq!(senses.sees(), Some(far));
    assert_eq!(senses.perceived().seen_position, place([0.0, 0.0, -10.0]));

    let near = senses.spawn_target([1.0, 0.0, -4.0]);
    senses.spawn_target([0.0, 0.0, 2.0]);
    senses.spawn_target([0.0, 0.0, -20.0]);
    senses.spawn_target([4.0, 0.0, -1.0]);
    assert_eq!(senses.sees(), Some(near));
    senses.scene.put(near, [6.0, 0.0, -2.0]);
    assert_eq!(senses.sees(), Some(far));
}

#[test]
fn a_collider_between_an_observer_and_a_target_hides_the_target() {
    let mut senses = Senses::new();
    let target = senses.spawn_target([0.0, 0.0, -8.0]);
    senses.spawn_wall(-4.0);
    assert_eq!(senses.sees(), None);
    senses.scene.put(target, [5.0, 0.0, -8.0]);
    assert_eq!(senses.sees(), Some(target));
}

#[test]
fn sight_includes_the_end_of_its_range_and_picks_the_later_of_two_equally_near() {
    let mut senses = Senses::new();
    let settings = (senses.scene.world)
        .get_mut::<Perception>(senses.observer)
        .unwrap();
    settings.eye_height_m = 1.0;
    settings.sight_range_m = 5.0;
    let right = senses.spawn_target([3.0, 0.0, -4.0]);
    let left = senses.spawn_target([-3.0, 0.0, -4.0]);
    senses.spawn_target([100.0, 0.0, -4.0]);
    assert_eq!(senses.sees(), Some(left));
    senses.scene.put(left, [-3.0, 0.0, -200.0]);
    assert_eq!(senses.sees(), Some(right));
    senses.scene.put(right, [0.0, 0.0, -5.0]);
    assert_eq!(senses.sees(), Some(right));
    let settings = (senses.scene.world)
        .get_mut::<Perception>(senses.observer)
        .unwrap();
    settings.sight_range_m = 0.0;
    assert_eq!(senses.sees(), None);
}

#[test]
fn an_observer_hears_the_loudest_noise_fainter_far_away_and_through_walls() {
    let mut senses = Senses::new();
    let maker = senses.scene.spawn("NoiseMaker", [0.0; 3]);
    assert_level(senses.hears(maker, [0.0, 1.6, 2.0]), 0.8);
    let source = senses.perceived().heard_source;
    assert_eq!(senses.scene.world.entities().resolve(&source), Some(maker));
    assert_eq!(senses.perceived().heard_position, place([0.0, 1.6, 2.0]));
    let louder = NoiseRequest {
        source: None,
        position: place([0.0, 1.6, 1.0]),
        range_m: 10.0,
    };
    senses.scene.world.send_request(louder);
    assert_level(senses.hears(maker, [0.0, 1.6, 2.0]), 0.9);

    assert_level(senses.hears(maker, [0.0, 1.6, 12.0]), 0.0);
    assert!(senses.perceived().heard_source.is_none());

    senses.spawn_wall(2.0);
    senses.scene.tick();
    assert_level(senses.hears(maker, [0.0, 1.6, 4.0]), 0.3);
    assert_level(senses.hears(maker, [0.0, 1.6, 9.0]), 0.0);
    let observer = senses.observer;
    assert_level(senses.hears(observer, [0.0, 1.6, 1.0]), 0.0);
}

#[test]
fn a_bystander_hides_nobody_and_a_noise_made_inside_a_wall_is_behind_no_wall() {
    let mut senses = Senses::new();
    let target = senses.spawn_target([0.0, 0.0, -8.0]);
    let bystander = senses.scene.spawn("Bystander", [0.0, 0.0, -4.0]);
    (senses.scene.world).insert(bystander, CharacterMovement::default());
    senses.scene.tick();
    assert_eq!(senses.sees(), Some(target));

    let maker = senses.scene.spawn("NoiseMaker", [0.0; 3]);
    senses.spawn_wall(4.0);
    senses.scene.tick();
    assert_level(senses.hears(maker, [0.0, 1.6, 4.0]), 0.6);
}

#[test]
fn only_layers_marked_as_walls_hide_a_target_and_muffle_a_noise() {
    let mut senses = Senses::new();
    let layers = br#"{"layers": {
        "fence": {"collides_with": ["default"], "is_wall": true},
        "smoke": {"collides_with": ["default"]}
    }}"#;
    let layers = Json::parse(layers).unwrap();
    (senses.scene.world)
        .patch_tuning("physics_layers", &layers)
        .unwrap();
    let target = senses.spawn_target([0.0, 0.0, -8.0]);
    let wall = senses.spawn_wall(-4.0);
    let maker = senses.scene.spawn("NoiseMaker", [0.0; 3]);
    for (layer, is_wall) in [
        ("default", true),
        ("fence", true),
        ("debris", false),
        ("ragdoll", false),
        ("hitbox", false),
        ("smoke", false),
    ] {
        let collider = senses.scene.world.get_mut::<Collider>(wall).unwrap();
        collider.layer = StringId::new(layer);
        senses.scene.tick();
        let seen = senses.sees();
        assert_eq!(seen, (!is_wall).then_some(target), "{layer}");
        let level = if is_wall { 0.25 } else { 0.5 };
        assert_level(senses.hears(maker, [0.0, 1.6, -5.0]), level);
    }
}

#[test]
fn up_close_height_does_not_use_up_the_angle_of_sight() {
    // Two capsules of 0.35 m that touch, and the same direction farther away.
    for distance_m in [0.75, 5.0] {
        let place_at = |angle_deg: f64| {
            let (sin, cos) = angle_deg.to_radians().sin_cos();
            [distance_m * sin, 0.0, -distance_m * cos]
        };
        for (angle_deg, center_height_m, is_seen) in
            [(35.0, 1.0, true), (0.0, 0.5, true), (55.0, 1.0, false)]
        {
            let mut senses = Senses::new();
            let target = senses.spawn_target(place_at(angle_deg));
            let perceivable = Perceivable { center_height_m };
            senses.scene.world.insert(target, perceivable);
            assert_eq!(
                senses.sees().is_some(),
                is_seen,
                "{angle_deg} degrees aside at {distance_m} m"
            );
        }
    }
}

#[test]
fn an_observer_that_looks_down_sees_what_is_below_and_not_what_is_ahead() {
    let mut senses = Senses::new();
    let ahead = senses.spawn_target([0.0, 0.0, -8.0]);
    assert_eq!(senses.sees(), Some(ahead));
    let looks_down = Quat::from_rotation_x((-80_f32).to_radians());
    let observer = senses.observer;
    let mut place = Transform::at(0.0, 3.0, 0.0);
    place.rotation = looks_down;
    senses.scene.world.insert(observer, place);
    assert_eq!(senses.sees(), None);
    let below = senses.spawn_target([0.0, 0.0, -1.0]);
    assert_eq!(senses.sees(), Some(below));
}
