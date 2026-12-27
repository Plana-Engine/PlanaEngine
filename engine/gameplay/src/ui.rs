//! What a game and its UI say to each other.

use log::warn;
use plana_core::asset_path::UiScreenPath;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::names::describe_unknown_name;
use plana_core::string_id::StringId;
use plana_core::ui_control::UiControlValue;
use plana_world::scheduler::Scheduler;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::world::params::{MessageWriter, Res, Taker};
use plana_world::world::resources::NoOne;
use plana_world::world::{Message, Request, World};
use plana_world::{Reflect, Resource};

/// Opens a UI screen over the open ones
#[derive(Clone, Debug, Reflect)]
pub struct OpenScreenRequest {
    /// The screen file (.ui.json)
    pub path: UiScreenPath,
}
impl Request for OpenScreenRequest {}

/// Closes an open UI screen
#[derive(Clone, Debug, Reflect)]
pub struct CloseScreenRequest {
    /// The screen file (.ui.json)
    pub path: UiScreenPath,
}
impl Request for CloseScreenRequest {}

/// A UI button asks the game for an action
#[derive(Clone, Debug, Reflect)]
pub struct UiActionRequest {
    /// A name the game registered
    pub action: StringId,
    /// What the player set the control to
    pub value: UiControlValue,
    /// A TextInput's text
    pub text: String,
    /// The UiList item index of the row the control is in, if it is in a list row
    pub item: Option<u32>,
    /// The name of that UiList's entity
    pub list: StringId,
}
impl Request for UiActionRequest {}

/// A UI button asked the game for an action this tick
#[derive(Clone, Debug, Reflect)]
pub struct UiActionMessage {
    /// A name the game registered
    pub action: StringId,
    /// What the player set the control to
    pub value: UiControlValue,
    /// A TextInput's text
    pub text: String,
    /// The UiList item index of the row the control is in, if it is in a list row
    pub item: Option<u32>,
    /// The name of that UiList's entity
    pub list: StringId,
}
impl Message for UiActionMessage {}

#[derive(Clone, Debug, Default, Resource)]
#[resource(key = NoOne)]
pub struct UiActionNames {
    names: Vec<StringId>,
}

impl UiActionNames {
    pub fn has(&self, name: StringId) -> bool {
        self.names.contains(&name)
    }
    pub fn iter(&self) -> impl Iterator<Item = StringId> {
        self.names.iter().copied()
    }
}

pub fn register_ui_types(world: &mut World) {
    world.register_request::<OpenScreenRequest>();
    world.register_request::<CloseScreenRequest>();
    world.register_request::<UiActionRequest>();
    world.register_message::<UiActionMessage>();
    world.set_resource(UiActionNames::default());
}

pub(crate) fn add_ui_action_name(world: &mut World, name: &str) -> Result<()> {
    if name.is_empty() || name.contains([' ', '\t', '\n']) {
        bail!("UI action name '{name}' is empty or has spaces (\"memo.close\")");
    }
    let Some(actions) = world.resource_mut::<UiActionNames>() else {
        bail!("the World has no UiActionNames (register_ui_types)");
    };
    let id = StringId::new(name);
    if !actions.has(id) {
        actions.names.push(id);
        actions.names.sort_by_key(|name| name.text());
    }
    Ok(())
}

fn relay_ui_actions(
    actions: Res<UiActionNames>,
    mut requests: Taker<UiActionRequest>,
    mut messages: MessageWriter<UiActionMessage>,
) {
    for UiActionRequest {
        action,
        value,
        text,
        item,
        list,
    } in requests.take()
    {
        if !actions.has(action) {
            let known: Vec<_> = actions.iter().map(StringId::text).collect();
            let problem = describe_unknown_name("UI action", action.text(), &known);
            warn!("UiActionRequest: {problem}");
        }
        messages.write(UiActionMessage {
            action,
            value,
            text,
            item,
            list,
        });
    }
}

pub fn add_ui_action_systems(systems: &mut Scheduler) {
    systems
        .add(SystemStage::Input, relay_ui_actions)
        .in_pause(WhilePaused::RunsInGamePause);
}
