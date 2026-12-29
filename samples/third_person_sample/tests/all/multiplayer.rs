use plana_anim::components::LocomotionInputRuntime;
use plana_core::math::{Vec2, WorldPosition};
use plana_physics::character::CharacterMovementRuntime;
use plana_physics::requests::TeleportRequest;
use plana_playtest::multiplayer::{ANN, BEN, GameTable};
use third_person_sample::ThirdPersonSample;

#[test]
fn two_people_walk_and_push_crates_in_one_level() {
    let outputs = tempfile::tempdir().unwrap();
    let mut table = GameTable::in_first_scene(|| Box::new(ThirdPersonSample), outputs.path());
    let start_of_ann = table.host.place_of(ANN);
    assert!(start_of_ann.x.abs() < 0.01);
    assert!(start_of_ann.distance_to(table.host.place_of(BEN)) > 1.0);

    // Up to the crates, 3 m ahead of the row of starts, and through them.
    let crate_before = table.host.place_named("Crate2");
    table.guest.stick = Vec2::new(1.0, 0.0);
    const TURN_WIDTH_M: f64 = 1.2;
    table.frames_until("Ben can turn towards the crate", |table| {
        table.guest.place_of(BEN).x > crate_before.x - TURN_WIDTH_M
    });
    let host = &table.host;
    let ben = host.character_of(BEN);
    let seen_walk = host.world.expect::<CharacterMovementRuntime>(ben);
    assert!(seen_walk.speed_over_ground_mps > 1.0);
    let seen_input = host.world.expect::<LocomotionInputRuntime>(ben);
    assert!(seen_input.locomotion_speed_mps > 1.0);
    assert!(seen_input.on_ground);
    table.guest.stick = Vec2::new(0.0, 1.0);
    table.frames(300);
    table.guest.stick = Vec2::ZERO;
    table.frames(60);

    let (host, guest) = (&table.host, &table.guest);
    assert!(host.place_named("Crate2").distance_to(crate_before) > 0.2);
    for name in ["Crate1", "Crate2", "Crate3"] {
        let apart = host.place_named(name).distance_to(guest.place_named(name));
        assert!(apart < 0.02, "{name} is {apart} m apart");
    }
    assert!(host.place_of(BEN).distance_to(guest.place_of(BEN)) < 0.02);
}

#[test]
fn a_guest_who_falls_off_the_level_starts_again() {
    let outputs = tempfile::tempdir().unwrap();
    let mut table = GameTable::in_first_scene(|| Box::new(ThirdPersonSample), outputs.path());
    let fallen = table.guest.character_of(BEN);
    let world = &mut table.guest.world;
    let target = world.entities().make_ref(fallen);
    world.send_request(TeleportRequest {
        target,
        position: WorldPosition::new(100.0, -19.0, 0.0),
        ..TeleportRequest::default()
    });
    table.frames_until("Ben starts again", |table| {
        !table.guest.world.entities().is_alive(fallen) && table.guest.has_both_characters()
    });
    table.frames(30);
    let guest = &table.guest;
    let start = guest.place_of(BEN);
    assert!(start.y > -0.1);
    assert!(!guest.world.is_steered_elsewhere(guest.character_of(BEN)));

    table.guest.stick = Vec2::new(0.0, -1.0);
    table.frames(120);
    assert!(table.host.place_of(BEN).z > start.z + 0.5);
}
