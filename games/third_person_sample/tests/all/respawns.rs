use plana_gameplay::camera_rig::{CameraRig, ThirdPersonCamera, ThirdPersonCameraRuntime};
use plana_gameplay::player::{Player, Players};
use plana_gameplay::player_spawn::PlayerStart;
use plana_playtest::Playtest;
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use plana_world::query::With;
use third_person_sample::{FallRespawn, FallRespawnPending, ThirdPersonSample};

use crate::session::Session;

fn controlled(play: &Playtest) -> Option<EntityId> {
    let player = play.get::<Player>(play.named("PlayerSlot0"));
    play.world.entities().resolve(&player.controlled)
}
fn waits_for_a_character(play: &Playtest) -> bool {
    play.world
        .has::<FallRespawnPending>(play.named("PlayerSlot0"))
}
fn raise_the_abyss(session: &mut Session) {
    let player = session.player;
    let world = session.world_and_edits().0;
    world.get_mut::<FallRespawn>(player).unwrap().min_height_m = 100.0;
}

#[test]
fn a_fallen_player_gets_a_new_character_at_the_start_and_the_camera_follows_it() {
    let mut session = Session::new();
    let joined = session.player;
    let camera = session.named("PlayerCamera");
    let followed = |session: &Session| {
        let rig = session.get::<ThirdPersonCamera>(camera);
        rig.followed(&Players::of(&session.world))
    };
    assert_eq!(controlled(&session), Some(joined));
    assert_eq!(followed(&session), Some(joined));
    let start = session.at();
    session.ticks(5);

    session.place_player(start.x, -30.0, start.z, 0.0);
    let camera_serial = session.get::<Transform>(camera).teleport_serial;
    session.ticks(3);
    assert!(!session.world.entities().is_alive(joined));
    let respawned = controlled(&session).unwrap();
    assert_ne!(respawned, joined);
    assert!(session.position(respawned).distance_to(start) < 0.5);
    assert_eq!(followed(&session), Some(respawned));
    let look = session.get::<ThirdPersonCameraRuntime>(camera);
    assert_eq!(
        session.world.entities().resolve(&look.followed),
        Some(respawned)
    );
    assert!(session.get::<Transform>(camera).teleport_serial > camera_serial);
}

#[test]
fn a_character_that_falls_on_the_only_start_is_replaced_there_in_the_same_tick() {
    let mut session = Session::new();
    let joined = session.player;
    session.ticks(5);
    let standing = session.at();
    raise_the_abyss(&mut session);
    session.ticks(1);
    assert!(!session.world.entities().is_alive(joined));
    let respawned = controlled(&session).unwrap();
    assert!(session.position(respawned).distance_to(standing) < 0.5);
    assert!(!waits_for_a_character(&session));
}

#[test]
fn without_a_start_a_player_controls_nothing() {
    let mut empty = Playtest::before_first_tick(Box::new(ThirdPersonSample), |config| {
        config.scene = None;
    });
    empty.open_empty_scene("empty").unwrap();
    empty.ticks(1);
    assert_eq!(controlled(&empty), None);
    assert_eq!(empty.find("PlayerMannequin"), None);

    let mut session = Session::new();
    let joined = session.player;
    let starts = session
        .world
        .query_filtered::<EntityId, With<PlayerStart>>();
    let starts: Vec<EntityId> = starts.iter().collect();
    assert_ne!(starts, []);
    for start in starts {
        session.world_and_edits().0.despawn(start);
    }
    raise_the_abyss(&mut session);
    session.ticks(2);
    assert!(!session.world.entities().is_alive(joined));
    assert_eq!(controlled(&session), None);
    assert!(!waits_for_a_character(&session));
}
