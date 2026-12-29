//! What a game and its UI say to each other.

use std::marker::PhantomData;

use log::warn;
use plana_core::asset_path::UiScreenPath;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::names::describe_unknown_name;
use plana_core::string_id::StringId;
use plana_core::ui_control::{UiActionInfo, UiActionPart, UiControlValue, UiRowPlace, UiTextEdit};
pub use plana_derive::UiActions;
use plana_world::scheduler::Scheduler;
use plana_world::system::{Access, SystemStage, WhilePaused};
use plana_world::world::params::{MessageWriter, Messages, Res, SystemParam, Taker, WorldParts};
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
    /// The row of a UiList that the control is in, if it is in one
    pub row: Option<UiRowPlace>,
}
impl Request for UiActionRequest {}

/// A UI button asked the game for an action this tick
///
/// Systems read it as `Actions<BagAction>`.
#[derive(Clone, Debug, Reflect)]
pub struct UiActionMessage {
    /// A name the game registered
    action: StringId,
    /// What the player set the control to
    value: UiControlValue,
    /// A TextInput's text
    text: String,
    /// The row of a UiList that the control is in, if it is in one
    row: Option<UiRowPlace>,
}
impl UiActionMessage {
    pub fn name(&self) -> &'static str {
        self.action.text()
    }
}
impl Message for UiActionMessage {}

/// What the controls of a screen ask the game for, one enum for each thing that the player acts on.
///
/// ```
/// use plana_core::ui_control::{UiRowPlace, UiTextEdit};
/// use plana_gameplay::ui::UiActions;
///
/// #[derive(Clone, Debug, UiActions)]
/// enum BagAction {
///     /// "bag.sort" in a `.ui.json`, of any button
///     Sort,
///     /// "bag.select_item", of a button in a row of a UiList
///     SelectItem(UiRowPlace),
///     /// "bag.search", of a TextInput: with each key, with Enter and when the player leaves it
///     Search(String, UiTextEdit),
/// }
/// ```
pub trait UiActions: Sized + 'static {
    const ACTIONS: &'static [UiActionForm];
    /// `None` for an action of another enum.
    fn read(asked: &UiActionMessage) -> Option<Self>;
}

/// One variant of a `UiActions` enum.
pub struct UiActionForm {
    /// As a `.ui.json` has it
    pub name: &'static str,
    pub takes: &'static [UiActionPart],
    /// Its path in the code
    pub code: &'static str,
}

/// The row of a Dropdown that the player chose, from 0.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct UiOption(pub u32);

/// What an action can take from its control.
#[diagnostic::on_unimplemented(
    message = "an action cannot take a `{Self}` from its control",
    note = "it takes `bool` (Checkbox), `f32` (Slider), `UiOption` (Dropdown), `String` (TextInput or a drop), `UiTextEdit` (TextInput) or `UiRowPlace`"
)]
pub trait UiActionValue: Sized {
    const PART: UiActionPart;
    fn read(asked: &UiActionMessage) -> Option<Self>;
}
macro_rules! action_value {
    ($type:ty, $part:ident, |$asked:ident| $read:expr) => {
        impl UiActionValue for $type {
            const PART: UiActionPart = UiActionPart::$part;
            fn read($asked: &UiActionMessage) -> Option<Self> {
                $read
            }
        }
    };
}
action_value!(bool, Checked, |asked| match asked.value {
    UiControlValue::Checked(checked) => Some(checked),
    _ => None,
});
action_value!(f32, Slider, |asked| match asked.value {
    UiControlValue::Slider(value) => Some(value),
    _ => None,
});
action_value!(UiOption, Option, |asked| match asked.value {
    UiControlValue::Option(option) => Some(Self(option)),
    _ => None,
});
action_value!(String, Text, |asked| Some(asked.text.clone()));
action_value!(UiTextEdit, TextEdit, |asked| match asked.value {
    UiControlValue::TextEdit(edit) => Some(edit),
    _ => None,
});
action_value!(UiRowPlace, Row, |asked| asked.row);

