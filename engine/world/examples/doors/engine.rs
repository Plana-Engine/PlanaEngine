//! The part of the interaction, mover and sound modules that a door needs.

use plana_core::json_object;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::reflect::FieldFilter;
use plana_core::string_id::StringId;
use plana_world::components::{SoundPlayRequest, Transform};
use plana_world::entity::EntityRef;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::world::{Message, Request, World};
use plana_world::{Component, NamedEnum, Reflect};

use crate::doors::{Door, add_door_systems, register_door_components};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum Availability {
    #[default]
    Available,
    Disabled,
    Hidden,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum HorrorState {
    #[default]
    Title,
    Playing,
}

#[derive(Clone, Debug, Reflect)]
pub struct InteractionActionItem {
    pub action: StringId,
    pub availability: Availability,
}
#[derive(Clone, Debug, Reflect, Component)]
pub struct Interactable {
    pub actions: Vec<InteractionActionItem>,
}
impl Interactable {
    pub fn set_availability(&mut self, action: &str, availability: Availability) {
        for item in self
            .actions
            .iter_mut()
            .filter(|item| item.action.text() == action)
        {
            item.availability = availability;
        }
    }
}
#[derive(Clone, Debug, Reflect)]
pub struct InteractionOverrideItem {
    pub action: StringId,
    pub availability: Availability,
    pub prompt: String,
}
#[derive(Clone, Debug, Reflect, Component)]
pub struct InteractorAffordances {
    pub target: EntityRef,
    pub overrides: Vec<InteractionOverrideItem>,
}
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = InteractorAffordances)]
pub struct InteractorRuntime {
    pub candidate: EntityRef,
}
#[derive(Clone, Debug, Reflect, Component)]
pub struct KeyRing {
    pub keys: Vec<StringId>,
}
impl KeyRing {
    pub fn has(&self, key: StringId) -> bool {
        self.keys.contains(&key)
    }
}
#[derive(Clone, Debug, Reflect)]
pub struct InteractionMessage {
    pub interactor: EntityRef,
    pub target: EntityRef,
    pub action: StringId,
}
impl Message for InteractionMessage {}
#[derive(Clone, Debug, Reflect)]
pub struct MoverMoveRequest {
    pub mover: EntityRef,
    pub offset_m: Vec3,
    pub rotation_offset: Quat,
}
impl Request for MoverMoveRequest {}
#[derive(Clone, Debug, Reflect)]
pub struct NoiseRequest {
    pub source: EntityRef,
    pub position: WorldPosition,
    #[field(default = 10.0)]
    pub range_m: f32,
}
impl Request for NoiseRequest {}

pub fn try_door() {
    let mut world = World::new(1);
    register_door_components(&mut world);
    world.register::<Interactable>();
    world.register::<InteractorAffordances>();
    world.register::<InteractorRuntime>();
    world.register::<KeyRing>();
    world.register_message::<InteractionMessage>();
    world.register_request::<MoverMoveRequest>();
    world.register_request::<NoiseRequest>();
    let door = world.spawn("Door");
    let fields = json_object! {
        "Transform": json_object! {},
        "Door": json_object! { "RequiredKey": "red", "LockedSound": "game://locked.soundcue.json" },
    };
    world
        .patch_components_json(door, &fields, FieldFilter::Saved)
        .unwrap();
    assert!(world.has::<Transform>(door));
    let user = world.spawn("User");
    world.insert(user, KeyRing::default());

    let mut systems = Scheduler::default();
    systems
        .add(SystemStage::Gameplay, |_: &plana_world::world::Entities| {})
        .named("gameplay.interaction");
    add_door_systems(&mut systems);
    let mut open = |world: &mut World| {
        let (interactor, target) = (
            world.entities().make_ref(user),
            world.entities().make_ref(door),
        );
        world.clear_messages();
        world.write_message(InteractionMessage {
            interactor,
            target,
            action: StringId::new("open"),
        });
        systems.run_stage(SystemStage::Gameplay, world).unwrap();
        let moves = world.take_requests::<MoverMoveRequest>().len();
        let sounds = world.take_requests::<SoundPlayRequest>().len();
        let noises = world.take_requests::<NoiseRequest>().len();
        (world.expect::<Door>(door).open, moves, sounds, noises)
    };
    println!(
        "without the key (open, moves, sounds, noises): {:?}",
        open(&mut world)
    );
    world
        .get_mut::<KeyRing>(user)
        .unwrap()
        .keys
        .push(StringId::new("red"));
    println!("with the key: {:?}", open(&mut world));
}
