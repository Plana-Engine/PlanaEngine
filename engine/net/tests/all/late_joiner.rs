//! What someone sees who joins a host whose world has changed, or changes then.

use std::rc::Rc;

use plana_core::asset_path::PrefabPath;
use plana_core::files::MemoryFiles;
use plana_core::person_id::PersonId;
use plana_core::uuid::Uuid;
use plana_net::line::LineConditions;
use plana_net::loopback::LoopbackNetwork;
use plana_net::{NetAddress, Session, SessionConfig, SessionState};
use plana_world::components::{ChildOf, Replicated, Transform};
use plana_world::entity::EntityRef;
use plana_world::prefab::SpawnOptions;
use plana_world::world::World;

use crate::TICK_SEC;

const TOWN: &str = "town";
const DOOR: Uuid = Uuid { high: 7, low: 1 };
const LAMP: Uuid = Uuid { high: 7, low: 2 };

const CRATE: &str = r#"{"schema_version": 5, "entities": [
    {"uuid": "11111111-1111-4111-8111-111111111111", "name": "Crate", "components": {
        "Transform": {}, "Replicated": {}}},
    {"uuid": "22222222-2222-4222-8222-222222222222", "name": "Lid", "components": {
        "Transform": {}, "ChildOf": {"parent": "11111111-1111-4111-8111-111111111111"}, "Replicated": {}}}]}"#;

fn crate_path() -> PrefabPath {
    PrefabPath::from_text("game://prefabs/crate.prefab.json")
}

fn config() -> SessionConfig {
    SessionConfig {
        game_name: "test_game".into(),
        ..SessionConfig::default()
    }
}
fn person(name: &str) -> Vec<PersonId> {
    vec![PersonId(Uuid::from_name(name))]
}

struct Machine {
    world: World,
    session: Session,
}

impl Machine {
    fn new(session: Session) -> Self {
        let files = MemoryFiles::default();
        files.set(crate_path().as_str(), CRATE);
        let mut world = World::new(1);
        world.prefabs.files = Some(Rc::new(files));
        Self { world, session }
    }

    /// What the scene file holds: a door at 50, and a lamp at 2 that is a child of the door or stands alone at 50.
    fn read_scene(&mut self, lamp_is_child: bool) {
        self.world.clear();
        self.world.set_local_peer(self.session.local_peer());
        for (id, name) in [(DOOR, "Door"), (LAMP, "Lamp")] {
            let entity = self.world.spawn_with_uuid(name, id).unwrap();
            self.world.insert(entity, Transform::default());
            self.world.insert(entity, Replicated::default());
            self.place(id, 50.0);
        }
        if lamp_is_child {
            self.attach_lamp(2.0);
        }
    }
    fn attach_lamp(&mut self, x: f64) {
        let lamp = self.world.entities().find_by_uuid(LAMP).unwrap();
        let parent = Some(EntityRef::to(DOOR));
        self.world.insert(lamp, ChildOf { parent });
        self.place(LAMP, x);
    }

    fn frame(&mut self, now_sec: f64, lamp_is_child: bool, rules: impl FnOnce(&mut World)) {
        self.session.receive(&self.world, now_sec);
        if let Some(scene) = self.session.take_scene_to_load() {
            self.read_scene(lamp_is_child);
            self.session.enter_scene(&mut self.world, &scene);
        }
        self.session.begin_tick(&mut self.world);
        rules(&mut self.world);
        self.world.apply_commands();
        self.session.end_tick(&mut self.world);
        self.session.send(now_sec);
    }

    fn has(&self, id: Uuid) -> bool {
        self.world.entities().find_by_uuid(id).is_some()
    }
    fn place(&mut self, id: Uuid, x: f64) {
        let entity = self.world.entities().find_by_uuid(id).unwrap();
        let mut transform = self.world.get_mut::<Transform>(entity).unwrap();
        transform.edit(|transform| {
            transform.position.x = x;
            transform.mark_teleported();
        });
    }
    fn local_x(&self, id: Uuid) -> f64 {
        let entity = self.world.entities().find_by_uuid(id).unwrap();
        self.world.expect::<Transform>(entity).position.x
    }
    fn lamp_is_attached(&self) -> bool {
        let lamp = self.world.entities().find_by_uuid(LAMP).unwrap();
        self.world
            .get::<ChildOf>(lamp)
            .is_some_and(|link| link.parent.is_some())
    }
    /// In the world, not in the space of the parent.
    fn lamp_x(&self) -> f64 {
        let of_parent = if self.lamp_is_attached() {
            self.local_x(DOOR)
        } else {
            0.0
        };
        of_parent + self.local_x(LAMP)
    }
}

struct Room {
    network: LoopbackNetwork,
    address: NetAddress,
    host: Machine,
    guest: Option<Machine>,
    lamp_is_child: bool,
}

