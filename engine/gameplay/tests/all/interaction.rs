use plana_core::asset_path::MeshPath;
use plana_core::logging::capture;
use plana_core::math::{Quat, Vec3, WorldPosition, quat_from_pitch_yaw_roll_deg};
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_gameplay::camera_rig::FirstPersonCamera;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::interaction::{
    BUSY_REASON, IN_USE_REASON, InteractRequest, Interactable, InteractableRuntime,
    InteractionActionItem, InteractionAvailability, InteractionCancelReason,
    InteractionCanceledMessage, InteractionInputMode, InteractionMessage, InteractionOptionItem,
    InteractionProbeMode, InteractionReleaseRequest, InteractionStartedMessage, Interactor,
    InteractorRuntime, NOT_OFFERED_REASON, OUT_OF_REACH_REASON, Offers,
};
use plana_gameplay::player::{Player, PlayerInputs};
use plana_gameplay::player_character_input::PlayerCharacters;
use plana_physics::components::{BodyMotionKind, Collider, ColliderShapeKind, RigidBody, Sensor};
use plana_world::components::{Camera, ChildOf, Transform};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::input::actions::{ActionState, ResolvedInputActions};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::Message;
use plana_world::world::params::Messages;
use plana_world::{Component, InputActions, Reflect};

use crate::{Session, id};

#[derive(Clone, Copy, InputActions)]
enum InputAction {
    Interact,
    InteractNext,
}

fn use_things(mut characters: PlayerCharacters) {
    for (_, mut character) in characters.iter_mut() {
        character.interact_with(InputAction::Interact, InputAction::InteractNext);
    }
}

struct DoorGame;
impl Game for DoorGame {
    fn name(&self) -> &'static str {
        "door"
    }
    fn register_types(&self, _: &mut GameTypes) {}
    fn add_systems(&self, systems: &mut GameSystems) {
        systems.add(SystemStage::Input, use_things);
    }
}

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
        Self::of(&DoorGame)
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

    fn spawn_chair(&mut self, action: InteractionActionItem) -> EntityId {
        let size = Vec3::new(0.35, 0.5, 0.35);
        self.spawn_target("Chair", [0.0, 0.5, 0.5], size, [action])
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
        };
        self.session.world.send_request(request);
    }
    fn release(&mut self, interactor: EntityId) {
        let interactor = self.reference(interactor);
        self.session
            .world
            .send_request(InteractionReleaseRequest { interactor });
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
    fn selected(&self) -> &InteractionOptionItem {
        self.focus().selected().expect("something to do")
    }
    fn is_busy(&self) -> bool {
        self.focus().in_progress().is_some()
    }
    #[track_caller]
    fn assert_used_by(&self, target: EntityId, user: impl Into<Option<EntityId>>) {
        let runtime: &InteractableRuntime = self.session.world.expect(target);
        let entities = self.session.world.entities();
        let users: Vec<_> = (runtime.users.iter())
            .map(|item| entities.resolve(&item.user).unwrap())
            .collect();
        assert_eq!(users, Vec::from_iter(user.into()));
    }
}

#[test]
fn an_interactor_focuses_what_its_player_looks_at_and_a_press_names_the_target_and_action() {
    let mut room = Room::new();
    room.step_quietly();
    assert_eq!(room.focused(), Some(room.door));
    assert_eq!(room.selected().action, id("open"));
    assert_eq!(room.selected().prompt, "prompt.open");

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
    assert!(room.focus().selected().is_none());
}

/// Test: a target that a rule narrows for everybody
#[derive(Clone, Debug, Reflect, Component)]
struct Narrowed {
    hidden: StringId,
    disabled: StringId,
    prompt: String,
}
fn narrow(mut offers: Offers<Narrowed>) {
    for mut offer in offers.iter_mut() {
        if offer.action() == offer.thing.hidden.text() {
            offer.hide();
        }
        if offer.action() == offer.thing.disabled.text() {
            offer.disable("prompt.bag_full");
        }
        if !offer.thing.prompt.is_empty() {
            offer.set_prompt(&offer.thing.prompt);
        }
    }
}

