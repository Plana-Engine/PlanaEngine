//! What a character does shows on the machines that do not steer it, once and at the same place.

use plana_anim::components::{AnimationMontageMessage, AnimationMontageRequest, MontageSlot};
use plana_core::asset_path::AnimationClipPath;
use plana_core::math::Vec3;
use plana_net::LineConditions;
use plana_physics::physics_world::PhysicsWorld;
use plana_physics::ragdoll::{RagdollRuntime, RagdollState};
use plana_physics::requests::RagdollActivateRequest;
use plana_playtest::multiplayer::{BEN, GameMachine, GameTable};
use plana_world::components::Transform;

use crate::multiplayer::Disk;

fn table() -> (Disk, GameTable) {
    let disk = Disk::new();
    let mut table = disk.table();
    for machine in [&mut table.host, &mut table.guest] {
        machine.set_line_conditions(LineConditions {
            latency_sec: 0.05,
            loss_rate: 0.05,
            ..LineConditions::default()
        });
    }
    table.wait_for_both_characters();
    table.frames(60);
    (disk, table)
}

fn ragdoll_of_ben(machine: &GameMachine) -> &RagdollRuntime {
    machine.world.expect(machine.character_of(BEN))
}

/// The first limb is the pelvis.
fn has_limbs(machine: &GameMachine) -> bool {
    let physics: &PhysicsWorld = machine.world.resource().unwrap();
    let limbs = physics.ragdoll_limb_poses(machine.character_of(BEN));
    !limbs.is_empty()
}
fn pelvis_apart_m(table: &GameTable) -> f64 {
    let [host, guest] = [&table.host, &table.guest].map(|machine| {
        let physics: &PhysicsWorld = machine.world.resource().unwrap();
        physics.ragdoll_limb_poses(machine.character_of(BEN))[0].position
    });
    host.distance_to(guest)
}

/// A rule that runs on every machine asks each of them for the same montage.
#[test]
fn a_montage_plays_once_on_every_machine() {
    let (_disk, mut table) = table();
    let clip = AnimationClipPath::from_text("game://animations/hit.anim.glb");
    let mut starts = [0, 0];
    for frame in 0..60 {
        if frame == 0 {
            for machine in [&mut table.host, &mut table.guest] {
                let target = machine.world.entities().make_ref(machine.character_of(BEN));
                let montage = AnimationMontageRequest::clip(target, &clip, MontageSlot::UpperBody);
                machine.world.send_request(montage);
            }
        }
        table.frames(1);
        for (count, machine) in starts.iter_mut().zip([&table.host, &table.guest]) {
            let montages = machine.world.messages::<AnimationMontageMessage>();
            *count += montages.len();
            assert!(montages.iter().all(|it| it.montage.is_some()));
        }
    }
    assert_eq!(starts, [1, 1]);
}

#[test]
fn a_ragdoll_falls_on_every_machine_and_gets_up_at_one_place() {
    let (_disk, mut table) = table();
    for machine in [&mut table.host, &mut table.guest] {
        let target = machine.world.entities().make_ref(machine.character_of(BEN));
        machine.world.send_request(RagdollActivateRequest {
            target,
            impulse_ns: Vec3::new(250.0, 100.0, 60.0),
        });
    }
    let start = table.guest.place_of(BEN);
    table.frames(1);
    assert!(has_limbs(&table.guest));
    assert!(
        !has_limbs(&table.host),
        "the host waits for the word of Ben"
    );
    table.frames_until("the host sees Ben fall", |table| has_limbs(&table.host));

    let mut apart_m: f64 = 0.0;
    for _ in 0..1200 {
        if !ragdoll_of_ben(&table.guest).is_physics_active() {
            break;
        }
        apart_m = pelvis_apart_m(&table);
        table.frames(1);
    }
    assert!(ragdoll_of_ben(&table.guest).is_recovering());
    assert!(apart_m < 0.25, "lies {apart_m} m from where Ben sees it");
    let lies_at = table.guest.place_of(BEN);
    assert!(lies_at.distance_to(start) > 0.5, "{lies_at:?}");

    table.frames_until("the host sees Ben get up", |table| {
        ragdoll_of_ben(&table.host).is_recovering()
    });
    assert!(!has_limbs(&table.host));
    let [here, there] = [&table.host, &table.guest].map(|machine| {
        let place: &Transform = machine.world.expect(machine.character_of(BEN));
        (place.clone(), ragdoll_of_ben(machine).state)
    });
    assert!(here.0.position.distance_to(there.0.position) < 0.01);
    assert!(here.0.rotation.angle_between(there.0.rotation) < 0.02);
    assert_eq!(here.1, there.1);
    table.frames_until("Ben stands", |table| {
        let machines = [&table.host, &table.guest];
        machines
            .iter()
            .all(|machine| ragdoll_of_ben(machine).state == RagdollState::Inactive)
    });
}
