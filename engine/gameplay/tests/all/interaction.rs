use log::Level;
use plana_core::angle::Degrees;
use plana_core::asset_path::MeshPath;
use plana_core::logging::capture;
use plana_core::math::{Quat, Vec3, WorldPosition, quat_from_pitch_yaw_roll_deg};
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_gameplay::camera_rig::FirstPersonCamera;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::interaction::{
    InteractRequest, Interactable, InteractableRuntime, InteractionActionItem,
    InteractionAvailability, InteractionCancelReason, InteractionCanceledMessage,
    InteractionClaimSlotRequest, InteractionInputMode, InteractionMessage, InteractionOverrideItem,
    InteractionProbeMode, InteractionReleaseSlotRequest, InteractionSlotItem, InteractionSlotPhase,
    InteractionSlotStateItem, Interactor, InteractorOverrides, InteractorRuntime,
};
use plana_gameplay::player::{Player, PlayerInputs};
use plana_physics::components::{BodyMotionKind, Collider, ColliderShapeKind, RigidBody, Sensor};
use plana_platform::input_actions::{ActionState, ResolvedInputActions};
use plana_world::components::{Camera, GlobalTransform, Transform};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::Message;
use plana_world::world::params::Messages;
use plana_world::{Component, Reflect};

use crate::{EmptyGame, Session, id};

fn action(name: &str) -> InteractionActionItem {
    InteractionActionItem {
        action: id(name),
        prompt: format!("prompt.{name}"),
        ..InteractionActionItem::default()
    }
}
fn held(name: &str, duration_sec: f32) -> InteractionActionItem {
    InteractionActionItem {
        duration_sec,
        ..action(name)
    }
}

/// A door that the character of player 1 looks at.
struct Room {
    session: Session,
    camera: EntityId,
    character: EntityId,
    player: EntityId,
    door: EntityId,
}

impl Room {
    fn new() -> Self {
        Self::of(&EmptyGame)
    }

    fn of(game: &dyn Game) -> Self {
        let mut session = Session::new(game);
        let camera = session.spawn_at("Camera", 0.0, 1.6, 3.0);
        session.world.insert(camera, Camera::default());
        let character = session.spawn_at("Character", 0.0, 0.0, 2.0);
        let interactor = Interactor {
            reach_m: 3.0,
            ..Interactor::default()
        };
        session.world.insert(character, interactor);
        let player = session.world.spawn("Player");
        let mut room = Self {
            session,
            camera,
            character,
            player,
            // Until its door stands.
            door: character,
        };
        room.steer(player, 1, character);
        room.door = room.spawn_target(
            "Door",
            [0.0, 1.0, 0.0],
            Vec3::new(0.5, 1.0, 0.1),
            [action("open")],
        );
        room
    }

    /// Only requests start something here.
    fn with_npcs_only() -> Self {
        let mut room = Self::new();
        room.show_camera(false);
        room
    }

    fn steer(&mut self, player: EntityId, slot: u32, character: impl Into<Option<EntityId>>) {
        let player_data = Player {
            slot: Some(slot),
            controlled: character.into().map(|character| self.reference(character)),
            ..Player::default()
        };
        self.session.world.insert(player, player_data);
    }

    fn spawn_target(
        &mut self,
        name: &str,
        [x, y, z]: [f64; 3],
        half_extents_m: Vec3,
        actions: impl Into<Vec<InteractionActionItem>>,
    ) -> EntityId {
        let target = self.session.spawn_at(name, x, y, z);
        let collider = Collider {
            half_extents_m,
            ..Collider::default()
        };
        let interactable = Interactable {
            actions: actions.into(),
            max_distance_m: 3.0,
            ..Interactable::default()
        };
        self.session.world.insert(target, collider);
        self.session.world.insert(target, interactable);
        target
    }

