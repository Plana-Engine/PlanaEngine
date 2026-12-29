mod random_games;

use std::collections::BTreeMap;
use std::rc::Rc;

use plana_core::asset_path::PrefabPath;
use plana_core::bits::{BitWriter, Packed};
use plana_core::files::MemoryFiles;
use plana_core::math::WorldPosition;
use plana_core::random::RandomStream;
use plana_core::uuid::Uuid;
use plana_net::connection::ReceivedState;
use plana_net::connections::{ConnectionEvent, ConnectionsConfig};
use plana_net::line::LineConditions;
use plana_net::loopback::{LoopbackNetwork, LoopbackTransport};
use plana_net::replicated_types::ReplicatedTypes;
use plana_net::replication::WorldReplication;
use plana_net::{ConnectionId, Connections, NetAddress};
use plana_world::components::{Replicated, Transform};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::prefab::SpawnOptions;
use plana_world::world::World;
use plana_world::world::entities::HOST_PEER;
use plana_world::{Component, Reflect, Resource};

use crate::{TICK_SEC, bad_line};

#[derive(Clone, Debug, Reflect, Component)]
struct Life {
    #[field(default = 100.0, range(0.0, 100.0), replicated)]
    points: f32,
    #[field(replicated(owner))]
    fatigue: f32,
    #[field(default = "calm".into(), replicated)]
    mood: String,
    only_here: i32,
}

#[derive(Clone, Debug, Reflect, Component)]
struct Burning {
    #[field(replicated)]
    lit_by: EntityRef,
}

/// Comes before `Burning` in every list of components.
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Burning))]
struct Blaze {
    #[field(replicated)]
    heat: f32,
}

#[derive(Clone, Debug, Reflect, Component)]
#[component(conflicts_with(Burning, Blaze))]
struct Wet {
    #[field(replicated)]
    depth: f32,
}

/// No machine tells the others about it.
#[derive(Clone, Debug, Reflect, Component)]
struct Oven {
    size: f32,
}

#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Oven))]
struct Baking {
    #[field(replicated)]
    minutes: f32,
}

#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Score {
    #[field(replicated)]
    wave: u32,
}

const CRATE: &str = r#"{"schema_version": 5, "entities": [
    {"uuid": "11111111-1111-4111-8111-111111111111", "name": "Crate", "components": {
        "Transform": {}, "Life": {"points": 50.0}, "Replicated": {}}},
    {"uuid": "22222222-2222-4222-8222-222222222222", "name": "Lid", "components": {
        "Transform": {}, "ChildOf": {"parent": "11111111-1111-4111-8111-111111111111"}, "Replicated": {}}}]}"#;

fn crate_path() -> PrefabPath {
    PrefabPath::from_text("game://prefabs/crate.prefab.json")
}

const SCENE_CRATE: Uuid = Uuid { high: 1, low: 1 };
const CHARACTER: Uuid = Uuid { high: 1, low: 2 };

struct Machine {
    world: World,
    address: NetAddress,
    connections: Connections,
    replication: WorldReplication,
    peer_of: BTreeMap<ConnectionId, u32>,
}

impl Machine {
    fn new(transport: &LoopbackTransport, peer: u32) -> Self {
        let files = MemoryFiles::default();
        files.set(crate_path().as_str(), CRATE);
        let mut world = World::new(1);
        world.set_local_peer(peer);
        world.register_component::<Life>();
        world.register_component::<Blaze>();
        world.register_component::<Wet>();
        world.register_component::<Oven>();
        world.register_component::<Baking>();
        world.register_component::<Burning>();
        world.register_game_resource::<Score>();
        world.prefabs.files = Some(Rc::new(files));
        let config = ConnectionsConfig {
            max_incoming: if peer == HOST_PEER { 8 } else { 0 },
            ..ConnectionsConfig::default()
        };
        Self {
            replication: WorldReplication::new(&world, 1),
            world,
            address: transport.address(),
            connections: Connections::new(Box::new(transport.clone()), config),
            peer_of: BTreeMap::new(),
        }
    }