/// Test: whoever has no card cannot unlock
#[derive(Clone, Debug, Reflect, Component)]
struct KeyCard {
    has_card: bool,
}
fn ask_for_a_card(mut offers: Offers<Interactable>, cards: Query<&KeyCard>) {
    for mut offer in offers.iter_mut() {
        if offer.action() != "unlock" {
            continue;
        }
        if cards.get(offer.user).is_some_and(|card| card.has_card) {
            offer.set_prompt("prompt.swipe_card");
        } else {
            offer.disable("prompt.card_required");
        }
    }
}
fn pick_faster_with_a_card(mut offers: Offers<Interactable>, cards: Query<&KeyCard>) {
    for mut offer in offers.iter_mut() {
        if offer.action() == "pick" && cards.get(offer.user).is_some_and(|card| card.has_card) {
            offer.set_duration(0.5);
        }
    }
}

struct RuleGame;
impl Game for RuleGame {
    fn name(&self) -> &'static str {
        "rules"
    }
    fn register_types(&self, types: &mut GameTypes) {
        types.component::<Narrowed>();
        types.component::<KeyCard>();
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        systems.add(SystemStage::Input, use_things);
        systems.add_interaction_rule(narrow);
        systems.add_interaction_rule(ask_for_a_card);
        systems.add_interaction_rule(pick_faster_with_a_card);
    }
}

#[test]
fn a_rule_names_hides_and_disables_and_no_other_rule_allows_again() {
    let mut room = Room::of(&RuleGame);
    let door = room.door;
    room.offer([action("open"), action("unlock"), action("knock")]);
    let narrowed = Narrowed {
        hidden: id("unlock"),
        disabled: id("open"),
        prompt: "prompt.jammed_door".into(),
    };
    room.session.world.insert(door, narrowed);
    room.step_quietly();
    let options: Vec<_> = (room.focus().options.iter())
        .map(|option| (option.action, option.disabled_reason.as_str()))
        .collect();
    assert_eq!(
        options,
        [(id("open"), "prompt.bag_full"), (id("knock"), "")]
    );
    assert_eq!(room.selected().action, id("knock"));
    assert_eq!(room.selected().prompt, "prompt.jammed_door");

    room.offer([action("open")]);
    room.press();
    room.step_quietly();
    assert_eq!(
        room.selected().availability,
        InteractionAvailability::Disabled
    );
    // The prompt stays on the screen in a pause.
    room.session.paused_by_tools = true;
    room.step_quietly();
    assert_eq!(room.selected().disabled_reason, "prompt.bag_full");
}

#[test]
fn a_rule_holds_for_an_npc_that_looks_at_nothing_and_the_log_says_where_it_stands() {
    let mut room = Room::of(&RuleGame);
    room.show_camera(false);
    room.offer([action("unlock")]);
    let (npc, door) = (room.spawn_npc(10, 0.0), room.door);
    room.session.world.insert(npc, KeyCard { has_card: false });
    room.ask(npc, door, "unlock");
    let ((), logged) = capture(|| room.step_quietly());
    let refusal = logged.iter().find(|(_, text)| text.contains("refused"));
    let (_, refusal) = refusal.expect("the refusal is logged");
    assert!(refusal.contains("prompt.card_required"), "{refusal}");
    assert!(refusal.contains("interaction.rs:"), "{refusal}");

    room.session.world.insert(npc, KeyCard { has_card: true });
    room.ask(npc, door, "unlock");
    assert_eq!(room.step().len(), 1);
}

#[test]
fn a_refused_request_tells_its_reason_until_one_is_carried_out() {
    let mut room = Room::of(&RuleGame);
    room.offer([action("open"), action("unlock"), held("bar", 1.0)]);
    let door = room.door;
    let npc = room.spawn_npc(1, 0.5);
    let refused_with = |room: &mut Room, name: &str| {
        room.ask(npc, door, name);
        room.step_quietly();
        let refusal = room.focus_of(npc).last_refusal.clone();
        refusal.map(|refusal| refusal.reason)
    };
    let unlock = refused_with(&mut room, "unlock");
    assert_eq!(unlock.as_deref(), Some("prompt.card_required"));
    let sing = refused_with(&mut room, "sing");
    assert_eq!(sing.as_deref(), Some(NOT_OFFERED_REASON));
    assert_eq!(refused_with(&mut room, "bar"), None);
    let open = refused_with(&mut room, "open");
    assert_eq!(open.as_deref(), Some(BUSY_REASON));

    let mut room = Room::with_npcs_only();
    let (far, door) = (room.spawn_npc(2, 20.0), room.door);
    room.ask(far, door, "open");
    room.step_quietly();
    let refusal = room.focus_of(far).last_refusal.as_ref().unwrap();
    assert_eq!(refusal.reason, OUT_OF_REACH_REASON);
    assert_eq!(refusal.target, room.reference(door));
}