    fn spawn_chair(
        &mut self,
        action: InteractionActionItem,
        slot: InteractionSlotItem,
    ) -> EntityId {
        let size = Vec3::new(0.35, 0.5, 0.35);
        let chair = self.spawn_target("Chair", [0.0, 0.5, 0.5], size, [action]);
        self.interactable(chair).slots = vec![slot];
        chair
    }

    /// Of two, the one with the lower number goes first.
    fn spawn_npc(&mut self, number: u64, x: f64) -> EntityId {
        let world = &mut self.session.world;
        let uuid = Uuid {
            high: 1,
            low: number,
        };
        let npc = world.spawn_with_uuid("Npc", uuid).unwrap();
        world.insert(npc, Transform::at(x, 0.0, 1.5));
        let interactor = Interactor {
            probe_mode: InteractionProbeMode::Manual,
            ..Interactor::default()
        };
        world.insert(npc, interactor);
        npc
    }

    fn reference(&self, entity: EntityId) -> EntityRef {
        self.session.world.entities().make_ref(entity)
    }
    fn interactable(&mut self, entity: EntityId) -> &mut Interactable {
        self.session.world.get_mut::<Interactable>(entity).unwrap()
    }
    fn interactor(&mut self) -> &mut Interactor {
        let character = self.character;
        self.session.world.get_mut::<Interactor>(character).unwrap()
    }
    fn offer(&mut self, actions: impl Into<Vec<InteractionActionItem>>) {
        let door = self.door;
        self.interactable(door).actions = actions.into();
    }
    fn show_camera(&mut self, is_active: bool) {
        let camera = self.session.world.get_mut::<Camera>(self.camera).unwrap();
        camera.is_active = is_active;
    }

    /// One tick; what was completed in it.
    fn step(&mut self) -> Vec<InteractionMessage> {
        self.session.tick();
        self.session.world.set_resource(PlayerInputs::default());
        self.written()
    }
    fn step_quietly(&mut self) {
        let completed = self.step();
        assert!(completed.is_empty(), "{completed:?}");
    }
    fn written<T: Message>(&self) -> Vec<T> {
        self.session.world.messages::<T>().to_vec()
    }
    fn canceled(&self) -> Vec<InteractionCancelReason> {
        self.written::<InteractionCanceledMessage>()
            .iter()
            .map(|message| message.reason)
            .collect()
    }

    fn input(&mut self, slot: usize, name: &str, pressed: bool) {
        let mut inputs = self
            .session
            .world
            .resource::<PlayerInputs>()
            .unwrap()
            .clone();
        let mut resolved = ResolvedInputActions::default();
        let action = ActionState {
            pressed,
            down: true,
            ..ActionState::default()
        };
        resolved.actions.insert(id(name), action);
        inputs.slots[slot] = resolved;
        self.session.world.set_resource(inputs);
    }
    fn press(&mut self) {
        self.input(1, "interact", true);
    }
    fn hold(&mut self) {
        self.input(1, "interact", false);
    }

    fn ask(&mut self, interactor: EntityId, target: EntityId, name: &str) {
        let request = InteractRequest {
            interactor: self.reference(interactor),
            target: self.reference(target),
            action: Some(id(name)),
            ..InteractRequest::default()
        };
        self.session.world.send_request(request);
    }
    fn claim(&mut self, interactor: EntityId, target: EntityId, slot: &str) {
        let request = InteractionClaimSlotRequest {
            interactor: self.reference(interactor),
            target: self.reference(target),
            slot: Some(id(slot)),
        };
        self.session.world.send_request(request);
    }
    fn release(&mut self, interactor: EntityId, target: EntityId, slot: &str) {
        let request = InteractionReleaseSlotRequest {
            interactor: self.reference(interactor),
            target: self.reference(target),
            slot: Some(id(slot)),
        };
        self.session.world.send_request(request);
    }

