use plana_core::person_id::PersonId;
use plana_core::uuid::Uuid;
use plana_net::line::LineConditions;
use plana_net::loopback::LoopbackNetwork;
use plana_net::{CloseReason, NetAddress, Session, SessionConfig, SessionState};
use plana_world::components::{Replicated, Transform};
use plana_world::world::World;
use plana_world::world::entities::HOST_PEER;

use crate::TICK_SEC;

fn ticks_in(sec: f64) -> u32 {
    (sec / TICK_SEC) as u32
}

fn person(name: &str) -> PersonId {
    PersonId(Uuid::from_name(&format!("plana://test/person/{name}")))
}
fn entity_of(scene: &str, name: &str) -> Uuid {
    Uuid::from_name(&format!("{scene}/{name}"))
}

/// A machine that runs the ticks and scene loads that the runtime runs around a session.
struct Player {
    world: World,
    session: Session,
    loaded_scenes: Vec<String>,
    has_crashed: bool,
}

impl Player {
    fn new(session: Session) -> Self {
        Self {
            world: World::new(1),
            session,
            loaded_scenes: Vec::new(),
            has_crashed: false,
        }
    }
    fn load(&mut self, scene: &str) {
        self.world.clear();
        self.world.set_local_peer(self.session.local_peer());
        for name in ["Door", "Lamp"] {
            let entity = self
                .world
                .spawn_with_uuid(name, entity_of(scene, name))
                .unwrap();
            self.world.insert(entity, Transform::default());
            self.world.insert(entity, Replicated::default());
        }
        self.loaded_scenes.push(scene.into());
        self.session.enter_scene(&mut self.world, scene);
    }

    fn run_frame(&mut self, now_sec: f64) {
        if self.has_crashed {
            return;
        }
        self.session.receive(&self.world, now_sec);
        if let Some(scene) = self.session.take_scene_to_load() {
            self.load(&scene);
        }
        self.session.begin_tick(&mut self.world);
        self.session.end_tick(&mut self.world);
        self.session.send(now_sec);
    }

    fn place_of(&self, scene: &str, name: &str) -> Option<f64> {
        let entity = self.world.entities().find_by_uuid(entity_of(scene, name))?;
        Some(self.world.get::<Transform>(entity)?.position.x)
    }
    fn move_to(&mut self, scene: &str, name: &str, x: f64) {
        let entity = self.world.entities().find_by_uuid(entity_of(scene, name));
        let mut transform = self.world.get_mut::<Transform>(entity.unwrap()).unwrap();
        transform.edit(|transform| transform.position.x = x);
    }
    fn is_playing(&self) -> bool {
        self.session.state() == SessionState::Playing
    }
    fn peer_of(&self, person: PersonId) -> u32 {
        let players = self.session.players();
        players
            .iter()
            .find(|player| player.person == person)
            .unwrap()
            .peer
    }
}

/// The host is the first player.
struct Room {
    network: LoopbackNetwork,
    address: NetAddress,
    players: Vec<Player>,
}
const HOST: usize = 0;

impl Room {
    fn new(config: SessionConfig) -> Self {
        let network = LoopbackNetwork::new(LineConditions {
            latency_sec: 0.03,
            jitter_sec: 0.02,
            loss_rate: 0.05,
            ..LineConditions::default()
        });
        let transport = network.make_transport();
        let address = transport.address();
        let host = Player::new(Session::host(
            Box::new(transport),
            config,
            vec![person("ann")],
        ));
        let mut room = Self {
            network,
            address,
            players: vec![host],
        };
        room.host().load("town");
        room
    }
    fn host(&mut self) -> &mut Player {
        &mut self.players[HOST]
    }
    fn join(&mut self, config: SessionConfig, people: &[PersonId]) -> usize {
        let transport = Box::new(self.network.make_transport());
        let session = Session::join(transport, self.address, config, people.to_vec());
        self.players.push(Player::new(session));
        self.players.len() - 1
    }
    fn join_and_play(&mut self, people: &[PersonId]) -> usize {
        let guest = self.join(test_game(), people);
        self.run_until(|room| room.players[guest].is_playing());
        guest
    }

    fn step(&mut self) {
        self.network.advance_time(TICK_SEC);
        for player in &mut self.players {
            player.run_frame(self.network.now_sec());
        }
    }
    fn run(&mut self, sec: f64) {
        (0..ticks_in(sec)).for_each(|_| self.step());
    }
    #[track_caller]
    fn run_until(&mut self, reached: impl Fn(&Self) -> bool) {
        let is_reached = (0..ticks_in(20.0)).any(|_| {
            self.step();
            reached(self)
        });
        assert!(is_reached);
    }
}

fn test_game() -> SessionConfig {
    SessionConfig {
        game_name: "test_game".into(),
        ..SessionConfig::default()
    }
}

#[test]
fn a_machine_joins_loads_the_hosts_scene_and_sees_what_already_changed() {
    let mut room = Room::new(test_game());
    let host = room.host();
    let lamp = host.world.find_by_name("Lamp").unwrap();
    host.world.despawn(lamp);
    host.move_to("town", "Door", 4.0);

    let guest = room.join_and_play(&[person("ben"), person("cho")]);
    let joined = &room.players[guest];
    assert_eq!(joined.loaded_scenes, ["town"]);
    let peer = joined.world.entities().local_peer();
    assert_eq!(peer, joined.session.local_peer());
    assert_ne!(peer, HOST_PEER);
    room.run_until(|room| {
        let guest = &room.players[guest];
        guest.place_of("town", "Lamp").is_none() && guest.place_of("town", "Door") == Some(4.0)
    });

    let joined = &room.players[guest];
    assert_eq!(joined.peer_of(person("ann")), HOST_PEER);
    assert_eq!(joined.peer_of(person("ben")), peer);
    assert_eq!(room.host().peer_of(person("cho")), peer);
}