    fn spawn_shared(&mut self, id: Uuid, x: f64) -> EntityId {
        let entity = self.world.spawn_with_uuid("Shared", id).unwrap();
        let transform = Transform {
            position: WorldPosition { x, y: 0.0, z: 0.0 },
            ..Transform::default()
        };
        self.world.insert(entity, transform);
        self.world.insert(entity, Life::default());
        self.world.insert(entity, Replicated::default());
        entity
    }
    fn spawn_crate(&mut self, options: SpawnOptions) -> Uuid {
        let spawned = self.world.commands().spawn_prefab(&crate_path(), options);
        self.world.apply_commands();
        spawned.id
    }

    fn find(&self, id: Uuid) -> EntityId {
        self.world.entities().find_by_uuid(id).unwrap()
    }
    fn has(&self, id: Uuid) -> bool {
        self.world.entities().find_by_uuid(id).is_some()
    }
    fn life(&self, id: Uuid) -> &Life {
        self.world.expect(self.find(id))
    }
    fn life_mut(&mut self, id: Uuid) -> &mut Life {
        self.world.get_mut::<Life>(self.find(id)).unwrap()
    }
    fn place(&self, id: Uuid) -> &Transform {
        self.world.expect(self.find(id))
    }
    fn x(&self, id: Uuid) -> f64 {
        self.place(id).position.x
    }
    fn move_to(&mut self, id: Uuid, x: f64) {
        let mut transform = self.world.get_mut::<Transform>(self.find(id)).unwrap();
        transform.edit(|transform| transform.position.x = x);
    }
    fn give_to(&mut self, id: Uuid, peer: u32) {
        let entity = self.find(id);
        let shared = self.world.get_mut::<Replicated>(entity).unwrap();
        shared.owner_peer = peer;
    }
    fn wave(&self) -> u32 {
        self.world.resource::<Score>().unwrap().wave
    }

    fn tick(&mut self, now_sec: f64, tick: u64, rules: impl FnOnce(&mut Self)) {
        self.connections.receive(now_sec);
        for event in self.connections.take_events() {
            let ConnectionEvent::Opened(connection) = event else {
                panic!("a connection closed");
            };
            let next = self.peer_of.len() as u32 + 1;
            let peer = *self.peer_of.entry(connection).or_insert(next);
            self.replication.add_peer(peer);
        }
        for id in self.connections.list() {
            let connection = self.connections.get_mut(id).unwrap();
            for delivery in connection.take_state_deliveries() {
                self.replication.note_delivery(self.peer_of[&id], delivery);
            }
            for state in connection.take_states() {
                self.replication.receive(self.peer_of[&id], &state).unwrap();
            }
        }
        self.replication.apply_received(&mut self.world);
        rules(self);
        self.world.apply_commands();
        self.replication.restore_decisions(&mut self.world);
        if tick.is_multiple_of(2) {
            self.replication.collect(&mut self.world);
            for id in self.connections.list() {
                let connection = self.connections.get_mut(id).unwrap();
                self.replication
                    .send_to(self.peer_of[&id], tick, connection);
            }
        }
        self.connections.send(now_sec);
    }
}

/// A host, which is the first, and the machines that joined it, all in the same scene.
struct Game {
    network: LoopbackNetwork,
    machines: Vec<Machine>,
    ticks: u64,
}
const HOST: usize = 0;

impl Game {
    fn new(line: LineConditions) -> Self {
        let network = LoopbackNetwork::new(line);
        let host = Machine::new(&network.make_transport(), HOST_PEER);
        Self {
            network,
            machines: vec![host],
            ticks: 0,
        }
    }
    fn join(&mut self) -> usize {
        let place = self.machines.len();
        let mut client = Machine::new(&self.network.make_transport(), place as u32);
        let connection = client.connections.connect(self.machines[HOST].address);
        client.peer_of.insert(connection, HOST_PEER);
        self.machines.push(client);
        place
    }
    fn host(&mut self) -> &mut Machine {
        &mut self.machines[HOST]
    }

    fn tick(&mut self, count: u32) {
        self.tick_with(count, HOST, |_| {});
    }
    /// The rules of a game run on one of the machines.
    fn tick_with(&mut self, count: u32, at: usize, mut rules: impl FnMut(&mut Machine)) {
        for _ in 0..count {
            self.network.advance_time(TICK_SEC);
            self.ticks += 1;
            for (place, machine) in self.machines.iter_mut().enumerate() {
                machine.tick(self.network.now_sec(), self.ticks, |machine| {
                    if place == at {
                        rules(machine);
                    }
                });
            }
        }
    }
}

