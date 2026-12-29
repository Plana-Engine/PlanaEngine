use plana_core::math::{Vec3, WorldPosition};
use plana_gameplay::hits::{HitMessage, HitRequest};
use plana_physics::components::Collider;
use plana_world::entity::EntityId;

use crate::{EmptyGame, Session, id};

struct Range {
    session: Session,
    shooter: EntityId,
}

impl Range {
    /// The shooter stands at the origin in a box of its own, with a post at each of the places in front of it.
    fn new(posts: &[(&str, f64, f64)]) -> Self {
        let mut session = Session::new(&EmptyGame);
        let mut spawn = |name: &str, x, z| {
            let entity = session.spawn_at(name, x, 0.0, z);
            session.world.insert(entity, Collider::default());
            entity
        };
        let shooter = spawn("Shooter", 0.0, 0.0);
        for &(name, x, z) in posts {
            spawn(name, x, z);
        }
        session.tick();
        Self { session, shooter }
    }
    fn hits(&mut self, asked: HitRequest) -> Vec<HitMessage> {
        let attacker = self.session.world.entities().make_ref(self.shooter);
        self.session.world.send_request(HitRequest {
            attacker,
            attack: id("shot"),
            direction: Vec3::NEG_Z * 3.0,
            ..asked
        });
        self.session.tick();
        self.session.world.messages().to_vec()
    }
    fn names(&mut self, asked: HitRequest) -> Vec<String> {
        let hits = self.hits(asked);
        let world = &self.session.world;
        let targets = hits
            .iter()
            .filter_map(|hit| world.entities().resolve(&hit.target));
        targets.map(|target| world.name_of(target).into()).collect()
    }
}

#[test]
fn a_bullet_stops_at_the_first_thing_unless_it_goes_through() {
    let mut range = Range::new(&[("Far", 0.0, -8.0), ("Near", 0.0, -4.0)]);
    let shot = HitRequest::default;
    let hits = range.hits(shot());
    assert_eq!(hits.len(), 1);
    let hit = &hits[0];
    assert_eq!(hit.attack, id("shot"));
    assert_eq!(hit.direction, Vec3::NEG_Z);
    assert!(hit.normal.distance(Vec3::Z) < 1.0e-4, "{}", hit.normal);
    assert!(hit.position.distance_to(WorldPosition::new(0.0, 0.0, -3.5)) < 1.0e-4);
    assert_eq!(range.names(shot()), ["Near"]);
    let through = HitRequest {
        goes_through: true,
        ..shot()
    };
    assert_eq!(range.names(through), ["Near", "Far"]);
    let short = HitRequest {
        distance_m: 3.0,
        ..shot()
    };
    assert_eq!(range.names(short), [""; 0]);
}

#[test]
fn a_blow_is_as_wide_as_its_radius() {
    let mut range = Range::new(&[("Left", -0.9, -1.5), ("Right", 0.9, -1.5)]);
    let blow = |radius_m| HitRequest {
        radius_m,
        distance_m: 1.5,
        goes_through: true,
        ..HitRequest::default()
    };
    assert_eq!(range.names(blow(0.0)), [""; 0]);
    assert_eq!(range.names(blow(0.3)), [""; 0]);
    let mut both = range.names(blow(0.6));
    both.sort();
    assert_eq!(both, ["Left", "Right"]);
}