    fn focus_of(&self, interactor: EntityId) -> &InteractorRuntime {
        self.session.world.expect(interactor)
    }
    fn focus(&self) -> &InteractorRuntime {
        self.focus_of(self.character)
    }
    fn focused(&self) -> Option<EntityId> {
        self.session.world.entities().resolve(&self.focus().focused)
    }
    fn only_slot(&self, target: EntityId) -> &InteractionSlotStateItem {
        let runtime: &InteractableRuntime = self.session.world.expect(target);
        let [slot] = &runtime.slots[..] else {
            panic!("one slot, not {:?}", runtime.slots);
        };
        slot
    }
    #[track_caller]
    fn assert_seat(&self, chair: EntityId, phase: InteractionSlotPhase, user: Option<EntityId>) {
        let seat = self.only_slot(chair);
        assert_eq!(seat.phase, phase);
        assert_eq!(self.session.world.entities().resolve(&seat.user), user);
    }
}

#[test]
fn an_interactor_focuses_what_its_player_looks_at_and_a_press_names_the_target_and_action() {
    let mut room = Room::new();
    room.step_quietly();
    assert_eq!(room.focused(), Some(room.door));
    assert_eq!(room.focus().selected_action, Some(id("open")));
    assert_eq!(room.focus().prompt, "prompt.open");

    room.press();
    let used = room.step();
    let [used] = &used[..] else {
        panic!("one interaction, not {used:?}");
    };
    assert_eq!(used.player, Some(room.reference(room.player)));
    assert_eq!(used.interactor, room.reference(room.character));
    assert_eq!(used.target, room.reference(room.door));
    assert_eq!(used.action, id("open"));
    room.step_quietly();

    let door = room.door;
    room.interactable(door).max_distance_m = 1.0;
    room.press();
    room.step_quietly();
    assert_eq!(room.focused(), None);
    assert_eq!(room.focus().prompt, "");
}

#[test]
fn an_override_that_changes_only_the_prompt_leaves_a_disabled_action_disabled() {
    let mut room = Room::new();
    room.offer([InteractionActionItem {
        availability: InteractionAvailability::Disabled,
        ..action("open")
    }]);
    let overrides = InteractorOverrides {
        target: Some(room.reference(room.door)),
        overrides: vec![InteractionOverrideItem {
            action: id("open"),
            prompt: "prompt.jammed_door".into(),
            ..InteractionOverrideItem::default()
        }],
    };
    room.session.world.insert(room.character, overrides);
    room.step_quietly();
    assert_eq!(room.focus().prompt, "prompt.jammed_door");
    room.press();
    room.step_quietly();
}

#[test]
fn a_disabled_target_a_character_no_player_steers_and_no_camera_start_nothing() {
    let mut room = Room::new();
    let door = room.door;
    room.interactable(door).enabled = false;
    room.press();
    room.step_quietly();
    assert_eq!(room.focused(), None);

    room.interactable(door).enabled = true;
    room.steer(room.player, 1, None);
    room.press();
    room.step_quietly();
    assert_eq!(room.focused(), Some(door));

    room.show_camera(false);
    room.step_quietly();
    assert_eq!(room.focused(), None);
}

#[test]
fn a_press_on_a_paused_tick_starts_nothing() {
    let mut room = Room::new();
    room.step_quietly();
    room.session.paused_by_tools = true;
    room.press();
    room.step_quietly();
    assert_eq!(room.focused(), Some(room.door));
    room.session.paused_by_tools = false;
    room.press();
    assert_eq!(room.step().len(), 1);
}