#[test]
fn a_rule_sets_how_long_an_action_takes_a_character() {
    let ticks = |has_card| {
        let mut room = Room::of(&RuleGame);
        room.offer([held("pick", 1.0)]);
        let character = room.character;
        room.session.world.insert(character, KeyCard { has_card });
        room.press();
        room.step_quietly();
        (1..100).find(|_| {
            room.hold();
            !room.step().is_empty()
        })
    };
    assert_eq!((ticks(false), ticks(true)), (Some(59), Some(29)));
}

#[test]
fn a_press_meant_for_an_action_that_is_gone_does_not_start_the_next_one() {
    let mut room = Room::new();
    room.offer([action("potion"), action("key")]);
    room.step_quietly();
    assert_eq!(room.selected().action, id("potion"));
    room.offer([action("key")]);
    room.press();
    room.step_quietly();
    assert_eq!(room.selected().action, id("key"));
    (0..20).for_each(|_| room.step_quietly());
    room.press();
    assert_eq!(room.step().len(), 1);

    // What takes the place of the one that is gone was not there to be meant.
    room.offer([action("close")]);
    room.press();
    assert_eq!(room.step().len(), 1);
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
fn the_options_of_a_target_sort_by_priority_and_can_be_cycled() {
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
    ]);
    room.step_quietly();
    assert_eq!(room.focus().options.len(), 2);
    assert_eq!(room.selected().action, id("take"));
    assert_eq!(room.selected().prompt, "prompt.take");

    room.input(1, "interact_alternate", true);
    let used = room.step();
    assert_eq!(used.len(), 1);
    assert_eq!(used[0].action, id("inspect"));

    // The one used last is selected, and the next one is the other.
    room.input(1, "interact_next", true);
    room.step_quietly();
    assert_eq!(room.selected().action, id("take"));
}

#[test]
fn two_players_look_through_their_own_cameras_and_are_judged_by_their_own_cards() {
    let mut room = Room::of(&RuleGame);
    let world = &mut room.session.world;
    let rig = |follow_player_slot| FirstPersonCamera {
        follow_player_slot,
        ..FirstPersonCamera::default()
    };
    world.insert(room.camera, rig(1));
    world.insert(room.character, KeyCard { has_card: false });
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
    world.insert(second_camera, Camera::default());
    world.insert(second_camera, rig(2));
    let size = Vec3::new(0.5, 1.0, 0.1);
    let second_door = room.spawn_target("SecondDoor", [10.0, 1.0, 0.0], size, [action("unlock")]);

    room.step_quietly();
    assert_eq!(room.focused(), Some(room.door));
    assert_eq!(room.selected().disabled_reason, "prompt.card_required");
    let other = room.focus_of(second);
    assert_eq!(other.focused, Some(room.reference(second_door)));
    let option = other.selected().unwrap();
    assert_eq!(option.prompt, "prompt.swipe_card");
    assert_eq!(option.availability, InteractionAvailability::Available);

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
    assert!(room.is_busy());

    room.session.paused_by_tools = true;
    room.offer([lock]);
    room.step_quietly();
    assert_eq!(room.selected().action, id("search"));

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
        assert!(room.is_busy());
    }
    room.press();
    room.step_quietly();
    assert_eq!(room.canceled(), [InteractionCancelReason::Canceled]);
    assert!(!room.is_busy());
    assert_eq!(room.focused(), Some(room.door));
}

