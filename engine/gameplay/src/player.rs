use crate::player_character_input::ListenedInputs;
use plana_core::input::MAX_LOCAL_PLAYERS;
use plana_core::person_id::PersonId;
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_world::components::{GAMEPLAY_WRITE, GameplayKey, RuntimeKey};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::input::actions::ResolvedInputActions;
use plana_world::query::Query;
use plana_world::world::{Entities, Request, World};
use plana_world::{Component, Reflect, Resource, SystemParam};

use crate::player_spawn::PlayerStart;

pub const MAX_PLAYER_SLOTS: usize = MAX_LOCAL_PLAYERS;

/// One person playing: their input slot and the entity they steer now (outlives that entity). The engine makes it when
/// the player joins (runtime only).
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_only, root_only)]
pub struct Player {
    /// Who plays; the same on every machine, in every save and after joining again
    #[field(default = PersonId(Uuid::NIL))]
    pub person: PersonId,
    /// Input slot: 0 = this machine's keyboard, mouse and gamepad; others play with a gamepad of their own
    /// (LocalPlayersRequest) or through `Runtime::submit_player_input`; unset = plays on another machine
    #[field(at_most = 3.0)]
    pub slot: Option<u32>,
    /// False while the person's machine is not in the game; what they steered waits for them
    #[field(default = true)]
    pub connected: bool,
    /// Uuid of the entity this player steers now; unset = none
    #[field(replicated)]
    pub controlled: Option<EntityRef>,
    /// input_bindings context this player's input is read in from the next tick on, e.g. on foot or driving
    #[field(default = StringId::new("Default"), replicated(owner))]
    pub input_context: StringId,
    /// The person wants the next game state to begin (a round, once everyone is ready); a system of the game sets it on
    /// the machine of the person, and it is false again in each new state
    #[field(replicated(owner))]
    pub is_ready: bool,
}

/// What the engine tracks about a player (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = GameplayKey, runtime_of = Player)]
pub struct PlayerRuntime {
    /// True from the join until the game's player-joined systems ran for this player
    pub joining: bool,
}

/// Sets how many people play on this machine, each with their own gamepad (player 0 also has the keyboard and mouse); a
/// new player joins like the first one
///
/// The entities that fewer players steered stay. A new scene file starts with 1.
#[derive(Clone, Debug, Reflect)]
pub struct LocalPlayersRequest {
    /// People playing on this machine
    #[field(default = 1, range(1.0, 4.0))]
    pub count: u32,
}
impl Request for LocalPlayersRequest {}

/// The player-joined systems of the game run for this player in the next tick.
pub fn begin_player_join(world: &mut World, player: EntityId) {
    if let Some(runtime) = world.get_mut_with::<PlayerRuntime>(&GAMEPLAY_WRITE, player) {
        runtime.joining = true;
    }
}

#[derive(Clone, Debug, Default, Resource)]
#[resource(key = RuntimeKey)]
pub struct PlayerInputs {
    pub slots: [ResolvedInputActions; MAX_PLAYER_SLOTS],
    none: ResolvedInputActions,
}

impl PlayerInputs {
    /// Nothing is pressed for a player on another machine: that one steers with its own input.
    pub fn for_player(&self, player: &Player) -> &ResolvedInputActions {
        player
            .slot
            .and_then(|slot| self.slots.get(slot as usize))
            .unwrap_or(&self.none)
    }
}

/// The players, for a system that only reads them.
#[derive(SystemParam)]
pub struct Players<'w> {
    entities: &'w Entities,
    players: Query<'w, (EntityId, &'static Player)>,
}

impl<'w> Players<'w> {
    pub fn of(world: &'w World) -> Self {
        Self {
            entities: world.entities(),
            players: world.query(),
        }
    }

    pub fn iter(&self) -> impl Iterator<Item = (EntityId, &Player)> {
        self.players.iter()
    }
    pub fn in_slot(&self, slot: u32) -> Option<&Player> {
        self.iter()
            .map(|(_, player)| player)
            .find(|player| player.slot == Some(slot))
    }
    /// Everyone who is in the game, on all machines. False while nobody is.
    pub fn is_everyone_ready(&self) -> bool {
        let in_game = || self.iter().filter(|(_, player)| player.connected);
        in_game().next().is_some() && in_game().all(|(_, player)| player.is_ready)
    }
    pub fn controlled_by(&self, player: &Player) -> Option<EntityId> {
        self.entities.resolve(&player.controlled)
    }
    pub fn controlling(&self, entity: EntityId) -> Option<(EntityId, &Player)> {
        self.iter()
            .find(|(_, player)| self.controlled_by(player) == Some(entity))
    }
    /// The target, or the character of the player in the slot while no target is set.
    pub fn followed(&self, target: Option<EntityRef>, slot: u32) -> Option<EntityId> {
        if let Some(target) = target {
            return self.entities.resolve(&target);
        }
        self.controlled_by(self.in_slot(slot)?)
    }
    pub fn input_context_of(&self, slot: u32) -> StringId {
        self.in_slot(slot).map_or_else(
            || Player::default().input_context,
            |player| player.input_context,
        )
    }
}

pub fn register_player_types(world: &mut World) {
    world.register::<Player>();
    world.register::<PlayerRuntime>();
    world.register::<PlayerStart>();
    world.register_request::<LocalPlayersRequest>();
    world.set_resource(ListenedInputs::default());
}
