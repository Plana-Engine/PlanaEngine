//! What attacks hit: bullets, blades, fists. A game asks with a `HitRequest` in the tick of the shot or the blow, and
//! reads `HitMessage` to take health away, by its own rules.
//!
//! In a multiplayer game a hit is the word of the player whom it concerns, as they saw it on their screen: the attacker
//! if a player steers them, else the player's character that an enemy hits. Everything else is the word of the host. So
//! a rule that lets enemies attack sends its request on every machine, and health that the host decides is the same
//! everywhere.

use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_physics::queries::{Physics, PhysicsQueryFilter, ProbeShape, Raycast, ShapeSweep};
use plana_world::Reflect;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::world::params::{MessageWriter, Taker};
use plana_world::world::{Entities, Message, Request, SharedBy, World};

use crate::player::Players;

/// Asks what an attack hits this tick, from a place in a direction
#[derive(Clone, Debug, Reflect)]
pub struct HitRequest {
    /// The character that attacks; it does not hit itself
    pub attacker: EntityRef,
    /// The game's name for the attack, by which its rules know the damage
    pub attack: StringId,
    pub origin: WorldPosition,
    /// Of any length
    pub direction: Vec3,
    #[field(default = 1000.0, at_least = 0.0)]
    pub distance_m: f32,
    /// 0 = a ray, for bullets; above it a ball that moves along, for blades and fists
    #[field(at_least = 0.0)]
    pub radius_m: f32,
    /// Also what is behind the first thing it hits
    pub goes_through: bool,
}
impl Request for HitRequest {}

/// An attack hit something: the moment for damage, blood, sparks and sound
#[derive(Clone, Debug, Reflect)]
pub struct HitMessage {
    #[field(replicated)]
    pub attacker: EntityRef,
    #[field(replicated)]
    pub attack: StringId,
    /// A character, or a thing such as a wall
    #[field(replicated)]
    pub target: EntityRef,
    #[field(replicated)]
    pub position: WorldPosition,
    /// Away from the target
    #[field(replicated)]
    pub normal: Vec3,
    /// Of the attack, with length 1
    #[field(replicated)]
    pub direction: Vec3,
    /// An enemy hit a player's character, whose machine says so
    #[field(replicated)]
    pub is_word_of_target: bool,
}
impl Message for HitMessage {
    const SHARED_BY: SharedBy<Self> = SharedBy::OwnerOf(|hit| {
        if hit.is_word_of_target {
            hit.target
        } else {
            hit.attacker
        }
    });
}

struct Contact {
    entity: EntityId,
    position: WorldPosition,
    normal: Vec3,
}

/// The closest first, each entity once.
fn find_contacts(
    physics: &Physics,
    attacker: Option<EntityId>,
    asked: &HitRequest,
    direction: Vec3,
) -> Vec<Contact> {
    let filter = PhysicsQueryFilter {
        ignore: attacker.as_slice(),
        ..PhysicsQueryFilter::default()
    };
    let mut contacts: Vec<Contact> = if asked.radius_m > 0.0 {
        let sweep = ShapeSweep {
            shape: ProbeShape::Sphere {
                radius_m: asked.radius_m,
            },
            rotation: Quat::IDENTITY,
            start: asked.origin,
            end: asked.origin.translated(direction * asked.distance_m),
            filter,
        };
        let hits = physics.sweep_all(&sweep).into_iter();
        hits.map(|hit| Contact {
            entity: hit.entity,
            position: hit.contact_point,
            normal: hit.normal,
        })
        .collect()
    } else {
        let ray = Raycast {
            origin: asked.origin,
            direction,
            max_distance_m: asked.distance_m.into(),
            filter,
        };
        let hits = physics.raycast_all(&ray).into_iter();
        hits.map(|hit| Contact {
            entity: hit.entity,
            position: hit.position,
            normal: hit.normal,
        })
        .collect()
    };
    let mut seen = Vec::new();
    contacts.retain(|contact| {
        let is_new = !seen.contains(&contact.entity);
        seen.push(contact.entity);
        is_new
    });
    if !asked.goes_through {
        contacts.truncate(1);
    }
    contacts
}

fn judge_hits(
    entities: &Entities,
    mut asked: Taker<HitRequest>,
    players: Players,
    physics: Physics,
    mut hits: MessageWriter<HitMessage>,
) {
    for asked in asked.take() {
        let attacker = entities.resolve(&asked.attacker);
        let is_player = |entity| players.controlling(entity).is_some();
        let direction = asked.direction.normalize_or_zero();
        for contact in find_contacts(&physics, attacker, &asked, direction) {
            hits.write(HitMessage {
                attacker: asked.attacker,
                attack: asked.attack,
                target: entities.make_ref(contact.entity),
                position: contact.position,
                normal: contact.normal,
                direction,
                is_word_of_target: !attacker.is_some_and(is_player) && is_player(contact.entity),
            });
        }
    }
}

pub fn register_hit_types(world: &mut World) {
    world.register_request::<HitRequest>();
    world.register_message::<HitMessage>();
}

pub fn add_hit_systems(systems: &mut Scheduler) {
    systems.add(SystemStage::Gameplay, judge_hits);
}
