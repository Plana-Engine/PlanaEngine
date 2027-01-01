//! Named actions and axes: which keys, sticks and triggers the player bound to them, and what they do this tick.

use std::collections::{BTreeMap, BTreeSet};
use std::sync::{Arc, LazyLock, Mutex};

use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::math::{Vec2, Vec3, WorldPosition};
use plana_core::reflect::{FieldFilter, FieldKind, FieldValue, enum_schema};
use plana_core::string_id::StringId;
use plana_core::{NamedEnum, Reflect, bail, json_object};

use plana_core::input::{GamepadAnalog, InputFrame, KeyCode};
pub use plana_derive::{InputActions, InputAxes};

/// Analog stick deadzones, trigger deadzone, and non-linear response curves
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct GamepadCurveParams {
    /// Radial analog stick inner deadzone [0..0.85]
    #[field(default = 0.14, range(0.0, 0.85))]
    pub radial_deadzone: f32,
    /// Per-axis cardinal snap deadzone [0..0.5]
    #[field(default = 0.04, range(0.0, 0.5))]
    pub axial_deadzone: f32,
    /// Analog L2/R2 trigger deadzone [0..0.85]
    #[field(default = 0.06, range(0.0, 0.85))]
    pub trigger_deadzone: f32,
    /// Movement/look stick power curve exponent (1.0 = linear)
    #[field(default = 1.60, range(0.25, 4.0))]
    pub stick_response_exponent: f32,
    /// Non-linear response curve exponent for signed 1D analog axes
    #[field(default = 1.85, range(0.25, 4.0))]
    pub axis_response_exponent: f32,
    /// Right-stick camera look speed multiplier
    #[field(default = 2.60, range(0.05, 20.0))]
    pub gamepad_look_sensitivity_scale: f32,
    /// Invert vertical camera look axis
    pub invert_look_y: bool,
}

/// The buttons that a game's code or content uses, one enum per game (`GameTypes::input_actions`).
pub trait InputActions: Copy + 'static {
    const ALL: &'static [Self];
    fn name(self) -> &'static str;
}

/// The axes and 2D axes that a game's code or content uses, one enum per game (`GameTypes::input_axes`).
pub trait InputAxes: Copy + 'static {
    const ALL: &'static [Self];
    fn name(self) -> &'static str;
}

/// What names a button: the enum in code, or the text that content holds.
pub trait InputActionName {
    fn id(self) -> StringId;
}
impl InputActionName for StringId {
    fn id(self) -> StringId {
        self
    }
}
impl<T: InputActions> InputActionName for T {
    fn id(self) -> StringId {
        StringId::new(self.name())
    }
}