#[track_caller]
fn assert_near(value: f64, wanted: f64) {
    assert!(
        (value - wanted).abs() < 0.001,
        "{value} instead of {wanted}"
    );
}

#[test]
fn what_the_host_decides_shows_on_every_machine() {
    let mut game = Game::new(LineConditions::default());
    let at_host = game.host().spawn_shared(SCENE_CRATE, 3.0);
    let clients = [game.join(), game.join()];
    for client in clients {
        game.machines[client].spawn_shared(SCENE_CRATE, 0.0);
    }
    game.tick(30);

    let host = game.host();
    let life = host.life_mut(SCENE_CRATE);
    life.points = 12.5;
    life.mood = "angry".into();
    life.only_here = 5;
    host.world.resource_mut::<Score>().unwrap().wave = 7;
    let lit_by = host.world.entities().make_ref(at_host);
    host.world.insert(at_host, Burning { lit_by });
    game.tick(30);

    for client in clients.map(|client| &game.machines[client]) {
        assert_near(client.x(SCENE_CRATE), 3.0);
        let life = client.life(SCENE_CRATE);
        assert_eq!(
            (life.points, &*life.mood, life.only_here),
            (12.5, "angry", 0)
        );
        assert_eq!(client.wave(), 7);
        let entity = client.find(SCENE_CRATE);
        let burning: &Burning = client.world.expect(entity);
        assert_eq!(
            client.world.entities().resolve(&burning.lit_by),
            Some(entity)
        );
    }

    game.host().world.remove::<Burning>(at_host);
    game.tick(30);
    let first = &game.machines[clients[0]];
    assert!(!first.world.has::<Burning>(first.find(SCENE_CRATE)));
}

#[test]
fn a_prefab_the_host_spawns_and_despawns_comes_and_goes_everywhere() {
    let mut game = Game::new(LineConditions::default());
    let client = game.join();
    game.tick(10);
    let options = SpawnOptions::at(WorldPosition {
        x: 4.0,
        y: 5.0,
        z: 6.0,
    });
    let spawned = game
        .host()
        .spawn_crate(options.edit_root::<Life>(|life| life.mood = "new".into()));
    game.tick(20);

    let at_client = &game.machines[client];
    assert_eq!(at_client.world.entities().count(), 2);
    assert_near(at_client.place(spawned).position.y, 5.0);
    assert_eq!(at_client.life(spawned).points, 50.0);
    assert_eq!(at_client.life(spawned).mood, "new");

    let host = game.host();
    host.world.despawn(host.find(spawned));
    game.tick(20);
    assert_eq!(game.machines[client].world.entities().count(), 0);
}

#[test]
fn a_despawned_entity_shows_its_last_values_for_a_tick() {
    let mut game = Game::new(LineConditions::default());
    let client = game.join();
    game.tick(10);
    let spawned = game.host().spawn_crate(SpawnOptions::default());
    game.tick(20);
    let mut seen = Vec::new();
    let mut is_dead = false;
    for _ in 0..20 {
        game.tick_with(1, HOST, |host| {
            if !std::mem::replace(&mut is_dead, true) {
                host.life_mut(spawned).points = 0.0;
                host.world.despawn(host.find(spawned));
            }
        });
        let client = &game.machines[client];
        if client.has(spawned) {
            seen.push(client.life(spawned).points);
        }
    }
    assert_eq!(seen.iter().filter(|&&points| points == 0.0).count(), 1);
    assert_eq!(seen.last(), Some(&0.0));
}

#[test]
fn the_machine_that_steers_an_entity_decides_where_it_is() {
    let mut game = Game::new(LineConditions::default());
    let [steering, watching] = [game.join(), game.join()];
    game.tick(10);
    game.host().spawn_shared(CHARACTER, 2.0);
    game.machines[steering].spawn_shared(CHARACTER, 0.0);
    game.machines[watching].spawn_shared(CHARACTER, 0.0);
    game.host().give_to(CHARACTER, 1);
    game.tick(20);
    assert_near(game.machines[steering].x(CHARACTER), 2.0);
    assert_near(game.machines[watching].x(CHARACTER), 2.0);

    game.tick_with(60, steering, |machine| {
        machine.move_to(CHARACTER, machine.x(CHARACTER) + 0.05);
        let life = machine.life_mut(CHARACTER);
        life.fatigue = 1.5;
        life.points = 99.0; // not its to decide
    });
    game.tick(30);
    for machine in &game.machines {
        assert_near(machine.x(CHARACTER), 5.0);
        assert_eq!(machine.life(CHARACTER).points, 100.0);
    }
    assert_eq!(game.machines[watching].life(CHARACTER).fatigue, 1.5);
}