#[test]
fn the_options_of_a_target_sort_by_priority_and_can_be_cycled_hidden_or_disabled() {
    let mut room = Room::new();
    room.offer([
        InteractionActionItem {
            input_action: Some(id("interact_alternate")),
            priority: 1,
            ..action("inspect")
        },
        InteractionActionItem {
            priority: 10,
            ..action("take")
        },
        InteractionActionItem {
            availability: InteractionAvailability::Hidden,
            priority: 100,
            ..action("secret")
        },
    ]);
    room.step_quietly();
    assert_eq!(room.focus().options.len(), 2);
    assert_eq!(room.focus().selected_action, Some(id("take")));
    assert_eq!(room.focus().prompt, "prompt.take");

    room.input(1, "interact_alternate", true);
    let used = room.step();
    assert_eq!(used.len(), 1);
    assert_eq!(used[0].action, id("inspect"));

    // The one used last is selected, and the next one is the other.
    room.input(1, "interact_next", true);
    room.step_quietly();
    assert_eq!(room.focus().selected_action, Some(id("take")));

    let door = room.door;
    let door = room.interactable(door);
    door.set_availability(id("take"), InteractionAvailability::Disabled);
    door.action_mut(id("take")).unwrap().disabled_reason = "prompt.bag_full".into();
    door.set_availability(id("inspect"), InteractionAvailability::Hidden);
    room.step_quietly();
    assert_eq!(room.focus().options.len(), 1);
    assert_eq!(
        room.focus().selected_availability,
        InteractionAvailability::Disabled
    );
    assert_eq!(room.focus().disabled_reason, "prompt.bag_full");
    room.press();
    room.step_quietly();
}

/// Test credential component
#[derive(Clone, Debug, Reflect, Component)]
struct KeyCard {
    has_card: bool,
}

fn check_key_cards(mut users: Query<(&KeyCard, &InteractorRuntime, &mut InteractorOverrides)>) {
    for (card, focus, given) in &mut users {
        let override_item = if card.has_card {
            InteractionOverrideItem {
                availability: Some(InteractionAvailability::Available),
                prompt: "prompt.swipe_card".into(),
                ..InteractionOverrideItem::default()
            }
        } else {
            InteractionOverrideItem {
                availability: Some(InteractionAvailability::Disabled),
                disabled_reason: "prompt.card_required".into(),
                ..InteractionOverrideItem::default()
            }
        };
        given.target = focus.candidate;
        given.overrides = vec![InteractionOverrideItem {
            action: id("unlock"),
            ..override_item
        }];
    }
}

struct KeyCardGame;
impl Game for KeyCardGame {
    fn name(&self) -> &'static str {
        "key_cards"
    }
    fn register_types(&self, types: &mut GameTypes) {
        types.component::<KeyCard>();
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        systems
            .add(SystemStage::Gameplay, check_key_cards)
            .before("gameplay.step_interactions");
    }
}

#[test]
fn two_players_look_through_their_own_cameras_and_get_their_own_overrides() {
    let mut room = Room::of(&KeyCardGame);
    let world = &mut room.session.world;
    let rig = |follow_player_slot| FirstPersonCamera {
        follow_player_slot,
        ..FirstPersonCamera::default()
    };
    world.insert(room.camera, rig(1));
    world.insert(room.character, KeyCard { has_card: false });
    world.insert(room.character, InteractorOverrides::default());
    room.offer([action("unlock")]);

    let second = room.session.spawn_at("Second", 10.0, 0.0, 2.0);
    let second_player = room.session.world.spawn("SecondPlayer");
    room.steer(second_player, 2, second);
    let second_camera = room.session.spawn_at("SecondCamera", 10.0, 1.6, 2.0);
    let world = &mut room.session.world;
    world.insert(
        second,
        Interactor {
            reach_m: 3.0,
            ..Interactor::default()
        },
    );
    world.insert(second, KeyCard { has_card: true });
    world.insert(second, InteractorOverrides::default());
    world.insert(second_camera, Camera::default());
    world.insert(second_camera, rig(2));
    let size = Vec3::new(0.5, 1.0, 0.1);
    let second_door = room.spawn_target("SecondDoor", [10.0, 1.0, 0.0], size, [action("unlock")]);

    room.step_quietly();
    let first = room.focus();
    assert_eq!(first.focused, Some(room.reference(room.door)));
    assert_eq!(first.disabled_reason, "prompt.card_required");
    assert_eq!(
        first.selected_availability,
        InteractionAvailability::Disabled
    );
    let other = room.focus_of(second);
    assert_eq!(other.focused, Some(room.reference(second_door)));
    assert_eq!(other.prompt, "prompt.swipe_card");
    assert_eq!(
        other.selected_availability,
        InteractionAvailability::Available
    );

    room.input(1, "interact", true);
    room.input(2, "interact", true);
    let used = room.step();
    assert_eq!(used.len(), 1);
    assert_eq!(used[0].interactor, room.reference(second));
    assert_eq!(used[0].target, room.reference(second_door));
    assert_eq!(used[0].action, id("unlock"));
}