/// What names an axis or 2D axis: the enum in code, or the text that content holds.
pub trait InputAxisName {
    fn id(self) -> StringId;
}
impl InputAxisName for StringId {
    fn id(self) -> StringId {
        self
    }
}
impl<T: InputAxes> InputAxisName for T {
    fn id(self) -> StringId {
        StringId::new(self.name())
    }
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct InputKeyList(pub Vec<KeyCode>);

impl<const COUNT: usize> From<[KeyCode; COUNT]> for InputKeyList {
    fn from(keys: [KeyCode; COUNT]) -> Self {
        Self(keys.to_vec())
    }
}

impl InputKeyList {
    fn any(&self, is: impl Fn(KeyCode) -> bool) -> bool {
        self.0.iter().any(|&key| is(key))
    }
}

impl FieldValue for InputKeyList {
    const KIND: FieldKind = FieldKind::Array;
    const ELEMENT_KIND: FieldKind = FieldKind::Enum;
    fn to_json(&self, _: FieldFilter) -> Json {
        Json::from(self.0.iter().map(|key| key.name()).collect::<Vec<_>>())
    }
    fn from_json(value: &Json, _: FieldFilter) -> Result<Self> {
        if !value.is_array() {
            bail!("expected an array of KeyCode names");
        }
        let read = |element: &Json| {
            element
                .as_str()
                .and_then(KeyCode::from_name)
                .ok_or_else(|| {
                    let name = element.to_compact_text();
                    Error::invalid(format!(
                        "unknown KeyCode {name} (e.g. KeyW, Space, MouseRight, GamepadSouth)"
                    ))
                })
        };
        value
            .elements()
            .iter()
            .map(read)
            .collect::<Result<_>>()
            .map(Self)
    }
    fn schema() -> Json {
        json_object! { "type": "array", "items": enum_schema::<KeyCode>() }
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum InputAxisSource {
    #[default]
    LeftTrigger,
    RightTrigger,
    LeftStickX,
    LeftStickY,
    RightStickX,
    RightStickY,
    MouseWheel,
}

/// A 1D axis: digital keys combined with analog channels; the largest magnitude wins
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct InputAxisBinding {
    /// Keys that add +1
    pub positive_keys: InputKeyList,
    /// Keys that add -1
    pub negative_keys: InputKeyList,
    /// Analog inputs read; MouseWheel gives the steps turned this tick, so widen the range for more than 1
    pub sources: Vec<InputAxisSource>,
    /// Shapes stick input with the signed-axis response exponent
    pub use_axis_response_exponent: bool,
    /// Lowest axis value (0 or less)
    #[field(default = -1.0, at_most = 0.0)]
    pub min_value: f32,
    /// Highest axis value (0 or more)
    #[field(default = 1.0, at_least = 0.0)]
    pub max_value: f32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum InputAxis2dSource {
    #[default]
    LeftStick,
    RightStick,
    MouseMove,
}

/// A 2D axis: four directions of keys combined with sticks and the mouse
///
/// Without MouseMove it is at most 1 long, x to the right and y up, and the source pushed furthest wins. With MouseMove
/// it is how many pixels the mouse moved, and a stick adds the pixels it stands for.
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct InputAxis2dBinding {
    pub up: InputKeyList,
    pub down: InputKeyList,
    pub left: InputKeyList,
    pub right: InputKeyList,
    pub sources: Vec<InputAxis2dSource>,
}

macro_rules! names {
    ($($(#[$note:meta])* $name:ident = $text:literal;)*) => {
        $($(#[$note])* pub static $name: LazyLock<StringId> = LazyLock::new(|| StringId::new($text));)*
    };
}
names! {
    DEFAULT_INPUT_CONTEXT = "Default";
    FREE_FLY_CAMERA_INPUT_CONTEXT = "FreeCamera";
    UI_INPUT_CONTEXT = "Ui";
}

/// The buttons that the engine reads to move through menus, in the context `Ui`.
#[derive(Clone, Copy, Debug, PartialEq, InputActions)]
pub enum UiInputAction {
    UiUp,
    UiDown,
    UiLeft,
    UiRight,
    UiConfirm,
    UiCancel,
    UiPreviousTab,
    UiNextTab,
}

/// The axes that the engine reads in the context `Ui`.
#[derive(Clone, Copy, Debug, PartialEq, InputAxes)]
pub enum UiInputAxis {
    UiScroll,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum InputMouseMode {
    #[default]
    FollowsCamera,
    Locked,
    Free,
}

/// The actions and axes of one input context
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct InputContextBindings {
    /// Locked hides the mouse and reads only its movement, Free shows it and gives the game a pointer, FollowsCamera
    /// locks it for first and third person cameras
    pub mouse_mode: InputMouseMode,
    /// Keys of each named action; [] = none
    #[field(keeps_unnamed_entries)]
    pub actions: BTreeMap<StringId, InputKeyList>,
    /// Each named 1D axis
    #[field(keeps_unnamed_entries)]
    pub axes: BTreeMap<StringId, InputAxisBinding>,
    /// Each named 2D axis, such as walking and looking around
    #[field(keeps_unnamed_entries)]
    pub axes_2d: BTreeMap<StringId, InputAxis2dBinding>,
}

/// Input contexts (named actions and axes bound to keys and gamepad channels) and gamepad shaping
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct InputBindingsParams {
    /// Every input context by name
    #[field(default = engine_input_contexts(), keeps_unnamed_entries)]
    pub contexts: BTreeMap<StringId, InputContextBindings>,
    /// Stick and trigger deadzones and curves
    pub gamepad: GamepadCurveParams,
}

impl InputAxis2dBinding {
    /// The four lists of keys by the name of their direction.
    pub fn directions(&self) -> [(&'static str, &InputKeyList); 4] {
        [
            ("up", &self.up),
            ("down", &self.down),
            ("left", &self.left),
            ("right", &self.right),
        ]
    }
    fn keys_mut(&mut self, direction: &str) -> Option<&mut InputKeyList> {
        match direction {
            "up" => Some(&mut self.up),
            "down" => Some(&mut self.down),
            "left" => Some(&mut self.left),
            "right" => Some(&mut self.right),
            _ => None,
        }
    }
    pub fn reads_mouse(&self) -> bool {
        self.sources.contains(&InputAxis2dSource::MouseMove)
    }
}

/// "move.up" is the direction `up` of the 2D axis `move`.
fn axis_and_direction(name: StringId) -> Option<(StringId, &'static str)> {
    let (axis, direction) = name.text().rsplit_once('.')?;
    Some((StringId::new(axis), direction))
}

impl InputContextBindings {
    /// The actions, and the directions of the 2D axes that have keys ("move.up").
    pub(crate) fn names_of_keys(&self) -> impl Iterator<Item = StringId> {
        let directions = self.axes_2d.iter().flat_map(|(axis, binding)| {
            let with_keys = binding.directions().into_iter();
            let with_keys = with_keys.filter(|(_, keys)| !keys.0.is_empty());
            with_keys.map(move |(direction, _)| StringId::new(&format!("{axis}.{direction}")))
        });
        self.actions.keys().copied().chain(directions)
    }
    pub fn keys(&self, name: StringId) -> Option<&InputKeyList> {
        self.actions.get(&name).or_else(|| {
            let (axis, wanted) = axis_and_direction(name)?;
            let mut directions = self.axes_2d.get(&axis)?.directions().into_iter();
            Some(directions.find(|(direction, _)| *direction == wanted)?.1)
        })
    }
    pub(crate) fn keys_mut(&mut self, name: StringId) -> Option<&mut InputKeyList> {
        self.actions.get_mut(&name).or_else(|| {
            let (axis, direction) = axis_and_direction(name)?;
            self.axes_2d.get_mut(&axis)?.keys_mut(direction)
        })
    }
}

fn engine_input_contexts() -> BTreeMap<StringId, InputContextBindings> {
    use KeyCode as K;
    let actions = |actions: &[(&str, &[KeyCode])]| {
        actions
            .iter()
            .map(|(name, keys)| (StringId::new(name), InputKeyList(keys.to_vec())))
            .collect()
    };
    let free_camera = InputContextBindings {
        axes_2d: BTreeMap::from([(
            StringId::new("fly_move"),
            InputAxis2dBinding {
                up: [K::KeyW].into(),
                down: [K::KeyS].into(),
                left: [K::KeyA].into(),
                right: [K::KeyD].into(),
                sources: vec![InputAxis2dSource::LeftStick],
            },
        )]),
        actions: actions(&[
            (
                "fly_fast",
                &[K::LeftShift, K::RightShift, K::GamepadRightShoulder],
            ),
            ("fly_look", &[K::MouseRight]),
            ("fly_up", &[K::KeyE]),
            ("fly_down", &[K::KeyQ]),
        ]),
        ..Default::default()
    };
    let ui = InputContextBindings {
        actions: actions(&[
            (
                UiInputAction::UiConfirm.name(),
                &[K::Enter, K::Space, K::GamepadSouth],
            ),
            (
                UiInputAction::UiCancel.name(),
                &[K::Backspace, K::Escape, K::GamepadEast, K::GamepadStart],
            ),
            (
                UiInputAction::UiUp.name(),
                &[K::Up, K::GamepadDpadUp, K::GamepadLeftStickUp],
            ),
            (
                UiInputAction::UiDown.name(),
                &[K::Down, K::GamepadDpadDown, K::GamepadLeftStickDown],
            ),
            (
                UiInputAction::UiLeft.name(),
                &[K::Left, K::GamepadDpadLeft, K::GamepadLeftStickLeft],
            ),
            (
                UiInputAction::UiRight.name(),
                &[K::Right, K::GamepadDpadRight, K::GamepadLeftStickRight],
            ),
            (
                UiInputAction::UiPreviousTab.name(),
                &[K::PageUp, K::GamepadLeftShoulder],
            ),
            (
                UiInputAction::UiNextTab.name(),
                &[K::PageDown, K::GamepadRightShoulder],
            ),
        ]),
        axes: BTreeMap::from([(
            UiInputAxis::UiScroll.id(),
            InputAxisBinding {
                sources: vec![InputAxisSource::RightStickY],
                ..Default::default()
            },
        )]),
        ..Default::default()
    };
    BTreeMap::from([
        (*DEFAULT_INPUT_CONTEXT, InputContextBindings::default()),
        (*FREE_FLY_CAMERA_INPUT_CONTEXT, free_camera),
        (*UI_INPUT_CONTEXT, ui),
    ])
}

fn longer(best: Vec2, offered: Vec2) -> Vec2 {
    if offered.length() > best.length() {
        offered
    } else {
        best
    }
}

/// A raw stick position without its dead zones, bent by the response curve.
pub fn shape_stick(raw: Vec2, radial_deadzone: f32, axial_deadzone: f32, exponent: f32) -> Vec2 {
    let axial = axial_deadzone.clamp(0.0, 0.50);
    let without_axial = |raw: f32| {
        let pushed = raw.abs().min(1.0);
        if pushed <= axial {
            0.0
        } else {
            ((pushed - axial) / (1.0 - axial)).copysign(raw)
        }
    };
    let stick = Vec2::new(without_axial(raw.x), without_axial(raw.y));
    let magnitude = stick.length();
    let radial = radial_deadzone.clamp(0.0, 0.85);
    if magnitude <= radial || magnitude <= 1e-6 {
        return Vec2::ZERO;
    }
    let rescaled = ((magnitude - radial) / (1.0 - radial)).clamp(0.0, 1.0);
    stick / magnitude * rescaled.powf(exponent.clamp(0.25, 4.0))
}

fn shape_trigger(raw: f32, deadzone: f32) -> f32 {
    let deadzone = deadzone.clamp(0.0, 0.85);
    ((raw.clamp(0.0, 1.0) - deadzone) / (1.0 - deadzone)).clamp(0.0, 1.0)
}

impl GamepadCurveParams {
    fn stick(&self, frame: &InputFrame, stick: fn(&GamepadAnalog) -> Vec2) -> Vec2 {
        frame.gamepad.as_ref().map_or(Vec2::ZERO, |gamepad| {
            shape_stick(
                stick(gamepad),
                self.radial_deadzone,
                self.axial_deadzone,
                self.stick_response_exponent,
            )
        })
    }
    fn trigger(&self, frame: &InputFrame, trigger: fn(&GamepadAnalog) -> f32) -> f32 {
        frame.gamepad.as_ref().map_or(0.0, |gamepad| {
            shape_trigger(trigger(gamepad), self.trigger_deadzone)
        })
    }
    fn axis_exponent(&self, axis: &InputAxisBinding) -> f32 {
        if axis.use_axis_response_exponent {
            self.axis_response_exponent
        } else {
            self.stick_response_exponent
        }
    }

    fn left_stick(&self, frame: &InputFrame) -> Vec2 {
        let pushed = self.stick(frame, |gamepad| gamepad.left_stick);
        longer(frame.injected_left_stick, pushed)
    }
    fn right_stick(&self, frame: &InputFrame) -> Vec2 {
        self.stick(frame, |gamepad| gamepad.right_stick)
    }

    fn axis_2d(&self, axis: &InputAxis2dBinding, frame: &InputFrame) -> Vec2 {
        if axis.reads_mouse() {
            self.mouse_move(axis, frame)
        } else {
            self.direction(axis, frame)
        }
    }

    fn keys_direction(axis: &InputAxis2dBinding, frame: &InputFrame) -> Vec2 {
        let held = |keys: &InputKeyList| f32::from(keys.any(|key| frame.is_key_down(key)));
        Vec2::new(
            held(&axis.right) - held(&axis.left),
            held(&axis.up) - held(&axis.down),
        )
    }

    fn direction(&self, axis: &InputAxis2dBinding, frame: &InputFrame) -> Vec2 {
        let mut furthest = Vec2::ZERO;
        for source in &axis.sources {
            let pushed = match source {
                InputAxis2dSource::LeftStick => self.left_stick(frame),
                InputAxis2dSource::RightStick => self.right_stick(frame),
                InputAxis2dSource::MouseMove => Vec2::ZERO,
            };
            furthest = longer(furthest, pushed);
        }
        let furthest = longer(furthest, Self::keys_direction(axis, frame));
        if furthest.length() > 1.0 {
            furthest.normalize()
        } else {
            furthest
        }
    }

    fn mouse_move(&self, axis: &InputAxis2dBinding, frame: &InputFrame) -> Vec2 {
        const REFERENCE_HZ: f32 = 60.0;
        const FULL_STICK_MOUSE_PIXELS_PER_REFERENCE_FRAME: f32 = 12.0;
        let reference_frames = if frame.delta_sec > 0.0 {
            frame.delta_sec * REFERENCE_HZ
        } else {
            1.0
        };
        let speed = self.gamepad_look_sensitivity_scale
            * FULL_STICK_MOUSE_PIXELS_PER_REFERENCE_FRAME
            * reference_frames;
        let mut moved = frame.look_delta;
        for source in &axis.sources {
            match source {
                InputAxis2dSource::LeftStick => moved += self.left_stick(frame) * speed,
                InputAxis2dSource::RightStick => moved += self.right_stick(frame) * speed,
                InputAxis2dSource::MouseMove => {}
            }
        }
        // The mouse counts down the screen, keys count up.
        let keys = Self::keys_direction(axis, frame);
        moved += Vec2::new(keys.x, -keys.y) * speed;
        if self.invert_look_y {
            moved.y = -moved.y;
        }
        moved
    }

    /// Every source of an axis competes and the one pushed furthest wins.
    fn axis(&self, axis: &InputAxisBinding, frame: &InputFrame) -> f32 {
        let stick = |read: fn(&GamepadAnalog) -> f32| {
            frame.gamepad.as_ref().map_or(0.0, |gamepad| {
                let raw = Vec2::new(read(gamepad), 0.0);
                shape_stick(
                    raw,
                    self.radial_deadzone,
                    self.axial_deadzone,
                    self.axis_exponent(axis),
                )
                .x
            })
        };
        let held = |keys: &InputKeyList| {
            if keys.any(|key| frame.is_key_down(key)) {
                1.0
            } else {
                0.0
            }
        };
        let mut value = 0.0_f32;
        let mut offer = |offered: f32| {
            let in_range = offered.clamp(axis.min_value, axis.max_value);
            if in_range.abs() > value.abs() {
                value = in_range;
            }
        };
        for source in &axis.sources {
            match source {
                InputAxisSource::LeftTrigger => {
                    offer(frame.injected_left_trigger);
                    offer(self.trigger(frame, |gamepad| gamepad.left_trigger));
                }
                InputAxisSource::RightTrigger => {
                    offer(frame.injected_right_trigger);
                    offer(self.trigger(frame, |gamepad| gamepad.right_trigger));
                }
                InputAxisSource::LeftStickX => {
                    offer(frame.injected_left_stick.x);
                    offer(stick(|gamepad| gamepad.left_stick.x));
                }
                InputAxisSource::LeftStickY => {
                    offer(frame.injected_left_stick.y);
                    offer(stick(|gamepad| gamepad.left_stick.y));
                }
                InputAxisSource::RightStickX => offer(stick(|gamepad| gamepad.right_stick.x)),
                InputAxisSource::RightStickY => offer(stick(|gamepad| gamepad.right_stick.y)),
                InputAxisSource::MouseWheel => offer(frame.scroll_delta),
            }
        }
        offer(held(&axis.positive_keys) - held(&axis.negative_keys));
        value
    }

    /// The raw stick position that the dead zones and the curve turn into `value`.
    fn raw_stick_for(&self, value: f32, axis: &InputAxisBinding) -> f32 {
        let past_radial = self.radial_deadzone
            + (1.0 - self.radial_deadzone)
                * value.abs().min(1.0).powf(1.0 / self.axis_exponent(axis));
        (self.axial_deadzone + (1.0 - self.axial_deadzone) * past_radial).copysign(value)
    }

    /// Whether `source` can give `value`; then `frame` does it.
    fn push_axis_source(
        &self,
        source: InputAxisSource,
        value: f32,
        axis: &InputAxisBinding,
        frame: &mut InputFrame,
    ) -> bool {
        let raw_stick = self.raw_stick_for(value, axis);
        let mut push_stick = |stick: fn(&mut GamepadAnalog) -> &mut f32| {
            *stick(frame.gamepad.get_or_insert_default()) = raw_stick;
        };
        match source {
            InputAxisSource::LeftTrigger | InputAxisSource::RightTrigger if value < 0.0 => {
                return false;
            }
            InputAxisSource::LeftTrigger => frame.injected_left_trigger = value,
            InputAxisSource::RightTrigger => frame.injected_right_trigger = value,
            InputAxisSource::LeftStickX => push_stick(|gamepad| &mut gamepad.left_stick.x),
            InputAxisSource::LeftStickY => push_stick(|gamepad| &mut gamepad.left_stick.y),
            InputAxisSource::RightStickX => push_stick(|gamepad| &mut gamepad.right_stick.x),
            InputAxisSource::RightStickY => push_stick(|gamepad| &mut gamepad.right_stick.y),
            InputAxisSource::MouseWheel => frame.scroll_delta = value,
        }
        true
    }
}

impl InputBindingsParams {
    /// Sorted by text.
    pub fn context_names(&self) -> Vec<StringId> {
        let mut names: Vec<_> = self.contexts.keys().copied().collect();
        names.sort_by_key(|name| name.text());
        names
    }

    /// All but the camera of the Editor: a game and its players cannot use the keys of that one.
    pub fn contexts_for_players(&self) -> impl Iterator<Item = (StringId, &InputContextBindings)> {
        let contexts = self.contexts.iter().map(|(name, context)| (*name, context));
        contexts.filter(|(name, _)| *name != *FREE_FLY_CAMERA_INPUT_CONTEXT)
    }

    fn context_or_default(&self, context: StringId) -> StringId {
        if self.contexts_for_players().any(|(name, _)| name == context) {
            context
        } else {
            *DEFAULT_INPUT_CONTEXT
        }
    }

    /// `first`, then the default one, then the others.
    fn contexts_in_lookup_order(
        &self,
        first: StringId,
    ) -> impl Iterator<Item = (StringId, &InputContextBindings)> {
        let mut contexts: Vec<_> = self.contexts_for_players().collect();
        contexts.sort_by_key(|(name, _)| {
            (*name != first, *name != *DEFAULT_INPUT_CONTEXT, name.text())
        });
        contexts.into_iter()
    }

    fn action_keys(&self, context: StringId, action: StringId) -> Option<&InputKeyList> {
        self.contexts.get(&context)?.actions.get(&action)
    }

    /// The context, or the first other one, that has keys of this name.
    pub(crate) fn find_context_of_keys(
        &self,
        context: StringId,
        name: StringId,
    ) -> Option<(StringId, &InputContextBindings)> {
        self.contexts_in_lookup_order(context)
            .find(|(_, context)| context.keys(name).is_some())
    }
    /// The keys of the action in the context, or in the first other context that has it.
    pub fn find_action_keys(&self, context: StringId, action: StringId) -> &[KeyCode] {
        self.find_context_of_keys(context, action)
            .and_then(|(_, context)| context.keys(action))
            .map_or(&[], |keys| &keys.0)
    }

    /// Fails with the names there are when no context has keys of this name.
    pub fn check_name_of_keys(&self, name: StringId) -> Result<()> {
        let mut contexts = self.contexts_for_players();
        if contexts.any(|(_, context)| context.keys(name).is_some()) {
            return Ok(());
        }
        Err(self.unknown("action", name, |context| context.names_of_keys().collect()))
    }

    /// Fails with the actions there are when no context has the action.
    pub fn check_action_name(&self, action: StringId) -> Result<()> {
        let known = self
            .contexts_for_players()
            .any(|(_, context)| context.actions.contains_key(&action));
        if known {
            Ok(())
        } else {
            Err(self.unknown("action", action, |context| {
                context.actions.keys().copied().collect()
            }))
        }
    }

    fn unknown(
        &self,
        what: &str,
        name: StringId,
        names: fn(&InputContextBindings) -> Vec<StringId>,
    ) -> Error {
        let named = |(context, bindings)| {
            names(bindings)
                .into_iter()
                .map(move |name| format!("{context}:{name}"))
        };
        let mut available: Vec<_> = self.contexts_for_players().flat_map(named).collect();
        available.sort();
        let message = format!(
            "unknown input {what} '{name}' (available: {})",
            available.join(", ")
        );
        Error::not_found(message)
    }

    pub fn is_action_down(&self, context: StringId, action: StringId, frame: &InputFrame) -> bool {
        self.action_keys(context, action)
            .is_some_and(|keys| keys.any(|key| frame.is_key_down(key)))
    }
    pub fn was_action_pressed(
        &self,
        context: StringId,
        action: StringId,
        frame: &InputFrame,
    ) -> bool {
        self.action_keys(context, action)
            .is_some_and(|keys| keys.any(|key| frame.was_key_pressed(key)))
    }
    pub fn consume_action_press(
        &self,
        context: StringId,
        action: StringId,
        frame: &mut InputFrame,
    ) {
        for &key in self
            .action_keys(context, action)
            .into_iter()
            .flat_map(|keys| &keys.0)
        {
            frame.consume_key_press(key);
        }
    }
    /// The actions of the context that were pressed in `frame`.
    pub fn pressed_actions(
        &self,
        context: StringId,
        frame: &InputFrame,
    ) -> impl Iterator<Item = StringId> {
        let context = self.contexts.get(&self.context_or_default(context));
        let actions = context.into_iter().flat_map(|context| &context.actions);
        actions
            .filter(|(_, keys)| keys.any(|key| frame.was_key_pressed(key)))
            .map(|(action, _)| *action)
    }
    /// 0 when the context has no such axis.
    pub fn axis(&self, context: StringId, axis: StringId, frame: &InputFrame) -> f32 {
        let binding = (self.contexts.get(&context)).and_then(|it| it.axes.get(&axis));
        binding.map_or(0.0, |binding| self.gamepad.axis(binding, frame))
    }
    /// Zero when the context has no such 2D axis.
    pub fn axis_2d(&self, context: StringId, axis: StringId, frame: &InputFrame) -> Vec2 {
        let binding = (self.contexts.get(&context)).and_then(|it| it.axes_2d.get(&axis));
        binding.map_or(Vec2::ZERO, |binding| self.gamepad.axis_2d(binding, frame))
    }

    /// Holds the first key of the action down in `frame` and returns the context that has it.
    pub fn press_action(
        &self,
        context: StringId,
        action: StringId,
        frame: &mut InputFrame,
    ) -> Result<StringId> {
        for (name, context) in self.contexts_in_lookup_order(context) {
            if let Some(&key) = context.actions.get(&action).and_then(|keys| keys.0.first()) {
                frame.keys.down.insert(key);
                return Ok(name);
            }
        }
        Err(self.unknown("action", action, |context| {
            context.actions.keys().copied().collect()
        }))
    }

    /// Moves in `frame` what gives the axis this value and returns the context that has it.
    pub fn push_axis(
        &self,
        context: StringId,
        axis_name: StringId,
        value: f32,
        frame: &mut InputFrame,
    ) -> Result<StringId> {
        if !value.is_finite() {
            bail!("axis '{axis_name}' value must be finite");
        }
        let found = self
            .contexts_in_lookup_order(context)
            .find_map(|(name, context)| Some((name, context.axes.get(&axis_name)?)));
        let Some((name, axis)) = found else {
            return Err(self.unknown("axis", axis_name, |context| {
                context.axes.keys().copied().collect()
            }));
        };
        let value = value.clamp(axis.min_value, axis.max_value);
        if value.abs() < 1e-6 {
            return Ok(name);
        }
        if axis
            .sources
            .iter()
            .any(|&source| self.gamepad.push_axis_source(source, value, axis, frame))
        {
            return Ok(name);
        }
        let keys = if value > 0.0 {
            &axis.positive_keys
        } else {
            &axis.negative_keys
        };
        let Some(&key) = keys.0.first() else {
            let message = format!(
                "axis '{axis_name}' in context '{name}' has no binding that can produce {value}"
            );
            return Err(Error::new(ErrorCode::Unsupported, message));
        };
        frame.keys.down.insert(key);
        Ok(name)
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct PointerState {
    pub pixels: Vec2,
    pub ray_origin: WorldPosition,
    pub ray_direction: Vec3,
    pub over_ui: bool,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ActionState {
    pub down: bool,
    pub pressed: bool,
    pub released: bool,
}

#[derive(Debug, Default)]
pub struct InputNameCatalog {
    pub actions: BTreeSet<StringId>,
    pub axes: BTreeSet<StringId>,
    pub axes_2d: BTreeSet<StringId>,
    /// Names that were asked for and are not in it.
    warned: Mutex<BTreeSet<StringId>>,
}

impl PartialEq for InputNameCatalog {
    fn eq(&self, other: &Self) -> bool {
        (&self.actions, &self.axes, &self.axes_2d) == (&other.actions, &other.axes, &other.axes_2d)
    }
}
impl InputNameCatalog {
    fn of(bindings: &InputBindingsParams) -> Self {
        Self {
            warned: Mutex::default(),
            actions: bindings
                .contexts_for_players()
                .flat_map(|(_, context)| context.actions.keys().copied())
                .collect(),
            axes: bindings
                .contexts_for_players()
                .flat_map(|(_, context)| context.axes.keys().copied())
                .collect(),
            axes_2d: bindings
                .contexts_for_players()
                .flat_map(|(_, context)| context.axes_2d.keys().copied())
                .collect(),
        }
    }
}

/// What one player's input means this tick: the only input that game code reads.
#[derive(Clone, Debug, PartialEq)]
pub struct ResolvedInputActions {
    pub active_context: StringId,
    pub ui_overlay_active: bool,
    /// False while the player is in another program or the window is minimized: a game that should wait pauses itself.
    pub window_focused: bool,

    pub actions: BTreeMap<StringId, ActionState>,
    pub axes: BTreeMap<StringId, f32>,
    pub axes_2d: BTreeMap<StringId, Vec2>,

    /// `None` while the mouse is locked or outside the game's view, and for every player but the first.
    pub pointer: Option<PointerState>,

    /// The names in all input contexts; `None` before the first input was read.
    pub known_names: Option<Arc<InputNameCatalog>>,
}

impl Default for ResolvedInputActions {
    fn default() -> Self {
        Self {
            active_context: *DEFAULT_INPUT_CONTEXT,
            ui_overlay_active: false,
            window_focused: true,
            actions: BTreeMap::new(),
            axes: BTreeMap::new(),
            axes_2d: BTreeMap::new(),
            pointer: None,
            known_names: None,
        }
    }
}

impl ResolvedInputActions {
    /// Whether any input context of the game defines the action; the reads below take a name none defines for a typo.
    pub fn has_action(&self, name: impl InputActionName) -> bool {
        let name = name.id();
        self.known_names
            .as_ref()
            .is_some_and(|names| names.actions.contains(&name))
    }
    /// A name can also come from content or a save, so a wrong one is a warning.
    fn check_known(
        &self,
        what: &str,
        name: StringId,
        names: fn(&InputNameCatalog) -> &BTreeSet<StringId>,
    ) {
        if let Some(known) = &self.known_names
            && !names(known).contains(&name)
            && known.warned.lock().unwrap().insert(name)
        {
            log::warn!(
                "input {what} '{name}' is not defined in any input context (a typo, a context that was never registered, or an axis of the other kind)"
            );
        }
    }
    fn action(&self, name: impl InputActionName) -> ActionState {
        let name = name.id();
        self.check_known("action", name, |names| &names.actions);
        self.actions.get(&name).copied().unwrap_or_default()
    }
    pub fn is_action_down(&self, name: impl InputActionName) -> bool {
        self.action(name).down
    }
    pub fn was_action_pressed(&self, name: impl InputActionName) -> bool {
        self.action(name).pressed
    }
    pub fn was_action_released(&self, name: impl InputActionName) -> bool {
        self.action(name).released
    }
    /// 0 when the active context has no such axis.
    pub fn axis(&self, name: impl InputAxisName) -> f32 {
        let name = name.id();
        self.check_known("1D axis", name, |names| &names.axes);
        self.axes.get(&name).copied().unwrap_or_default()
    }
    /// Zero when the active context has no such 2D axis.
    pub fn axis_2d(&self, name: impl InputAxisName) -> Vec2 {
        let name = name.id();
        self.check_known("2D axis", name, |names| &names.axes_2d);
        self.axes_2d.get(&name).copied().unwrap_or_default()
    }

    pub fn inspect(&self) -> Json {
        let names = |is: fn(&ActionState) -> bool| {
            let mut names: Vec<_> = self
                .actions
                .iter()
                .filter(|(_, state)| is(state))
                .map(|(name, _)| name.text())
                .collect();
            names.sort_unstable();
            names
        };
        let axes = self
            .axes
            .iter()
            .map(|(name, value)| (name.text().to_owned(), Json::from(*value)))
            .collect();
        let axes_2d = self.axes_2d.iter();
        let axes_2d = axes_2d
            .map(|(name, value)| (name.text().to_owned(), value.to_json(FieldFilter::All)))
            .collect();
        let pointer = self.pointer.map_or(Json::Null, |pointer| {
            json_object! {
                "pixels": pointer.pixels.to_json(FieldFilter::All),
                "ray_origin": pointer.ray_origin.to_json(FieldFilter::All),
                "ray_direction": pointer.ray_direction.to_json(FieldFilter::All),
                "over_ui": pointer.over_ui,
            }
        });
        json_object! {
            "active_context": self.active_context.text(),
            "ui_overlay_active": self.ui_overlay_active,
            "window_focused": self.window_focused,
            "actions_down": names(|state| state.down),
            "actions_pressed": names(|state| state.pressed),
            "actions_released": names(|state| state.released),
            "axes": Json::Object(axes),
            "axes_2d": Json::Object(axes_2d),
            "pointer": pointer,
        }
    }
}

/// Turns the frames of one player into actions.
#[derive(Default)]
pub struct InputActionMap {
    /// With the revision of the bindings it was made from.
    known_names: Option<(u64, Arc<InputNameCatalog>)>,
    reported_missing_context: StringId,
}

impl InputActionMap {
    /// `revision` changes with every change of the bindings.
    pub fn resolve(
        &mut self,
        bindings: &InputBindingsParams,
        revision: u64,
        context: StringId,
        frame: &InputFrame,
        pointer: Option<PointerState>,
    ) -> ResolvedInputActions {
        let known = self
            .known_names
            .take()
            .filter(|(made_from, _)| *made_from == revision);
        let (_, names) = self
            .known_names
            .insert(known.unwrap_or_else(|| (revision, Arc::new(InputNameCatalog::of(bindings)))));
        let mut resolved = ResolvedInputActions {
            active_context: bindings.context_or_default(context),
            ui_overlay_active: context == *UI_INPUT_CONTEXT,
            window_focused: frame.window_focused,
            pointer,
            known_names: Some(names.clone()),
            ..Default::default()
        };
        if resolved.active_context != context && self.reported_missing_context != context {
            self.reported_missing_context = context;
            log::warn!(
                "input_bindings has no input context '{context}' for players, so its player's input is read in '{}'",
                resolved.active_context
            );
        }
        if let Some(context) = bindings.contexts.get(&resolved.active_context) {
            let curve = &bindings.gamepad;
            let axes_2d = context.axes_2d.iter();
            let axes_2d = axes_2d.map(|(name, axis)| (*name, curve.axis_2d(axis, frame)));
            resolved.axes_2d.extend(axes_2d);
            resolved
                .actions
                .extend(context.actions.iter().map(|(name, keys)| {
                    let down = keys.any(|key| frame.is_key_down(key));
                    let pressed = keys.any(|key| frame.was_key_pressed(key));
                    // An action with several keys is released with the last of them.
                    let released = keys.any(|key| frame.was_key_released(key)) && !down;
                    (
                        *name,
                        ActionState {
                            down,
                            pressed,
                            released,
                        },
                    )
                }));
            resolved.axes.extend(
                context
                    .axes
                    .iter()
                    .map(|(name, axis)| (*name, curve.axis(axis, frame))),
            );
        }
        resolved
    }
}