#[test]
fn everyone_follows_the_host_into_the_next_scene() {
    let mut room = Room::new(test_game());
    let guest = room.join_and_play(&[person("ben")]);

    let host = room.host();
    host.load("cave");
    host.load("castle");
    host.move_to("castle", "Door", 7.0);
    room.run_until(|room| room.players[guest].place_of("castle", "Door") == Some(7.0));
    assert_eq!(room.players[guest].loaded_scenes.last().unwrap(), "castle");

    room.host().load("castle");
    room.run(1.0);
    let guest = &room.players[guest];
    let castles = guest
        .loaded_scenes
        .iter()
        .filter(|scene| *scene == "castle");
    assert_eq!(castles.count(), 2);
    assert!(guest.is_playing());
}

#[test]
fn someone_who_lost_the_connection_comes_back_as_the_same_person() {
    let ben = person("ben");
    for leaves_cleanly in [true, false] {
        let mut room = Room::new(test_game());
        let guest = room.join_and_play(&[ben]);
        let first_peer = room.host().peer_of(ben);
        if leaves_cleanly {
            room.players[guest].session.close(CloseReason::Left);
            room.run_until(|room| room.players[HOST].session.players().len() == 1);
        } else {
            // Its machine crashed: the host still counts it as connected when it comes back.
            room.players[guest].has_crashed = true;
            room.run(1.0);
            assert_eq!(room.host().session.players().len(), 2);
        }

        let again = room.join_and_play(&[ben]);
        room.run(0.5);
        let new_peer = room.players[again].session.local_peer();
        assert_eq!(room.host().session.players().len(), 2);
        assert_eq!(room.host().peer_of(ben), new_peer);
        assert_ne!(new_peer, first_peer);
    }
}

#[test]
fn the_host_turns_away_who_cannot_play() {
    let mut room = Room::new(SessionConfig {
        max_players: 2,
        ..test_game()
    });
    let reason_for = |room: &mut Room, config: SessionConfig, people: &[&str]| {
        let people: Vec<_> = people.iter().map(|name| person(name)).collect();
        let guest = room.join(config, &people);
        room.run_until(|room| room.players[guest].session.state() == SessionState::Closed);
        room.players[guest].session.close_reason()
    };
    let other_game = SessionConfig {
        game_name: "other_game".into(),
        ..test_game()
    };
    let other_rate = SessionConfig {
        tick_hz: 30,
        ..test_game()
    };
    for (config, people, reason) in [
        (other_game, &["ben"][..], CloseReason::DifferentGame),
        (other_rate, &["ben"], CloseReason::DifferentVersion),
        (test_game(), &["ann"], CloseReason::SamePerson),
        (test_game(), &["ben", "cho"], CloseReason::Full),
    ] {
        assert_eq!(reason_for(&mut room, config, people), Some(reason));
    }
    assert_eq!(room.host().session.players().len(), 1);

    room.host().session.close(CloseReason::Left);
    let reason = reason_for(&mut room, test_game(), &["ben"]);
    assert_eq!(reason, Some(CloseReason::NoAnswer));
}

#[test]
fn a_guest_hears_that_the_host_is_gone() {
    let mut room = Room::new(test_game());
    let guest = room.join_and_play(&[person("ben")]);
    room.host().session.close(CloseReason::Left);
    room.run_until(|room| room.players[guest].session.state() == SessionState::Closed);
    let session = &room.players[guest].session;
    assert_eq!(session.close_reason(), Some(CloseReason::Left));
    assert_eq!(session.players(), []);
}

#[test]
fn a_session_describes_itself_for_the_tools() {
    let mut room = Room::new(test_game());
    let guest = room.join_and_play(&[person("ben")]);
    let host = room.host().session.describe();
    assert_eq!(host["role"].as_str(), Some("Host"));
    assert_eq!(host["state"].as_str(), Some("Playing"));
    assert_eq!(host["scene"].as_str(), Some("town"));
    assert_eq!(host["players"].elements().len(), 2);
    let connection = &host["connections"][0];
    assert_eq!(connection["address"].as_str(), Some("loopback:2"));
    assert_eq!(connection["peer"].as_u32(), Some(1));
    assert!(!host.contains("close_reason"));

    room.players[guest].session.close(CloseReason::Left);
    let closed = room.players[guest].session.describe();
    assert_eq!(closed["role"].as_str(), Some("Client"));
    assert_eq!(closed["close_reason"].as_str(), Some("Left"));
}

#[test]
fn the_host_knows_what_each_component_costs() {
    let mut room = Room::new(test_game());
    room.join_and_play(&[person("ben")]);
    for tick in 0..180 {
        room.host().move_to("town", "Door", f64::from(tick));
        room.step();
    }
    let sent = room.host().session.sent_traffic().clone();
    let largest = sent.components[0];
    assert_eq!(largest.name, "Transform");
    // The position goes out in every second tick, and a few more times where a packet was lost.
    assert!((30..45).contains(&largest.values), "{largest:?}");
    assert!(sent.bytes > largest.bytes());

    room.run(3.0);
    let still = room.host().session.sent_traffic();
    assert!(still.components.is_empty(), "{still:?}");
}