#[test]
fn proximity_ignores_what_a_wall_hides_breaks_ties_by_uuid_and_keeps_its_focus() {
    let mut room = Room::with_npcs_only();
    room.session.world.despawn(room.door);
    let sensor = room.session.spawn_at("Sensor", 0.0, 1.0, 0.0);
    let volume = Collider {
        half_extents_m: Vec3::new(4.0, 2.0, 4.0),
        ..Collider::default()
    };
    room.session.world.insert(sensor, volume);
    room.session.world.insert(sensor, Sensor::default());
    let sensor = room.reference(sensor);
    *room.interactor() = Interactor {
        probe_mode: InteractionProbeMode::Proximity,
        reach_m: 3.5,
        focus_stickiness_weight: 0.25,
        proximity_sensor: Some(sensor),
        ..Interactor::default()
    };
    let stand_at = |room: &mut Room, x: f64| {
        let character = room.character;
        room.session.edit_place(character, |place| {
            place.position = WorldPosition::new(x, 0.0, 0.0);
        });
        room.step_quietly();
        room.focused()
    };
    let spawn_item = |room: &mut Room, high, position: [f64; 3]| {
        let world = &mut room.session.world;
        let item = world
            .spawn_with_uuid("Item", Uuid { high, low: 0 })
            .unwrap();
        let [x, y, z] = position;
        world.insert(item, Transform::at(x, y, z));
        world.insert(
            item,
            Collider {
                half_extents_m: Vec3::splat(0.2),
                ..Collider::default()
            },
        );
        world.insert(
            item,
            RigidBody {
                motion_kind: BodyMotionKind::Kinematic,
                ..RigidBody::default()
            },
        );
        world.insert(
            item,
            Interactable {
                actions: vec![action("take")],
                max_distance_m: 3.5,
                ..Interactable::default()
            },
        );
        item
    };
    let wall = room.session.spawn_at("Wall", 0.0, 1.0, 0.6);
    let wall_size = Collider {
        half_extents_m: Vec3::new(1.5, 1.5, 0.1),
        ..Collider::default()
    };
    room.session.world.insert(wall, wall_size);
    spawn_item(&mut room, 1, [0.0, 1.0, 1.2]);
    let higher = spawn_item(&mut room, 9, [-1.0, 1.0, -1.5]);
    let lower = spawn_item(&mut room, 2, [1.0, 1.0, -1.5]);

    assert_eq!(stand_at(&mut room, 0.0), Some(lower));
    assert_eq!(stand_at(&mut room, -0.08), Some(lower));
    assert_eq!(stand_at(&mut room, -0.85), Some(higher));

    // Without a sensor it looks through everything there is.
    room.interactor().proximity_sensor = None;
    room.step_quietly();
    assert_eq!(room.focused(), Some(higher));
}

#[test]
fn an_npc_starts_with_a_request_what_a_player_starts_with_a_press() {
    let mut room = Room::with_npcs_only();
    let npc = room.spawn_npc(10, 0.0);
    let door = room.door;
    room.offer([
        action("open"),
        InteractionActionItem {
            availability: InteractionAvailability::Hidden,
            ..action("close")
        },
    ]);
    room.ask(npc, door, "close");
    room.step_quietly();

    // A request waits for the end of a pause.
    room.session.paused_by_tools = true;
    room.ask(npc, door, "open");
    room.step_quietly();
    room.session.paused_by_tools = false;
    let used = room.step();
    assert_eq!(used.len(), 1);
    assert!(used[0].player.is_none());
    assert_eq!(used[0].interactor, room.reference(npc));
    assert_eq!(used[0].target, room.reference(door));
    assert_eq!(used[0].action, id("open"));
}