#[test]
fn the_host_can_still_move_and_take_back_an_entity_that_another_machine_steers() {
    let mut game = Game::new(bad_line(11));
    let steering = game.join();
    let at_host = game.host().spawn_shared(CHARACTER, 0.0);
    game.machines[steering].spawn_shared(CHARACTER, 0.0);
    game.host().give_to(CHARACTER, 1);
    game.tick(60);
    let steer = |machine: &mut Machine| machine.move_to(CHARACTER, machine.x(CHARACTER) + 0.01);
    game.tick_with(60, steering, steer);

    let mut transform = game.host().world.get_mut::<Transform>(at_host).unwrap();
    transform.edit(|transform| {
        transform.position.x = 100.0;
        transform.mark_teleported();
    });
    game.tick_with(120, steering, steer);
    for machine in &game.machines {
        assert!(machine.x(CHARACTER) > 100.0);
    }

    game.host().give_to(CHARACTER, HOST_PEER);
    game.host().move_to(CHARACTER, -5.0);
    game.tick(120);
    for machine in &game.machines {
        assert_near(machine.x(CHARACTER), -5.0);
    }
}

#[test]
fn a_move_that_overtakes_the_news_of_who_steers_is_not_lost() {
    for seed in 1..=60 {
        let mut game = Game::new(bad_line(seed));
        let steering = game.join();
        game.host().spawn_shared(CHARACTER, 0.0);
        game.machines[steering].spawn_shared(CHARACTER, 0.0);
        game.host().give_to(CHARACTER, 1);
        game.tick(60);
        game.host().give_to(CHARACTER, HOST_PEER);
        for _ in 0..3 {
            game.tick(2);
            let x = game.host().x(CHARACTER);
            game.host().move_to(CHARACTER, x + 1.0);
        }
        game.tick(120);
        let x = game.machines[steering].x(CHARACTER);
        assert!((x - 3.0).abs() < 0.001, "seed {seed}: at {x}");
    }
}

#[test]
fn the_rules_of_the_game_run_on_a_joined_machine_too_and_there_they_decide_nothing() {
    let mut game = Game::new(LineConditions::default());
    let at_host = game.host().spawn_shared(SCENE_CRATE, 3.0);
    let guest = game.join();
    game.machines[guest].spawn_shared(SCENE_CRATE, 0.0);
    game.host().world.insert(at_host, Burning::default());
    let spawned = game.host().spawn_crate(SpawnOptions::default());
    game.tick(30);
    assert!(game.machines[guest].has(spawned));
    let entities_before = game.machines[guest].world.entities().count();

    for _ in 0..30 {
        game.tick_with(1, guest, |guest| {
            let life = guest.life_mut(SCENE_CRATE);
            life.points -= 10.0;
            life.fatigue = 3.0;
            life.only_here = 7;
            guest.move_to(SCENE_CRATE, 50.0);
            guest.world.resource_mut::<Score>().unwrap().wave = 9;
            let shared = guest.find(SCENE_CRATE);
            let lid = guest.world.find_by_name("Lid").unwrap();
            let commands = guest.world.commands();
            commands.remove::<Burning, _>(shared);
            commands.insert(lid, Burning::default());
            commands.despawn(shared);
            commands.spawn_prefab(&crate_path(), SpawnOptions::default());
        });
        let guest = &game.machines[guest];
        let life = guest.life(SCENE_CRATE);
        assert_eq!((life.points, life.fatigue, life.only_here), (100.0, 0.0, 7));
        assert_near(guest.x(SCENE_CRATE), 3.0);
        assert_eq!(guest.wave(), 0);
    }
    let guest = &game.machines[guest];
    assert_eq!(guest.world.entities().count(), entities_before);
    assert!(guest.world.has::<Burning>(guest.find(SCENE_CRATE)));
    let lid = guest.world.find_by_name("Lid").unwrap();
    assert!(!guest.world.has::<Burning>(lid));
    assert_eq!(game.host().world.entities().count(), entities_before);
    assert_eq!(game.host().life(SCENE_CRATE).points, 100.0);
}