impl Room {
    /// The host changes its scene with `before_hosting` and then lets others join.
    fn new(lamp_is_child: bool, before_hosting: impl FnOnce(&mut Machine)) -> Self {
        let network = LoopbackNetwork::new(LineConditions {
            latency_sec: 0.03,
            ..LineConditions::default()
        });
        let transport = network.make_transport();
        let address = transport.address();
        let mut host = Machine::new(Session::host(Box::new(transport), config(), person("ann")));
        host.read_scene(lamp_is_child);
        before_hosting(&mut host);
        host.session.enter_scene(&mut host.world, TOWN);
        Self {
            network,
            address,
            host,
            guest: None,
            lamp_is_child,
        }
    }

    fn step(&mut self, host_rules: impl FnOnce(&mut World)) {
        self.network.advance_time(TICK_SEC);
        let now_sec = self.network.now_sec();
        self.host.frame(now_sec, self.lamp_is_child, host_rules);
        if let Some(guest) = &mut self.guest {
            guest.frame(now_sec, self.lamp_is_child, |_| {});
        }
    }
    fn run(&mut self, frames: u32) {
        (0..frames).for_each(|_| self.step(|_| {}));
    }
    /// Until the guest has loaded the scene of the host.
    fn join(&mut self) {
        let transport = Box::new(self.network.make_transport());
        let session = Session::join(transport, self.address, config(), person("ben"));
        self.guest = Some(Machine::new(session));
        for _ in 0..600 {
            self.step(|_| {});
            if self.guest().session.state() == SessionState::Playing {
                return;
            }
        }
        panic!("the guest did not get in");
    }
    fn guest(&self) -> &Machine {
        self.guest.as_ref().unwrap()
    }
}

fn despawn(world: &mut World, id: Uuid) {
    if let Some(entity) = world.entities().find_by_uuid(id) {
        world.despawn(entity);
    }
}

/// At some of these moments the host has taken `Ready` and has not yet told the guest of the lamp.
#[test]
fn what_is_despawned_while_someone_joins_goes_there_too() {
    for frames_after_load in 0..20 {
        let mut room = Room::new(false, |_| {});
        room.join();
        assert!(room.guest().has(LAMP));
        room.run(frames_after_load);
        room.step(|world| despawn(world, LAMP));
        assert!(!room.host.has(LAMP));
        room.run(120);
        assert!(room.guest().has(DOOR));
        assert!(
            !room.guest().has(LAMP),
            "despawned {frames_after_load} frames after the guest had loaded"
        );
    }
}

#[test]
fn a_component_removed_before_hosting_goes_there_too() {
    let mut room = Room::new(true, |host| {
        let lamp = host.world.entities().find_by_uuid(LAMP).unwrap();
        host.world.remove::<ChildOf>(lamp);
        host.place(LAMP, 80.0);
    });
    assert!(!room.host.lamp_is_attached());
    room.join();
    room.run(120);
    assert!((room.guest().local_x(LAMP) - 80.0).abs() < 0.01);
    assert!(!room.guest().lamp_is_attached());
}

fn spawn_crate(host: &mut Machine) -> [Uuid; 2] {
    let commands = host.world.commands();
    let root = commands.spawn_prefab(&crate_path(), SpawnOptions::default());
    host.world.apply_commands();
    let lid = host.world.find_by_name("Lid").unwrap();
    [root.id, host.world.entities().uuid(lid).unwrap()]
}

#[test]
fn a_spawned_prefab_comes_without_the_part_it_has_lost() {
    let mut room = Room::new(false, |_| {});
    let [root, lid] = spawn_crate(&mut room.host);
    room.run(10);
    room.step(|world| despawn(world, lid));
    assert!(room.host.has(root) && !room.host.has(lid));
    room.join();
    room.run(120);
    assert!(room.guest().has(root));
    assert!(!room.guest().has(lid));
}

#[test]
fn a_part_that_outlives_its_prefab_comes_alone() {
    let mut room = Room::new(false, |_| {});
    let [root, lid] = spawn_crate(&mut room.host);
    room.run(10);
    room.step(|world| {
        let part = world.entities().find_by_uuid(lid).unwrap();
        world.remove::<ChildOf>(part);
        despawn(world, root);
    });
    assert!(!room.host.has(root) && room.host.has(lid));
    room.join();
    room.run(120);
    assert!(room.guest().has(lid) && !room.guest().has(root));
}

/// The lamp moves 1 m when it is hung on the door, and nowhere else.
#[test]
fn a_new_parent_does_not_throw_the_child_away() {
    let mut room = Room::new(false, |_| {});
    room.join();
    room.run(60);
    assert!((room.guest().lamp_x() - 50.0).abs() < 0.01);
    room.host.attach_lamp(1.0);
    assert!((room.host.lamp_x() - 51.0).abs() < 0.01);
    for frame in 0..60 {
        room.run(1);
        let x = room.guest().lamp_x();
        assert!((49.9..51.1).contains(&x), "at {x} after {frame} frames");
    }
    assert!(room.guest().lamp_is_attached());
}