#[test]
fn a_requested_hold_of_a_players_character_runs_to_its_end_without_a_held_input() {
    let mut room = Room::new();
    room.offer([held("search", 0.1)]);
    room.step_quietly();
    room.ask(room.character, room.door, "search");
    let mut completed = Vec::new();
    for _ in 0..12 {
        completed.extend(room.step());
        assert_eq!(room.canceled(), []);
    }
    assert_eq!(completed.len(), 1);
    assert_eq!(completed[0].action, id("search"));
}

#[test]
fn a_paused_hold_does_not_move_on_to_another_action_when_the_held_one_is_gone() {
    let mut room = Room::new();
    let lock = InteractionActionItem {
        input_action: Some(id("lock")),
        ..held("lock", 0.5)
    };
    room.offer([held("search", 0.5), lock.clone()]);
    room.step_quietly();
    room.press();
    room.step_quietly();
    assert!(room.focus().in_progress);

    room.session.paused_by_tools = true;
    room.offer([lock]);
    room.step_quietly();
    assert_eq!(room.focus().selected_action, Some(id("search")));

    room.session.paused_by_tools = false;
    room.step_quietly();
    assert_eq!(room.canceled(), [InteractionCancelReason::ConditionFailed]);
}

#[test]
fn a_timed_interaction_takes_as_long_at_every_tick_rate() {
    for ticks_per_sec in [30.0, 60.0] {
        let mut room = Room::new();
        let time = room.session.world.resource_mut::<FixedTime>().unwrap();
        time.step_sec = 1.0 / ticks_per_sec;
        room.interactor().toggle_sustained_interactions = true;
        room.offer([held("harvest", 0.5)]);
        room.step_quietly();
        room.press();
        let ticks = (1..=120)
            .find(|_| !room.step().is_empty())
            .expect("completes");
        let took_sec = f64::from(ticks) / ticks_per_sec;
        assert!((took_sec - 0.5).abs() <= 1.0 / ticks_per_sec + 1e-6);
    }
}

#[test]
fn the_press_that_stops_a_toggled_interaction_does_not_start_it_again() {
    let mut room = Room::new();
    room.offer([InteractionActionItem {
        input_mode: InteractionInputMode::Toggle,
        ..held("harvest", 0.5)
    }]);
    room.step_quietly();
    room.press();
    for _ in 0..2 {
        room.step_quietly();
        assert!(room.focus().in_progress);
    }
    room.press();
    room.step_quietly();
    assert_eq!(room.canceled(), [InteractionCancelReason::Canceled]);
    assert!(!room.focus().in_progress);
    assert_eq!(room.focused(), Some(room.door));
}

#[test]
fn a_hold_ends_on_release_keeps_its_target_while_looking_away_and_stands_still_in_a_pause() {
    let mut room = Room::new();
    room.offer([held("search", 0.1)]);
    room.step_quietly();
    room.press();
    room.step_quietly();
    assert!(room.focus().in_progress);
    room.step_quietly();
    assert_eq!(room.canceled(), [InteractionCancelReason::InputReleased]);
    assert!(!room.focus().in_progress);

    room.press();
    room.step_quietly();
    let camera = room.camera;
    room.session.edit_place(camera, |place| {
        place.rotation = quat_from_pitch_yaw_roll_deg(Vec3::new(0.0, 90.0, 0.0));
    });
    room.hold();
    room.step_quietly();
    assert!(room.focus().in_progress);
    assert_eq!(room.focused(), Some(room.door));

    let elapsed_sec = room.focus().elapsed_sec;
    room.session.paused_by_tools = true;
    room.step_quietly();
    assert!(room.focus().in_progress);
    assert_eq!(room.focus().elapsed_sec, elapsed_sec);
    room.session.paused_by_tools = false;

    let mut completed = Vec::new();
    for _ in 0..6 {
        room.hold();
        completed.extend(room.step());
        assert_eq!(room.canceled(), []);
        if !completed.is_empty() {
            break;
        }
    }
    assert_eq!(completed.len(), 1);
}