#[test]
fn components_that_need_or_exclude_each_other_never_break_a_rule_on_the_way() {
    for seed in 1..=5 {
        let mut game = Game::new(bad_line(seed));
        let at_host = game.host().spawn_shared(SCENE_CRATE, 0.0);
        let guest = game.join();
        game.machines[guest].spawn_shared(SCENE_CRATE, 0.0);
        game.tick(30);
        for round in 0..60 {
            let world = &mut game.host().world;
            match round % 4 {
                0 => {
                    world.remove::<Wet>(at_host);
                    world.insert(at_host, Burning::default());
                }
                1 => world.insert(at_host, Blaze::default()),
                2 => world.remove::<Blaze>(at_host),
                _ => {
                    world.remove::<Burning>(at_host);
                    world.insert(at_host, Wet::default());
                }
            }
            for _ in 0..3 {
                game.tick(1);
                for machine in &game.machines {
                    machine.world.check_all_rules().unwrap();
                }
            }
        }
        game.host().world.remove::<Wet>(at_host);
        game.host().world.insert(at_host, Burning::default());
        game.host().world.insert(at_host, Blaze::default());
        game.tick(120);
        let guest = &game.machines[guest];
        let here = guest.find(SCENE_CRATE);
        assert!(guest.world.has::<Burning>(here) && guest.world.has::<Blaze>(here));
        assert!(!guest.world.has::<Wet>(here));
    }
}

#[test]
fn a_component_waits_for_one_that_no_machine_sends() {
    let mut game = Game::new(LineConditions::default());
    let at_host = game.host().spawn_shared(SCENE_CRATE, 0.0);
    let guest = game.join();
    game.machines[guest].spawn_shared(SCENE_CRATE, 0.0);
    game.host().world.insert(at_host, Oven::default());
    game.host().world.insert(at_host, Baking { minutes: 4.0 });
    game.tick(30);
    let guest = &mut game.machines[guest];
    let here = guest.find(SCENE_CRATE);
    assert!(!guest.world.has::<Baking>(here));

    guest.world.insert(here, Oven::default());
    game.tick(5);
    let guest = &game.machines[1];
    assert_eq!(guest.world.get::<Baking>(here).unwrap().minutes, 4.0);
}

#[test]
fn machines_agree_in_the_end_however_bad_the_line_is() {
    for seed in 1..=3 {
        let mut game = Game::new(bad_line(seed));
        let first = game.join();
        let mut crates = Vec::new();
        let mut random = RandomStream::new(seed);
        let mut rules = |host: &mut Machine| {
            if crates.len() < 80 {
                crates.push(host.spawn_crate(SpawnOptions::default()));
            }
            for &each in &crates {
                if host.has(each) && random.next_f32() < 0.2 {
                    host.move_to(each, random.next_f32_in(-50.0, 50.0).into());
                    host.life_mut(each).points = random.next_f32_in(0.0, 100.0).floor();
                }
            }
            let victim = crates[random.next_i32_in(0, crates.len() as i32 - 1) as usize];
            if host.has(victim) && random.next_f32() < 0.2 {
                host.world.despawn(host.find(victim));
            }
        };
        game.tick_with(60, HOST, &mut rules);
        let late = game.join();
        game.tick_with(120, HOST, &mut rules);
        game.tick(120);
        let host = &game.machines[HOST];
        for client in [first, late].map(|client| &game.machines[client]) {
            assert_eq!(
                client.world.entities().count(),
                host.world.entities().count()
            );
            for &each in &crates {
                assert_eq!(client.has(each), host.has(each), "seed {seed}");
                if client.has(each) {
                    assert_eq!(client.life(each).points, host.life(each).points);
                    assert!((client.x(each) - host.x(each)).abs() < 0.002);
                }
            }
        }
    }
}

#[test]
fn uneven_packets_still_show_an_even_motion() {
    const STEP_M: f64 = 0.1;
    let mut game = Game::new(LineConditions {
        latency_sec: 0.05,
        jitter_sec: 0.03,
        loss_rate: 0.05,
        seed: 9,
        ..LineConditions::default()
    });
    game.host().spawn_shared(CHARACTER, 0.0);
    let client = game.join();
    game.machines[client].spawn_shared(CHARACTER, 0.0);
    let walk = |host: &mut Machine| host.move_to(CHARACTER, host.x(CHARACTER) + STEP_M);
    game.tick_with(120, HOST, walk);
    let mut last = game.machines[client].x(CHARACTER);
    for _ in 0..300 {
        game.tick_with(1, HOST, walk);
        let x = game.machines[client].x(CHARACTER);
        assert!((x - last - STEP_M).abs() < STEP_M * 0.2, "{}", x - last);
        last = x;
    }
    assert!(game.host().x(CHARACTER) - last < STEP_M * 15.0);
}