#[test]
fn a_hold_ends_on_release_keeps_its_target_while_looking_away_and_stands_still_in_a_pause() {
    let mut room = Room::new();
    room.offer([held("search", 0.1)]);
    room.step_quietly();
    room.press();
    room.step_quietly();
    assert!(room.is_busy());
    room.step_quietly();
    assert_eq!(room.canceled(), [InteractionCancelReason::InputReleased]);
    assert!(!room.is_busy());

    room.press();
    room.step_quietly();
    let camera = room.camera;
    room.session.edit_place(camera, |place| {
        place.rotation = quat_from_pitch_yaw_roll_deg(Vec3::new(0.0, 90.0, 0.0));
    });
    room.hold();
    room.step_quietly();
    assert!(room.is_busy());
    assert_eq!(room.focused(), Some(room.door));

    let elapsed_sec = room.focus().elapsed_sec;
    room.session.paused_by_tools = true;
    room.step_quietly();
    assert!(room.is_busy());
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
fn of_two_who_use_a_target_on_the_same_tick_the_lower_uuid_gets_it_unless_it_is_shared() {
    for (shared, expected) in [(false, 1), (true, 2)] {
        let mut room = Room::with_npcs_only();
        let first = room.spawn_npc(10, -0.5);
        let second = room.spawn_npc(20, 0.5);
        let size = Vec3::splat(0.15);
        let key = room.spawn_target("Key", [0.0, 0.8, 0.5], size, [action("take")]);
        room.interactable(key).shared = shared;
        room.ask(second, key, "take");
        room.ask(first, key, "take");
        let taken = room.step();
        assert_eq!(taken.len(), expected);
        assert_eq!(taken[0].interactor, room.reference(first));
    }
}

fn sit() -> InteractionActionItem {
    InteractionActionItem {
        stays_occupied: true,
        ..action("sit")
    }
}

#[test]
fn a_seat_stays_occupied_until_its_user_leaves_it_or_is_gone() {
    let mut room = Room::with_npcs_only();
    let first = room.spawn_npc(10, -0.5);
    let second = room.spawn_npc(20, 0.5);
    let chair = room.spawn_chair(sit());
    room.ask(first, chair, "sit");
    assert_eq!(room.step().len(), 1);
    room.assert_used_by(chair, first);
    // Neither somebody else nor the one who sits there can sit down again.
    room.ask(second, chair, "sit");
    room.ask(first, chair, "sit");
    room.step_quietly();
    room.assert_used_by(chair, first);

    room.release(first);
    room.step_quietly();
    room.assert_used_by(chair, None);
    room.ask(second, chair, "sit");
    assert_eq!(room.step().len(), 1);
    room.session.world.despawn(second);
    room.step_quietly();
    room.assert_used_by(chair, None);
}

#[test]
fn what_somebody_works_on_is_shown_as_in_use_and_is_free_afterwards() {
    let mut room = Room::new();
    let (npc, door) = (room.spawn_npc(10, 0.5), room.door);
    room.offer([held("search", 0.1)]);
    room.ask(npc, door, "search");
    room.step_quietly();
    room.assert_used_by(door, npc);
    room.press();
    room.step_quietly();
    assert_eq!(room.selected().disabled_reason, IN_USE_REASON);
    let completed: usize = (0..12).map(|_| room.step().len()).sum();
    assert_eq!(completed, 1);
    room.assert_used_by(door, None);
    assert_eq!(
        room.selected().availability,
        InteractionAvailability::Available
    );
}

#[test]
fn a_player_among_several_seats_is_offered_a_free_one() {
    let mut room = Room::with_npcs_only();
    room.session.world.despawn(room.door);
    room.interactor().probe_mode = InteractionProbeMode::Proximity;
    let size = Vec3::new(0.3, 0.5, 0.3);
    let near = room.spawn_target("Near", [0.0, 0.5, 1.0], size, [sit()]);
    let far = room.spawn_target("Far", [0.9, 0.5, 0.8], size, [sit()]);
    room.step_quietly();
    assert_eq!(room.focused(), Some(near));
    let npc = room.spawn_npc(10, 0.0);
    room.ask(npc, near, "sit");
    room.step();
    room.step_quietly();
    assert_eq!(room.focused(), Some(far));
}

#[test]
fn an_action_of_a_character_that_leaves_its_seat_ends_at_once() {
    let mut room = Room::new();
    room.offer([held("repair", 1.0)]);
    room.step_quietly();
    room.press();
    room.step_quietly();
    room.hold();
    room.step_quietly();
    assert!(room.is_busy());
    room.release(room.character);
    room.hold();
    room.step_quietly();
    assert_eq!(room.canceled(), [InteractionCancelReason::Canceled]);
    for _ in 0..90 {
        room.step_quietly();
    }
}

#[test]
fn each_of_ten_items_taken_in_one_tick_is_told() {
    let mut room = Room::with_npcs_only();
    let npc = room.spawn_npc(1, 0.0);
    let items: Vec<_> = (0..10_u8)
        .map(|index| {
            let x = f64::from(index) * 0.15 - 0.7;
            let size = Vec3::splat(0.05);
            room.spawn_target("Item", [x, 0.5, 1.0], size, [action("take")])
        })
        .collect();
    room.step_quietly();
    for &item in &items {
        room.ask(npc, item, "take");
    }
    assert_eq!(room.step().len(), items.len());
    room.step_quietly();
    assert!(room.focus_of(npc).events.len() <= 16);
}

#[test]
fn every_start_has_one_end() {
    let mut room = Room::new();
    let started = |room: &Room| room.written::<InteractionStartedMessage>().len();
    room.press();
    let used = room.step();
    assert_eq!((started(&room), used.len()), (1, 1));

    room.offer([held("search", 0.1)]);
    room.press();
    room.step_quietly();
    assert_eq!(started(&room), 1);
    room.step_quietly();
    assert_eq!(started(&room), 0);
    assert_eq!(room.canceled(), [InteractionCancelReason::InputReleased]);
    let door = room.door;
    room.assert_used_by(door, None);
}

#[test]
fn a_request_that_cannot_be_carried_out_says_why() {
    let mut room = Room::new();
    let (door, character) = (room.door, room.character);
    let rock = room.session.spawn_at("Rock", 0.0, 0.0, 1.0);
    let far = room.spawn_target("Far", [0.0, 1.0, -9.0], Vec3::splat(0.2), [action("open")]);
    let mut log_of = |interactor, target, name| {
        room.ask(interactor, target, name);
        let ((), logged) = capture(|| room.step_quietly());
        let texts: Vec<_> = logged.into_iter().map(|(_, text)| text).collect();
        texts.join(" ")
    };
    assert!(log_of(rock, door, "open").contains("has no Interactor"));
    assert!(log_of(character, rock, "open").contains("is not an Interactable"));
    assert!(log_of(character, door, "opne").contains("does not offer it"));
    assert!(log_of(character, far, "open").contains("out of reach"));

    room.offer([held("search", 1.0), action("open")]);
    room.ask(character, door, "search");
    room.step_quietly();
    room.ask(character, door, "open");
    let ((), logged) = capture(|| room.step_quietly());
    assert!(logged.iter().any(|(_, text)| text.contains("busy")));
}

#[test]
fn the_seats_of_a_car_are_children_without_a_collider_and_the_one_looked_at_is_offered() {
    let mut room = Room::new();
    let car = room.door;
    room.session.world.remove::<Interactable>(car);
    let parent = Some(room.reference(car));
    let mut add_seat = |name: &str, x: f64| {
        let seat = room.session.spawn_at(name, x, 0.0, 0.0);
        let interactable = Interactable {
            actions: vec![sit()],
            max_distance_m: 3.0,
            ..Interactable::default()
        };
        room.session.world.insert(seat, interactable);
        room.session.world.insert(seat, ChildOf { parent });
        seat
    };
    let (left, right) = (add_seat("Left", -0.4), add_seat("Right", 0.4));
    let camera = room.camera;
    let mut look_at = |x: f64| {
        room.session
            .edit_place(camera, |place| place.position.x = x);
        room.step_quietly();
        room.focused()
    };
    assert_eq!(look_at(0.2), Some(right));
    assert_eq!(look_at(-0.2), Some(left));

    room.press();
    assert_eq!(room.step().len(), 1);
    room.assert_used_by(left, room.character);
    room.assert_used_by(right, None);
    // The left one is taken, by the player: the other one is still there to change over to.
    room.step_quietly();
    assert_eq!(room.focused(), Some(right));
}

#[test]
fn a_switch_at_the_height_of_the_chest_is_as_near_as_one_at_the_feet() {
    for height_m in [0.1, 0.5, 1.0] {
        let mut room = Room::with_npcs_only();
        room.session.world.despawn(room.door);
        let place = [0.0, height_m, 0.3];
        let switch = room.spawn_target("Switch", place, Vec3::splat(0.05), [action("press")]);
        for (max_distance_m, uses) in [(1.6, 0), (1.7, 1)] {
            room.interactable(switch).max_distance_m = max_distance_m;
            room.ask(room.character, switch, "press");
            assert_eq!(room.step().len(), uses, "{height_m} {max_distance_m}");
        }
    }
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
        systems.add(SystemStage::Input, use_things);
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