/// What the player asked for on a screen this tick: `actions: Actions<BagAction>`.
pub struct Actions<'w, T> {
    asked: Messages<'w, UiActionMessage>,
    kind: PhantomData<T>,
}
impl<'w, T: UiActions> Actions<'w, T> {
    /// For a system that takes the whole world.
    pub fn of(world: &'w World) -> Self {
        Self {
            asked: world.messages().into(),
            kind: PhantomData,
        }
    }
    pub fn iter(&self) -> impl Iterator<Item = T> {
        self.asked.iter().filter_map(T::read)
    }
}
impl<K, T: UiActions> SystemParam<K> for Actions<'_, T> {
    type Item<'w> = Actions<'w, T>;
    fn declare(access: &mut Access) {
        <Messages<UiActionMessage> as SystemParam<K>>::declare(access);
    }
    fn take<'w>(parts: &mut WorldParts<'w>) -> Actions<'w, T> {
        Actions {
            asked: <Messages<UiActionMessage> as SystemParam<K>>::take(parts),
            kind: PhantomData,
        }
    }
}

#[derive(Clone, Debug, Default, Resource)]
#[resource(key = NoOne)]
pub struct UiActionNames {
    actions: Vec<UiActionInfo>,
}

impl UiActionNames {
    pub fn find(&self, name: StringId) -> Option<&UiActionInfo> {
        self.actions.iter().find(|action| action.name == name)
    }
    pub fn iter(&self) -> impl Iterator<Item = StringId> {
        self.actions.iter().map(|action| action.name)
    }
    pub fn infos(&self) -> impl Iterator<Item = UiActionInfo> {
        self.actions.iter().copied()
    }
}

pub fn register_ui_types(world: &mut World) {
    world.register_request::<OpenScreenRequest>();
    world.register_request::<CloseScreenRequest>();
    world.register_request::<UiActionRequest>();
    world.register_message::<UiActionMessage>();
    world.set_resource(UiActionNames::default());
}

/// After `register_ui_types`. Fails where an action has the name of a known one: a control would ask for both.
pub fn register_ui_actions<T: UiActions>(world: &mut World) -> Result<()> {
    let Some(names) = world.resource_mut::<UiActionNames>() else {
        bail!("the World has no UiActionNames (register_ui_types)");
    };
    for form in T::ACTIONS {
        let name = StringId::new(form.name);
        if let Some(known) = names.find(name) {
            bail!(
                "UI action '{name}' is both {} and {}: rename one enum",
                known.code,
                form.code
            );
        }
        names.actions.push(UiActionInfo {
            name,
            takes: Some(form.takes),
            code: form.code,
        });
    }
    names.actions.sort_by_key(|action| action.name.text());
    Ok(())
}

/// What the action takes and `asked` does not have. A screen is checked when it opens; a tool can ask for anything.
fn find_missing_part(action: &UiActionInfo, asked: &UiActionRequest) -> Option<UiActionPart> {
    let has = |part: &&UiActionPart| match part {
        UiActionPart::Checked => matches!(asked.value, UiControlValue::Checked(_)),
        UiActionPart::Slider => matches!(asked.value, UiControlValue::Slider(_)),
        UiActionPart::Option => matches!(asked.value, UiControlValue::Option(_)),
        UiActionPart::Text => true,
        UiActionPart::TextEdit => matches!(asked.value, UiControlValue::TextEdit(_)),
        UiActionPart::Row => asked.row.is_some(),
    };
    let takes = action.takes.unwrap_or_default();
    takes.iter().find(|part| !has(part)).copied()
}

fn relay_ui_actions(
    actions: Res<UiActionNames>,
    mut requests: Taker<UiActionRequest>,
    mut messages: MessageWriter<UiActionMessage>,
) {
    for asked in requests.take() {
        let known = actions.find(asked.action);
        if let Some(missing) = known.and_then(|known| find_missing_part(known, &asked)) {
            warn!(
                "UiActionRequest: '{}' takes a {missing:?}, which was not given",
                asked.action
            );
            continue;
        }
        let UiActionRequest {
            action,
            value,
            text,
            row,
        } = asked;
        if known.is_none() {
            let known: Vec<_> = actions.iter().map(StringId::text).collect();
            let problem = describe_unknown_name("UI action", action.text(), &known);
            warn!("UiActionRequest: {problem}");
        }
        messages.write(UiActionMessage {
            action,
            value,
            text,
            row,
        });
    }
}

pub fn add_ui_action_systems(systems: &mut Scheduler) {
    systems
        .add(SystemStage::Input, relay_ui_actions)
        .in_pause(WhilePaused::RunsInGamePause);
}