#[test]
fn values_that_do_not_fit_are_refused_and_nothing_sent_at_rest_repeats() {
    let mut game = Game::new(LineConditions::default());
    game.host().spawn_shared(SCENE_CRATE, 0.0);
    let client = game.join();
    game.machines[client].spawn_shared(SCENE_CRATE, 0.0);
    game.tick(30);

    game.host().life_mut(SCENE_CRATE).points = 500.0;
    game.tick(10);
    assert_eq!(game.machines[client].life(SCENE_CRATE).points, 100.0);

    let garbage = ReceivedState {
        packet_number: 100_000,
        bytes: vec![0xFF; 64],
    };
    let read = game.machines[client]
        .replication
        .receive(HOST_PEER, &garbage);
    assert_eq!(read, None);

    game.tick(30);
    let bytes_before = game.network.sent_bytes();
    game.tick(60);
    assert!(game.network.sent_bytes() - bytes_before < 60 * 2 * 32);
}

#[test]
fn states_with_changed_bits_break_nothing() {
    let mut host = Game::new(LineConditions::default());
    host.host().spawn_shared(SCENE_CRATE, 1.0);
    host.host().spawn_crate(SpawnOptions::default());
    let mut line = plana_net::Connection::new(0.0);
    let world = &mut host.machines[HOST].world;
    let mut told = WorldReplication::new(world, 1);
    told.add_peer(1);
    told.collect(world);
    told.send_to(1, 10, &mut line);
    let mut random = RandomStream::new(17);
    let mut reader = plana_net::Connection::new(0.0);
    let packets = line.take_packets();
    for packet in &packets {
        let mut bits = plana_core::bits::BitReader::new(packet);
        reader.receive_packet(&mut bits, packet.len()).unwrap();
    }
    let states = reader.take_states();
    let transport = host.network.make_transport();
    let mut taken = 0;
    for _ in 0..300 {
        let mut guest = Machine::new(&transport, 1);
        guest.replication.add_peer(HOST_PEER);
        for state in &states {
            let mut damaged = state.clone();
            for _ in 0..random.next_i32_in(1, 3) {
                let at = random.next_u64() as usize % damaged.bytes.len();
                damaged.bytes[at] ^= 1 << (random.next_u64() % 8);
            }
            taken += u32::from(guest.replication.receive(HOST_PEER, &damaged).is_some());
        }
        guest.replication.apply_received(&mut guest.world);
        guest.replication.restore_decisions(&mut guest.world);
        guest.replication.collect(&mut guest.world);
    }
    assert!(taken > 50);
}

#[test]
fn machines_with_other_types_notice_it() {
    let hash = |world: &World| ReplicatedTypes::new(world).hash();
    let mut first = World::new(1);
    let mut second = World::new(1);
    first.register_component::<Life>();
    assert_ne!(hash(&first), hash(&second));
    second.register_component::<Life>();
    assert_eq!(hash(&first), hash(&second));
}

#[test]
fn a_guest_that_makes_up_items_without_end_is_turned_away() {
    let network = LoopbackNetwork::new(LineConditions::default());
    let mut host = Machine::new(&network.make_transport(), HOST_PEER);
    host.replication.add_peer(1);
    let made_up = |packet_number: u32| {
        const PER_PACKET: u32 = 100;
        let mut writer = BitWriter::default();
        writer.write_unsigned(1); // the scene
        writer.write_unsigned(0); // the tick
        for item in 0..PER_PACKET {
            writer.write_bool(true);
            (packet_number * PER_PACKET + item).pack(&mut writer, 0.0);
            // No removal, no announcement and no values.
            (0..3).for_each(|_| writer.write_bool(false));
        }
        writer.write_bool(false);
        ReceivedState {
            packet_number,
            bytes: writer.into_bytes(),
        }
    };
    assert!((0..100).all(|packet| host.replication.receive(1, &made_up(packet)).is_some()));
    assert!((100..1000).any(|packet| host.replication.receive(1, &made_up(packet)).is_none()));
}
