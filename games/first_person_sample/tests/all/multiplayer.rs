use first_person_sample::{FirstPersonSample, Projectile};
use plana_anim::components::LeaderPose;
use plana_core::math::Vec2;
use plana_core::person_id::PersonId;
use plana_platform::input::KeyCode;
use plana_playtest::multiplayer::{ANN, BEN, GameMachine, GameTable};
use plana_world::components::Transform;
use plana_world::entity::EntityId;

fn shows_body_of(machine: &GameMachine, person: PersonId) -> bool {
    let character = machine.character_of(person);
    let entities = machine.world.entities();
    let poses = machine.world.query::<(EntityId, &LeaderPose)>();
    let mut bodies = poses.iter();
    let body = bodies.find(|(_, pose)| entities.resolve(&pose.leader) == Some(character));
    machine
        .world
        .is_shown(body.expect("a character has a body").0)
}

fn balls(machine: &GameMachine) -> Vec<EntityId> {
    let balls = machine.world.query::<(EntityId, &Projectile)>();
    balls.iter().map(|(ball, _)| ball).collect()
}

#[test]
fn two_people_see_each_other_and_shoot_the_same_crates() {
    let outputs = tempfile::tempdir().unwrap();
    let mut table = GameTable::in_first_scene(|| Box::new(FirstPersonSample), outputs.path());
    for (machine, own, other) in [(&table.host, ANN, BEN), (&table.guest, BEN, ANN)] {
        assert!(!shows_body_of(machine, own));
        assert!(shows_body_of(machine, other));
        assert!(machine.world.find_by_name("FirstPersonGun").is_some());
    }

    let crate_before = table.host.place_named("Crate3");
    // Past Ann, then in front of the crate.
    table.guest.stick = Vec2::new(0.0, 1.0);
    table.frames(60);
    table.guest.stick = Vec2::new(-1.0, 0.0);
    table.frames_until("Ben stands before the crate", |table| {
        table.guest.place_of(BEN).x < crate_before.x
    });
    table.guest.stick = Vec2::ZERO;
    table.frames(20);
    table.guest.key = Some(KeyCode::MouseLeft);
    table.frames(1);
    table.guest.key = None;
    table.frames_until("both see the ball", |table| {
        balls(&table.host).len() == 1 && balls(&table.guest).len() == 1
    });
    let seen_ball = balls(&table.guest)[0];
    assert!(table.guest.world.is_steered_elsewhere(seen_ball));
    let scale_of = |machine: &GameMachine, ball| machine.world.expect::<Transform>(ball).scale;
    let flying_ball = balls(&table.host)[0];
    assert_eq!(
        scale_of(&table.guest, seen_ball),
        scale_of(&table.host, flying_ball)
    );
    table.frames_until("the guest sees the ball hit", |table| {
        table
            .guest
            .world
            .expect::<Projectile>(seen_ball)
            .showed_impact
    });
    table.frames(240);
    let (host, guest) = (&table.host, &table.guest);
    assert!(host.place_named("Crate3").distance_to(crate_before) > 0.05);
    for name in ["Crate1", "Crate2", "Crate3"] {
        let apart = host.place_named(name).distance_to(guest.place_named(name));
        assert!(apart < 0.02, "{name} is {apart} m apart");
    }

    table.host.key = Some(KeyCode::MouseLeft);
    table.frames(1);
    table.host.key = None;
    table.frames_until("the guest sees the ball of the host", |table| {
        balls(&table.guest).len() == 2
    });
    // Each ball lives for 6 s.
    table.frames_until("the balls are gone", |table| {
        balls(&table.host).is_empty() && balls(&table.guest).is_empty()
    });
}