#[test]
fn the_lower_uuid_takes_a_once_per_tick_action_when_two_ask_on_the_same_tick() {
    let mut room = Room::with_npcs_only();
    let first = room.spawn_npc(10, -0.5);
    let second = room.spawn_npc(20, 0.5);
    let once = InteractionActionItem {
        once_per_tick: true,
        ..action("take")
    };
    let key = room.spawn_target("Key", [0.0, 0.8, 0.5], Vec3::splat(0.15), [once]);
    room.ask(second, key, "take");
    room.ask(first, key, "take");
    let taken = room.step();
    assert_eq!(taken.len(), 1);
    assert_eq!(taken[0].interactor, room.reference(first));
}

fn sit() -> InteractionActionItem {
    InteractionActionItem {
        slot: Some(id("seat")),
        ..action("sit")
    }
}
fn seat() -> InteractionSlotItem {
    InteractionSlotItem {
        slot: id("seat"),
        hold_after_complete: true,
        ..InteractionSlotItem::default()
    }
}

#[test]
fn a_seat_is_claimed_refuses_a_rival_is_occupied_and_is_free_once_its_user_is_gone() {
    let mut room = Room::with_npcs_only();
    let first = room.spawn_npc(10, -0.5);
    let second = room.spawn_npc(20, 0.5);
    let chair = room.spawn_chair(sit(), seat());
    room.step_quietly();
    room.assert_seat(chair, InteractionSlotPhase::Free, None);

    room.claim(first, chair, "seat");
    room.ask(second, chair, "sit");
    room.step_quietly();
    room.assert_seat(chair, InteractionSlotPhase::Claimed, Some(first));

    room.ask(first, chair, "sit");
    let sat = room.step();
    assert_eq!(sat.len(), 1);
    assert_eq!(sat[0].slot, Some(id("seat")));
    room.assert_seat(chair, InteractionSlotPhase::Occupied, Some(first));

    room.session.world.despawn(first);
    room.step_quietly();
    room.assert_seat(chair, InteractionSlotPhase::Free, None);

    room.ask(second, chair, "sit");
    assert_eq!(room.step().len(), 1);
    room.assert_seat(chair, InteractionSlotPhase::Occupied, Some(second));
    room.release(second, chair, "seat");
    room.step_quietly();
    room.assert_seat(chair, InteractionSlotPhase::Free, None);
}

#[test]
fn a_slot_has_its_place_on_the_target() {
    let slot = InteractionSlotItem {
        local_offset_m: Vec3::new(0.0, 0.0, 0.4),
        local_yaw_deg: Degrees(180.0),
        ..seat()
    };
    let chair = GlobalTransform {
        position: WorldPosition::new(0.0, 0.5, 0.5),
        ..GlobalTransform::default()
    };
    let away = slot
        .position_on(&chair)
        .distance_to(WorldPosition::new(0.0, 0.5, 0.9));
    assert!(away < 1e-4);
    let forward = slot.rotation_on(&chair) * Vec3::NEG_Z;
    assert!((forward.z - 1.0).abs() < 1e-5);
}

#[test]
fn a_finished_hold_takes_its_slot_again_when_that_was_released_half_way() {
    let mut room = Room::with_npcs_only();
    let npc = room.spawn_npc(10, 0.0);
    let slow_sit = InteractionActionItem {
        duration_sec: 0.2,
        ..sit()
    };
    let chair = room.spawn_chair(slow_sit, seat());
    room.step_quietly();
    room.ask(npc, chair, "sit");
    room.step_quietly();
    room.release(npc, chair, "seat");
    let completed: usize = (0..30).map(|_| room.step().len()).sum();
    assert_eq!(completed, 1);
    room.assert_seat(chair, InteractionSlotPhase::Occupied, Some(npc));
}

