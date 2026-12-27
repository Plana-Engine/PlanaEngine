use first_person_sample::{FirstPersonSample, Projectile, ProjectileLauncher, WeaponHolder};
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_physics::components::{Collider, RigidBody};
use plana_platform::input::KeyCode;
use plana_playtest::{Held, Playtest};
use plana_render_extract::ParticleInstances;
use plana_world::components::Transform;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::prefab::Prefab;

const FIRE: Held = Held {
    keys: &[KeyCode::MouseLeft],
    ..Held::NOTHING
};

fn start() -> Playtest {
    Playtest::new(Box::new(FirstPersonSample))
}
fn live_balls(play: &Playtest) -> usize {
    let balls = play.world.query::<&Projectile>();
    balls
        .iter()
        .filter(|ball| ball.remaining_lifetime_sec > 0.0)
        .count()
}
fn shots(play: &Playtest) -> u32 {
    play.get::<ProjectileLauncher>(play.named("Gun"))
        .shots_fired
}
fn crates(play: &Playtest) -> Vec<(EntityId, WorldPosition)> {
    let places = play.world.query::<(EntityId, &Transform)>();
    places
        .iter()
        .filter(|&(entity, _)| play.world.name_of(entity).starts_with("Crate"))
        .map(|(entity, place)| (entity, place.position))
        .collect()
}
fn wall(play: &mut Playtest, name: &str, position: WorldPosition, half_extents_m: Vec3) {
    let world = play.world_and_edits().0;
    let wall = world.spawn(name);
    world.insert(
        wall,
        Transform {
            position,
            ..Transform::default()
        },
    );
    world.insert(
        wall,
        Collider {
            half_extents_m,
            ..Collider::default()
        },
    );
}

#[test]
fn a_ball_knocks_the_crates() {
    let mut play = start();
    assert_eq!((shots(&play), live_balls(&play)), (0, 0));
    play.ticks(60);
    let before = crates(&play);
    assert_eq!(before.len(), 3);

    play.hold(1, FIRE);
    assert_eq!((shots(&play), live_balls(&play)), (1, 1));
    let ball = play.named("Projectile1");
    let launcher = &play.get::<Projectile>(ball).launcher;
    assert_eq!(
        play.world.entities().resolve(launcher),
        Some(play.named("Gun"))
    );
    assert_eq!(
        play.get::<Prefab>(ball).path.as_str(),
        "game://prefabs/projectile_ball.prefab.json"
    );
    let body = play.get::<RigidBody>(ball);
    assert!(body.continuous_collision_detection);
    assert!(body.initial_linear_velocity_mps.z < -1.0);

    play.ticks(45);
    let hit = play.get::<Projectile>(ball).first_hit;
    let hit = play
        .world
        .entities()
        .resolve(&hit)
        .expect("the ball hit something");
    assert!(play.world.name_of(hit).starts_with("Crate"));
    let moved_m = before
        .iter()
        .map(|&(entity, before)| play.position(entity).offset_from(before).length())
        .fold(0.0, f64::max);
    assert!(moved_m > 0.1, "{moved_m}");
}

#[test]
fn a_character_without_a_weapon_shows_no_gun_and_does_not_fire() {
    let mut play = start();
    let character = play.named("FirstPersonCharacter");
    let gun = play.world.entities().make_ref(play.named("Gun"));
    let equip = |play: &mut Playtest, weapon| {
        let world = play.world_and_edits().0;
        world.get_mut::<WeaponHolder>(character).unwrap().equipped = weapon;
    };
    equip(&mut play, EntityRef::default());
    play.hold(1, FIRE);
    play.ticks(1);
    assert_eq!((shots(&play), live_balls(&play)), (0, 0));
    assert_eq!(play.find("FirstPersonGun"), None);

    equip(&mut play, gun);
    play.hold(1, FIRE);
    assert_eq!(shots(&play), 1);
    assert!(play.find("FirstPersonGun").is_some());
}

#[test]
fn a_ball_fired_against_a_wall_stays_on_the_players_side_of_it() {
    const WALL_FACE_Z: f64 = 19.0;
    let mut play = start();
    let at = |y, z| WorldPosition::new(60.0, y, z);
    let half_wall = Vec3::new(3.0, 3.0, 0.1);
    wall(&mut play, "Wall", at(10.0, WALL_FACE_Z - 0.1), half_wall);
    wall(&mut play, "Floor", at(7.0, 20.0), Vec3::new(3.0, 0.5, 3.0));
    let player = play.named("FirstPersonCharacter");
    play.teleport(player, at(7.55, 20.0), Quat::IDENTITY);
    play.hold(60, Held::FORWARD);
    assert!(play.position(player).z < WALL_FACE_Z + 0.6);

    play.hold(1, FIRE);
    let ball = play.named("Projectile1");
    for _ in 0..30 {
        assert!(play.position(ball).z > WALL_FACE_Z);
        play.ticks(1);
    }
}

#[test]
fn balls_expire_and_no_more_than_the_limit_are_alive() {
    let mut play = start();
    let gun = play.named("Gun");
    let launcher = play
        .world_and_edits()
        .0
        .get_mut::<ProjectileLauncher>(gun)
        .unwrap();
    launcher.fire_interval_sec = 0.0;
    launcher.max_live_projectiles = 2;
    launcher.projectile_lifetime_sec = 0.5;
    for _ in 0..3 {
        play.hold(1, FIRE);
        play.ticks(1);
    }
    assert_eq!((shots(&play), live_balls(&play)), (3, 2));
    assert_eq!(play.find("Projectile1"), None);
    play.ticks(40);
    assert_eq!(play.world.query::<&Projectile>().iter().count(), 0);
}

#[test]
fn a_gun_whose_shot_count_starts_over_still_fires() {
    let mut play = start();
    let gun = play.named("Gun");
    let launcher = play.world.get_mut::<ProjectileLauncher>(gun).unwrap();
    launcher.shots_fired = u32::MAX;
    launcher.shots_launched = u32::MAX;
    play.hold(1, FIRE);
    assert_eq!((shots(&play), live_balls(&play)), (0, 1));
}

#[test]
fn a_shot_flashes_at_the_muzzle_and_throws_debris_where_it_hits() {
    let mut play = start();
    play.ticks(30);
    let flash = play
        .world
        .entities()
        .uuid(play.named("MuzzleFlash"))
        .unwrap();
    let flashed = |play: &Playtest| {
        let playing = play.world.resource::<ParticleInstances>().unwrap();
        let flash = playing.by_entity.values().find(|one| one.entity == flash);
        flash.map_or(0, |flash| {
            flash.states.iter().map(|state| state.spawned_total).sum()
        })
    };
    let debris = |play: &Playtest| -> u64 {
        let playing = play.world.resource::<ParticleInstances>().unwrap();
        let states = playing
            .by_entity
            .values()
            .filter(|one| {
                one.effect_path.as_deref() == Some("game://particles/impact_debris.particle.json")
            })
            .flat_map(|one| &one.states);
        states.map(|state| state.spawned_total).sum()
    };
    assert_eq!(flashed(&play), 0);
    play.hold(1, FIRE);
    assert_eq!((flashed(&play), debris(&play)), (10, 0));
    let mut most_debris = 0;
    for _ in 0..30 {
        play.ticks(1);
        most_debris = most_debris.max(debris(&play));
    }
    assert_eq!(flashed(&play), 10);
    assert!(most_debris >= 16, "{most_debris}");
}
