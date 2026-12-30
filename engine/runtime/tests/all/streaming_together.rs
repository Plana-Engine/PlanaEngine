//! Two players in the town of `streaming`: each machine has what is near its own player, and the host what is near both.

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{DVec3, Quat, Vec2, Vec3, WorldPosition};
use plana_core::uuid::Uuid;
use plana_physics::requests::{SetBodyVelocityRequest, TeleportRequest};
use plana_playtest::multiplayer::{ANN, BEN, GameMachine, GameTable};
use plana_world::components::Transform;
use plana_world::entity::EntityRef;

use crate::arena::{ArenaGame, Disk};
use crate::streaming::{
    BLOCK_M, COLUMNS, CRATE, FAST_MPS, OTHER, ROWS, at, block_in_row, entity, frames_for, uuid,
    write_town,
};

const FAR_ROW: usize = 40;

fn crate_in_row(row: usize) -> Uuid {
    uuid(CRATE, row * COLUMNS)
}

fn start_together() -> (Disk, GameTable) {
    let disk = Disk::new();
    let start = json_object! { "Transform": at(2.0, 0.0, 0.0), "PlayerStart": Json::object() };
    write_town(&disk, ROWS, vec![entity(uuid(OTHER, 1), "Start 2", start)]);
    let machine = |person, folder: &str, scene: Option<String>| {
        let mut config = disk.config();
        config.scene = scene;
        config.files.save_folder = Some(disk.folder.path().join(folder));
        GameMachine::new(Box::new(ArenaGame), person, config)
    };
    let scene = disk.config().scene;
    let mut table = GameTable::new(machine(ANN, "ann", scene), machine(BEN, "ben", None));
    table.wait_for_both_characters();
    for machine in [&mut table.host, &mut table.guest] {
        let speed = json_object! { "speed_mps": FAST_MPS };
        machine.patch_tuning("hero", &speed).unwrap();
    }
    table.frames(60);
    (disk, table)
}

fn is_here(machine: &GameMachine, id: Uuid) -> bool {
    machine.world.entities().find_by_uuid(id).is_some()
}
fn place_of(machine: &GameMachine, id: Uuid) -> WorldPosition {
    let entity = machine.world.entities().find_by_uuid(id);
    let entity = entity.expect("it is in the world");
    machine.world.expect::<Transform>(entity).position
}

fn run_to(table: &mut GameTable, runs: fn(&mut GameTable) -> &mut GameMachine, row: usize) {
    runs(table).stick = Vec2::new(0.0, 1.0);
    table.frames(frames_for(row as f64 * BLOCK_M) as u32);
    runs(table).stick = Vec2::ZERO;
    table.frames(60);
}

#[test]
fn each_machine_has_what_is_near_its_player_and_the_host_what_is_near_both() {
    let (_disk, mut table) = start_together();
    let (near, far) = (block_in_row(0), block_in_row(FAR_ROW));
    assert!(is_here(&table.host, near) && is_here(&table.guest, near));
    assert!(!is_here(&table.host, far) && !is_here(&table.guest, far));

    run_to(&mut table, |table| &mut table.guest, FAR_ROW);
    assert!(is_here(&table.host, near) && !is_here(&table.guest, near));
    assert!(is_here(&table.host, far) && is_here(&table.guest, far));
    let middle = block_in_row(FAR_ROW / 2);
    assert!(!is_here(&table.host, middle) && !is_here(&table.guest, middle));
}

#[test]
fn a_guest_finds_what_the_host_did_while_they_were_away() {
    let (_disk, mut table) = start_together();
    run_to(&mut table, |table| &mut table.host, FAR_ROW);
    let (moved, gone) = (crate_in_row(FAR_ROW), crate_in_row(FAR_ROW + 1));
    assert!(!is_here(&table.guest, moved));
    let world = &mut table.host.world;
    let gone_here = world.entities().find_by_uuid(gone).unwrap();
    world.despawn(gone_here);
    let before = place_of(&table.host, moved);
    table.host.world.send_request(TeleportRequest {
        target: EntityRef::to(moved),
        position: before + DVec3::X * 4.0,
        rotation: Quat::IDENTITY,
    });
    table.frames(60);

    run_to(&mut table, |table| &mut table.guest, FAR_ROW);
    let at_host = place_of(&table.host, moved);
    assert!(at_host.distance_to(place_of(&table.guest, moved)) < 0.05);
    assert!((at_host.x - before.x - 4.0).abs() < 0.1, "{at_host:?}");
    assert!(!is_here(&table.guest, gone));
    assert!(!table.guest.world.entities().is_parked(gone));
}

#[test]
fn a_guest_who_joins_late_gets_the_level_as_it_is() {
    let (disk, mut table) = start_together();
    table.end_guest();
    let gone = crate_in_row(0);
    let world = &mut table.host.world;
    let gone_here = world.entities().find_by_uuid(gone).unwrap();
    world.despawn(gone_here);
    let still_there = uuid(CRATE, 1);
    run_to(&mut table, |table| &mut table.host, FAR_ROW);
    assert!(table.host.world.entities().is_parked(still_there));
    let mut config = disk.config();
    config.scene = None;
    config.files.save_folder = Some(disk.folder.path().join("ben"));
    table.join_again(GameMachine::new(Box::new(ArenaGame), BEN, config));
    table.wait_for_both_characters();
    table.frames(60);
    assert!(is_here(&table.guest, still_there) && is_here(&table.host, still_there));
    assert!(!is_here(&table.guest, gone));
    assert!(!is_here(&table.guest, block_in_row(FAR_ROW)));
    assert!(is_here(&table.host, block_in_row(FAR_ROW)));
}

#[test]
fn a_guest_hears_only_of_what_is_near() {
    let (_disk, mut table) = start_together();
    run_to(&mut table, |table| &mut table.host, FAR_ROW);
    let mut count_bytes_while_moving = |row: usize| {
        let crates = (0..COLUMNS * 2).map(|index| uuid(CRATE, row * COLUMNS + index));
        for id in crates {
            table.host.world.send_request(SetBodyVelocityRequest {
                target: EntityRef::to(id),
                linear_velocity_mps: Some(Vec3::Y * 20.0),
                ..SetBodyVelocityRequest::default()
            });
        }
        table.frames(120);
        table.host.sent_traffic().unwrap().bytes
    };
    let far = count_bytes_while_moving(FAR_ROW);
    let near = count_bytes_while_moving(0);
    assert!(
        near > far * 2,
        "{far} bytes a second for what is far, {near} for what is near"
    );
}