#[test]
fn an_action_without_a_slot_leaves_an_unnamed_slot_to_its_holder() {
    let mut room = Room::with_npcs_only();
    let holder = room.spawn_npc(10, -0.5);
    let reader = room.spawn_npc(20, 0.5);
    let chair = room.spawn_chair(action("read"), InteractionSlotItem::default());
    room.step_quietly();
    room.claim(holder, chair, "");
    room.step_quietly();
    room.ask(reader, chair, "read");
    assert_eq!(room.step().len(), 1);
    room.assert_seat(chair, InteractionSlotPhase::Claimed, Some(holder));
}

#[test]
fn a_claim_on_something_without_that_slot_says_why_it_is_dropped() {
    let mut room = Room::new();
    let npc = room.spawn_npc(10, 0.5);
    let chair = room.spawn_chair(sit(), seat());
    let rock = room.session.world.spawn("Rock");
    let mut warning_of = |target, slot| {
        room.claim(npc, target, slot);
        let ((), logged) = capture(|| room.step_quietly());
        logged
            .into_iter()
            .find(|(level, _)| *level == Level::Warn)
            .map(|(_, text)| text)
    };
    assert_eq!(warning_of(chair, "seat"), None);
    let misspelled = warning_of(chair, "saet").unwrap();
    assert!(misspelled.contains("InteractionClaimSlotRequest") && misspelled.contains("'saet'"));
    assert!(warning_of(rock, "seat").is_some());
}

/// Test: names the last action completed
#[derive(Clone, Debug, Reflect, Component)]
struct LastUsed {
    action: StringId,
}
fn note_use(used: Messages<InteractionMessage>, mut notes: Query<&mut LastUsed>) {
    for (note, message) in notes.iter_mut().zip(used.iter()) {
        note.action = message.action;
    }
}
struct NotingGame;
impl Game for NotingGame {
    fn name(&self) -> &'static str {
        "noting"
    }
    fn register_types(&self, types: &mut GameTypes) {
        types.component::<LastUsed>();
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        systems.add(SystemStage::Gameplay, note_use);
    }
}

#[test]
fn a_system_of_the_game_hears_of_an_interaction_on_the_same_tick() {
    let mut room = Room::of(&NotingGame);
    let door = room.door;
    room.session.world.insert(door, LastUsed::default());
    room.press();
    room.step();
    let note: &LastUsed = room.session.world.expect(door);
    assert_eq!(note.action, id("open"));
}

#[test]
fn the_reach_to_a_mesh_is_measured_to_the_mesh_and_not_to_a_box_around_its_origin() {
    for shape in [
        ColliderShapeKind::ConvexHull,
        ColliderShapeKind::StaticTriangleMesh,
    ] {
        let mut room = Room::new();
        // A capsule that lies toward the character: its near end is 2 m from its origin.
        let door = room.door;
        room.session.edit_place(door, |place| {
            place.rotation = Quat::from_axis_angle(Vec3::X, 90.0_f32.to_radians());
            place.scale = Vec3::splat(2.0);
        });
        let mesh = Collider {
            shape,
            mesh_asset_path: Some(MeshPath::from_text("engine://primitives/capsule")),
            ..Collider::default()
        };
        room.session.world.insert(door, mesh);
        let mut is_reached_from = |z: f64| {
            let (character, camera) = (room.character, room.camera);
            room.session
                .edit_place(character, |place| place.position.z = z);
            room.session.edit_place(camera, |place| {
                place.position = WorldPosition::new(0.0, 1.0, z + 1.0);
            });
            room.step();
            room.press();
            room.step().len() == 1
        };
        assert!(is_reached_from(4.5), "{shape:?}");
        assert!(!is_reached_from(5.5), "{shape:?}");
    }
}
