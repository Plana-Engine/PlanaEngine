//! The components of a UI node.

use plana_core::angle::{Degrees, Radians};
use plana_core::math::{Vec2, Vec4, WorldPosition};
use plana_core::string_id::StringId;
use plana_core::ui_draw::{self, UiQuad};
use plana_world::components::Visibility;
use plana_world::entity::EntityRef;
use plana_world::{Component, NamedEnum, Reflect};

use crate::UiKey;
use crate::binding::{UiBindSource, UiBinding};
use crate::values::{UiLength, UiTextArgs};

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct UiEdges {
    #[field(default = UiLength::Px(0.0))]
    pub left: UiLength,
    #[field(default = UiLength::Px(0.0))]
    pub right: UiLength,
    #[field(default = UiLength::Px(0.0))]
    pub top: UiLength,
    #[field(default = UiLength::Px(0.0))]
    pub bottom: UiLength,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum UiDisplay {
    #[default]
    Flex,
    None,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum UiPositionType {
    #[default]
    Relative,
    Absolute,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum UiFlexDirection {
    #[default]
    Row,
    Column,
    RowReverse,
    ColumnReverse,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum UiOverflow {
    #[default]
    Visible,
    Clip,
    Scroll,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum UiFlexWrap {
    #[default]
    NoWrap,
    Wrap,
    WrapReverse,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum UiAlignItems {
    #[default]
    Stretch,
    FlexStart,
    FlexEnd,
    Center,
    Baseline,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum UiAlignSelf {
    #[default]
    Auto,
    Stretch,
    FlexStart,
    FlexEnd,
    Center,
    Baseline,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum UiAlignContent {
    #[default]
    FlexStart,
    FlexEnd,
    Center,
    Stretch,
    SpaceBetween,
    SpaceAround,
    SpaceEvenly,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum UiJustifyContent {
    #[default]
    FlexStart,
    FlexEnd,
    Center,
    SpaceBetween,
    SpaceAround,
    SpaceEvenly,
}

/// A UI box laid out by flexbox inside its parent or the safe area
#[derive(Clone, Copy, Debug, PartialEq, Reflect, Component)]
pub struct Node {
    /// None removes it and children; Visibility Hidden keeps their space
    pub display: UiDisplay,
    /// Relative or Absolute
    pub position_type: UiPositionType,
    /// Offset from the left edge
    pub left: UiLength,
    /// Offset from the right edge
    pub right: UiLength,
    /// Offset from the top edge
    pub top: UiLength,
    /// Offset from the bottom edge
    pub bottom: UiLength,
    pub width: UiLength,
    pub height: UiLength,
    pub min_width: UiLength,
    pub min_height: UiLength,
    pub max_width: UiLength,
    pub max_height: UiLength,
    pub flex_direction: UiFlexDirection,
    pub flex_wrap: UiFlexWrap,
    /// Share of the parent's spare main-axis space
    #[field(at_least = 0.0)]
    pub flex_grow_factor: f32,
    /// Share of the parent's main-axis overflow it gives up
    #[field(default = 1.0, at_least = 0.0)]
    pub flex_shrink_factor: f32,
    pub flex_basis: UiLength,
    pub align_items: UiAlignItems,
    pub align_self: UiAlignSelf,
    pub align_content: UiAlignContent,
    pub justify_content: UiJustifyContent,
    #[field(flatten)]
    pub margin: UiEdges,
    #[field(flatten)]
    pub padding: UiEdges,
    #[field(at_least = 0.0)]
    pub border_pixels: f32,
    #[field(default = UiLength::Px(0.0))]
    pub row_gap: UiLength,
    #[field(default = UiLength::Px(0.0))]
    pub column_gap: UiLength,
    /// Corner radii: top-left, top-right, bottom-right, bottom-left
    #[field(at_least = 0.0)]
    pub border_radius_pixels: Vec4,
    pub overflow_x: UiOverflow,
    pub overflow_y: UiOverflow,
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct NodeArea {
    pub min_pixels: Vec2,
    pub size_pixels: Vec2,
}

impl NodeArea {
    pub fn max_pixels(&self) -> Vec2 {
        self.min_pixels + self.size_pixels
    }
    pub fn contains(&self, pixels: Vec2) -> bool {
        let is_inside = |place, start, end| (start..end).contains(&place);
        let (min, max) = (self.min_pixels, self.max_pixels());
        is_inside(pixels.x, min.x, max.x) && is_inside(pixels.y, min.y, max.y)
    }
    pub fn overlaps(&self, other: &Self) -> bool {
        let (max, other_max) = (self.max_pixels(), other.max_pixels());
        self.min_pixels.cmplt(other_max).all() && other.min_pixels.cmplt(max).all()
    }
    /// The upright box around the area once it is moved.
    pub(crate) fn moved_by(&self, transform: &ui_draw::UiTransform) -> Self {
        let (min, max) = (self.min_pixels, self.max_pixels());
        let corners = [min, Vec2::new(max.x, min.y), max, Vec2::new(min.x, max.y)];
        let [first, others @ ..] = corners.map(|corner| transform.apply(corner));
        let min = others.into_iter().fold(first, Vec2::min);
        let max = others.into_iter().fold(first, Vec2::max);
        Self {
            min_pixels: min,
            size_pixels: max - min,
        }
    }
    /// `sides` are left, top, right, bottom.
    fn without(self, sides: Vec4) -> Self {
        let near = Vec2::new(sides.x, sides.y);
        let far = Vec2::new(sides.z, sides.w);
        Self {
            min_pixels: self.min_pixels + near,
            size_pixels: (self.size_pixels - near - far).max(Vec2::ZERO),
        }
    }
}

/// Where layout put a Node, and from draw_center_pixels on where it is drawn after its own and its parents' moves, in
/// display pixels
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = UiKey, runtime_of = Node)]
pub struct NodeRuntime {
    /// Top-left corner
    pub position_pixels: Vec2,
    pub size_pixels: Vec2,
    pub border_pixels: f32,
    /// Left, top, right, bottom
    pub padding_pixels: Vec4,
    /// Top-left, top-right, bottom-right, bottom-left
    pub border_radius_pixels: Vec4,
    /// Drawn: displayed and visible up the parent chain
    #[field(default = true)]
    pub shown: bool,
    /// Extent of the children
    pub content_size_pixels: Vec2,
    /// Applied scroll
    pub scroll_offset_pixels: Vec2,
    /// Center after its UiTransform
    pub draw_center_pixels: Vec2,
    #[field(default = Vec2::splat(1.0))]
    pub draw_scale: Vec2,
    pub draw_rotation: Radians,
    #[field(default = 1.0)]
    pub draw_opacity: f32,
    /// Top-left of what its parents let show
    pub clip_min_pixels: Vec2,
    /// Bottom-right of what its parents let show
    pub clip_max_pixels: Vec2,
    /// Draw order, 0 first
    pub stack_index: u32,
}

impl Node {
    pub(crate) fn scrolls_down(&self) -> bool {
        self.overflow_y == UiOverflow::Scroll
    }
}

impl NodeRuntime {
    fn whole(&self) -> NodeArea {
        NodeArea {
            min_pixels: self.position_pixels,
            size_pixels: self.size_pixels,
        }
    }
    /// From where layout put the node to where it is drawn.
    pub fn draw_transform(&self) -> ui_draw::UiTransform {
        ui_draw::UiTransform {
            pivot: self.position_pixels + self.size_pixels * 0.5,
            pivot_position: self.draw_center_pixels,
            scale: self.draw_scale,
            rotation: self.draw_rotation,
        }
    }
    /// The upright box around the node as it is drawn.
    pub fn drawn_area(&self) -> NodeArea {
        self.whole().moved_by(&self.draw_transform())
    }
    /// What its parents let show.
    pub fn clip_area(&self) -> NodeArea {
        NodeArea {
            min_pixels: self.clip_min_pixels,
            size_pixels: self.clip_max_pixels - self.clip_min_pixels,
        }
    }
    /// Whether a point of the display is on the drawn node, where its parents let it show.
    pub fn is_under(&self, pixels: Vec2) -> bool {
        self.is_visible()
            && self.clip_area().contains(pixels)
            && self
                .whole()
                .contains(self.draw_transform().apply_inverse(pixels))
    }
    pub fn is_visible(&self) -> bool {
        self.shown && self.draw_opacity > 0.0
    }
    /// Where children show: the node without its border.
    pub fn inside_border(&self) -> NodeArea {
        self.whole().without(Vec4::splat(self.border_pixels))
    }
    /// Where the node's own content goes: without its border and padding.
    pub fn inside_padding(&self) -> NodeArea {
        self.inside_border().without(self.padding_pixels)
    }
    /// How far the content can scroll.
    pub fn scroll_reach_pixels(&self) -> Vec2 {
        (self.content_size_pixels - self.inside_border().size_pixels).max(Vec2::ZERO)
    }
}

/// Fill and border color of a Node, from a panel style
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct Panel {
    /// Panel style name (ui style files); a Button's style names its panels instead
    pub style: StringId,
}

/// How far a scrolling Node moved its children
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct ScrollPosition {
    /// Right and down, in reference pixels
    pub offset_pixels: Vec2,
    /// scroll_bar_styles name of the bar drawn while the content is taller than the box, its width kept free on the
    /// right; empty = none
    pub bar: Option<StringId>,
}

/// An image stretched over the Node's box
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct ImageNode {
    /// An .svg, drawn at the size it is shown at, or the key of a cooked texture
    pub image: String,
    /// Palette color (ui style files) the image is multiplied with; empty = as it is
    pub color: Option<StringId>,
}

/// The key image of an input action for the device in use
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(ImageNode))]
pub struct InputPrompt {
    /// Input action name from input_bindings, or a direction of a 2D axis ("move.up")
    pub action: StringId,
}

/// A video played over the Node's box while it is drawn
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct VideoNode {
    /// Cooked video key
    pub video: String,
    /// Start over at the end
    pub r#loop: bool,
    /// A UI action the game registered, asked for once when a video that does not loop ends
    pub finished_action: Option<StringId>,
}

/// Moves, scales and turns a Node after layout
#[derive(Clone, Copy, Debug, PartialEq, Reflect, Component)]
#[component(requires(Node))]
pub struct UiTransform {
    /// Reference pixels, right and down
    pub translation_pixels: Vec2,
    #[field(default = Vec2::splat(1.0))]
    pub scale: Vec2,
    /// Clockwise
    pub rotation: Degrees,
}

/// Shows a clock-like slice of a Node's own panel color, border and image
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct UiRadialFill {
    /// 0 nothing, 1 the whole circle
    #[field(default = 1.0, range(0.0, 1.0))]
    pub fraction: f32,
    /// Where it begins, clockwise from the top
    pub start: Degrees,
}

/// Places a Node over a point of the game world
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct UiWorldAnchor {
    /// World point, meters
    pub position: WorldPosition,
    /// Hidden farther from the camera; 0: no limit
    #[field(at_least = 0.0)]
    pub max_distance_m: f32,
}

/// How opaque a Node and its children draw
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct UiOpacity {
    /// 0 invisible, 1 opaque
    #[field(default = 1.0, range(0.0, 1.0))]
    pub value: f32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum UiEasing {
    #[default]
    Linear,
    EaseIn,
    EaseOut,
    EaseInOut,
}

/// Eases transform, opacity and style color changes
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct UiTransition {
    /// UI clock seconds
    #[field(default = 0.2, range(0.001, 60.0))]
    pub duration_sec: f32,
    #[field(default = UiEasing::EaseOut)]
    pub easing: UiEasing,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct UiTransitionValues {
    pub translation_pixels: Vec2,
    pub scale: Vec2,
    pub rotation: Degrees,
    pub opacity: f32,
    pub fill_color: Vec4,
    pub fill_end_color: Vec4,
    pub border_color: Vec4,
    pub text_color: Vec4,
}
impl Default for UiTransitionValues {
    fn default() -> Self {
        Self {
            translation_pixels: Vec2::ZERO,
            scale: Vec2::splat(1.0),
            rotation: Degrees::default(),
            opacity: 1.0,
            fill_color: Vec4::ZERO,
            fill_end_color: Vec4::ZERO,
            border_color: Vec4::ZERO,
            text_color: Vec4::ZERO,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct UiTransitionRun {
    pub from: UiTransitionValues,
    pub to: UiTransitionValues,
    pub shown: UiTransitionValues,
    pub start_sec: f64,
}

/// Where a UiTransition is
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = UiKey, runtime_of = UiTransition)]
pub struct UiTransitionRuntime {
    /// From the first frame that the node shows.
    #[field(skip)]
    pub run: Option<UiTransitionRun>,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct UiAnimationKey {
    #[field(at_least = 0.0)]
    pub time_sec: f32,
    pub translation_pixels: Vec2,
    #[field(default = Vec2::splat(1.0))]
    pub scale: Vec2,
    pub rotation: Degrees,
    #[field(default = 1.0, range(0.0, 1.0))]
    pub opacity: f32,
    pub fill_color: Option<Vec4>,
    pub border_color: Option<Vec4>,
    pub text_color: Option<Vec4>,
    /// How it moves from this key to the next.
    pub easing: UiEasing,
}

/// Keyframes that move, scale, turn and fade a Node on the UI clock
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct UiAnimation {
    /// In time order
    pub keys: Vec<UiAnimationKey>,
    /// Start over after the last key; otherwise hold it
    pub r#loop: bool,
    /// Off holds the last key until replay_trigger changes
    #[field(default = true)]
    pub autoplay: bool,
    /// Plays the keys again whenever this changes
    pub replay_trigger: u32,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct UiAnimationPose {
    pub translation_pixels: Vec2,
    pub scale: Vec2,
    pub rotation: Degrees,
    pub opacity: f32,
    pub fill_color: Option<Vec4>,
    pub border_color: Option<Vec4>,
    pub text_color: Option<Vec4>,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct UiAnimationRun {
    /// `None` shows the last key.
    pub start_sec: Option<f64>,
    pub replay_trigger: u32,
    pub pose: UiAnimationPose,
}

/// Where a UiAnimation is
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = UiKey, runtime_of = UiAnimation)]
pub struct UiAnimationRuntime {
    /// From the first frame that the node shows.
    #[field(skip)]
    pub run: Option<UiAnimationRun>,
}

/// Draw order among siblings: higher draws on top
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct ZIndex {
    pub value: i32,
}

/// Draws over the rest of its screen, unclipped
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct GlobalZIndex {
    pub value: i32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum UiInteraction {
    #[default]
    None,
    Hovered,
    Pressed,
}

/// A Node players press: click, or confirm while focused
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct Button {
    /// A button style name
    pub style: StringId,
    /// Shown disabled; asks nothing
    pub disabled: bool,
}

/// Where the pointer, or the focus of a gamepad, is on a Button
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = UiKey, runtime_of = Button)]
pub struct InteractionRuntime {
    pub value: UiInteraction,
    /// How long it has rested there, the pointer also on a disabled one; 0 while it is held.
    pub pointed_sec: f32,
}

/// The game action a Button asks for when pressed
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Button))]
pub struct UiAction {
    /// A name the game registered
    pub name: StringId,
}

/// Presses its Button by an input action too, wherever the focus is
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Button))]
pub struct ButtonShortcut {
    /// Input action name from input_bindings; an InputPrompt with the same name shows its key
    pub action: StringId,
}

/// A Button that waits for a key when pressed and gives it to an input action; an InputPrompt with the same name shows
/// the key. Escape and the gamepad's Start end the wait
#[derive(Clone, Debug, Reflect, Component)]
#[component(
    requires(Button),
    conflicts_with(UiAction, Checkbox, Slider, Dropdown, Menu, TabButton)
)]
pub struct KeyButton {
    /// Input action name from input_bindings, or a direction of a 2D axis ("move.up")
    pub action: StringId,
}

/// A child of a KeyButton that is there only while it waits for a key ("Press a key")
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct KeyWaitHint {}

/// A Button that is on or off
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Button), conflicts_with(Slider, Dropdown))]
pub struct Checkbox {
    /// Bind it to the game's value
    pub checked: bool,
    /// A checkbox style name
    pub style: StringId,
}

/// A Button that holds a number from min to max
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Button), conflicts_with(Dropdown))]
pub struct Slider {
    pub min: f32,
    /// Above min
    #[field(default = 1.0)]
    pub max: f32,
    /// 0: any value
    #[field(at_least = 0.0)]
    pub step: f32,
    /// Bind it to the game's value
    pub value: f32,
    /// A drag goes on past both ends: bind value to the middle and use how far the action's number is from it
    pub endless: bool,
    /// A slider style name
    pub style: StringId,
}

impl Slider {
    pub fn clamp(&self, asked: f32) -> f32 {
        if self.max <= self.min || !asked.is_finite() {
            return self.min;
        }
        if self.endless {
            return asked;
        }
        let clamped = asked.clamp(self.min, self.max);
        if self.step > 0.0 {
            let steps = ((clamped - self.min) / self.step).round();
            return (self.min + steps * self.step).min(self.max);
        }
        clamped
    }
    pub fn fraction(&self) -> f32 {
        if self.max > self.min {
            ((self.value - self.min) / (self.max - self.min)).clamp(0.0, 1.0)
        } else {
            0.0
        }
    }
}

/// A Button that opens a list of choices
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Button))]
pub struct Dropdown {
    /// The chosen option's index
    pub selected: u32,
}

/// Whether a Dropdown's list is open
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = UiKey, runtime_of = Dropdown)]
pub struct DropdownRuntime {
    pub open: bool,
}

/// The list its parent Dropdown or Menu opens
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node, GlobalZIndex))]
pub struct Popup {}

/// A Button that opens a list of Buttons, each with its own action
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Button), conflicts_with(Checkbox, Slider, Dropdown))]
pub struct Menu {
    /// Opens at the pointer on a right click on a list row under its parent Node
    pub at_pointer: bool,
}

/// Whether a Menu's list is open
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = UiKey, runtime_of = Menu)]
pub struct MenuRuntime {
    pub open: bool,
}

/// Shown while the pointer rests on its parent Button, moved to stay inside the display
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node, GlobalZIndex))]
pub struct Tooltip {
    /// How long the pointer rests there first
    #[field(default = 0.4, at_least = 0.0)]
    pub delay_sec: f32,
}

/// Shows one of its TabPage children
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct Tabs {
    /// The shown TabPage's name
    pub selected: StringId,
}

/// A page of its parent Tabs, shown while selected
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct TabPage {
    pub name: StringId,
}

/// A Button that selects a page of the Tabs it is in
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Button), conflicts_with(Checkbox, Slider, Dropdown, Menu))]
pub struct TabButton {
    /// A TabPage name of those Tabs
    pub page: StringId,
}

/// A Button dragged to resize a sibling Node
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Button), conflicts_with(Checkbox, Slider, Dropdown, Menu))]
pub struct Splitter {
    /// Sibling Node it resizes (its name in .ui.json, or UUID)
    pub target: EntityRef,
    /// Smallest size of the target, reference pixels
    #[field(default = 64.0, at_least = 0.0)]
    pub min_pixels: f32,
}

/// A Splitter's drag in progress
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = UiKey, runtime_of = Splitter)]
pub struct SplitterRuntime {
    pub dragging: bool,
    pub start_pointer_pixels: f32,
    pub start_size_reference_pixels: f32,
    pub largest_reference_pixels: f32,
    #[field(default = 1.0)]
    pub direction: f32,
}

/// A Node filled with a texture its program names
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct TextureNode {
    /// Name the program sets with UiWorld::set_texture
    pub texture: StringId,
}

/// A Node that shows shapes its program draws, such as a graph
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct DrawingNode {
    /// Name the program sets with UiWorld::set_drawing
    pub drawing: StringId,
}

/// A Button dragged onto a DropTarget
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Button))]
pub struct DragSource {
    /// Text the drop target's action gets
    pub payload: String,
}

/// A Node that takes a DragSource's drop
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct DropTarget {
    /// A name the game registered; gets the payload as text
    pub action: StringId,
}

/// A Button a person types text into
#[derive(Clone, Debug, Reflect, Component)]
#[component(
    requires(Button, ScrollPosition),
    conflicts_with(Checkbox, Slider, Dropdown)
)]
pub struct TextInput {
    /// What was typed; bind it to the game's value (not written while the field is being edited)
    pub text: String,
    /// Most characters text takes
    #[field(default = 256)]
    pub max_characters: u32,
    /// A text input style name (caret and selection)
    pub style: StringId,
    /// Cancel (Escape) also empties it, as a search field does
    pub clear_on_cancel: bool,
    /// The first click selects all of the text, so typing replaces it, as in a number field
    pub select_on_click: bool,
    /// Submitting (Enter) empties it and typing goes on, as in a chat
    pub clear_on_submit: bool,
    /// Shift+Enter starts a new line; its Text child wraps when its TextLayout does
    pub multi_line: bool,
    /// Its text can be selected and copied, but not changed
    pub read_only: bool,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct TextInputState {
    pub text: String,
    pub caret_byte: u32,
    pub anchor_byte: u32,
}

/// The click that placed the caret.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct TextInputPress {
    pub at_sec: f64,
    pub pointer_pixels: Vec2,
    /// The pointer has moved since, so it selects. Before, what the click selected stays selected.
    pub selects: bool,
}

/// A TextInput's editing state
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = UiKey, runtime_of = TextInput)]
pub struct TextInputRuntime {
    pub editing: bool,
    /// Caret, a byte offset into text
    pub caret_byte: u32,
    /// Other end of the selection, a byte offset into text
    pub anchor_byte: u32,
    /// The IME's unfinished text at the caret
    pub composition: String,
    /// The text was changed since editing began
    pub typed: bool,
    /// Editing began with a click, so ending it gives up the focus
    pub by_pointer: bool,
    /// UI clock time of the last edit, which restarts the caret's blink
    pub caret_moved_sec: f64,
    #[field(skip)]
    pub press: Option<TextInputPress>,
    /// What the field held before each edit since editing began, and what an undo took back.
    #[field(skip)]
    pub undo_states: Vec<TextInputState>,
    #[field(skip)]
    pub redo_states: Vec<TextInputState>,
    /// Letters typed one after another undo together.
    #[field(skip)]
    pub in_typing_run: bool,
    /// Where the field scrolled to its caret last, so that it does so again only once the caret moves.
    #[field(skip)]
    pub followed_caret: Option<FollowedCaret>,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct FollowedCaret {
    pub moved_sec: f64,
    pub stop: UiCaretStop,
    pub room_pixels: Vec2,
}

/// Text from the string table shown in a Node
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct Text {
    /// String table key, such as hud.ammo; empty = no text
    pub key: Option<StringId>,
    /// Values of the string's {name} places
    pub args: UiTextArgs,
    /// Text style name (ui style files)
    pub style: Option<StringId>,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum UiJustifyText {
    #[default]
    Left,
    Center,
    Right,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum UiLineBreak {
    #[default]
    WordOrCharacter,
    AnyCharacter,
    NoWrap,
}

/// How a Text's lines break and align
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Text))]
pub struct TextLayout {
    pub justify: UiJustifyText,
    pub line_break: UiLineBreak,
    /// How much of the text is drawn from its start, 0 to 1; the lines keep their place
    #[field(default = 1.0)]
    pub visible_ratio: f32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct UiCaretStop {
    pub byte: u32,
    pub x_pixels: f32,
    pub line: u32,
}

/// A Text after the string table and layout
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = UiKey, runtime_of = Text)]
pub struct TextRuntime {
    /// The Text's own style, or the look of the Button around it.
    pub style: Option<StringId>,
    /// What the Text reads now
    pub string: String,
    /// Extent of the laid-out text
    pub size_pixels: Vec2,
    pub line_count: u32,
    #[field(skip)]
    pub line_height_pixels: f32,
    #[field(skip)]
    pub glyphs: Vec<UiQuad>,
    #[field(skip)]
    pub caret_stops: Vec<UiCaretStop>,
}

/// Copies ViewModel fields into this entity's UI fields
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct UiBind {
    /// {to, from} pairs
    pub bindings: Vec<UiBinding>,
}

/// One copy of a template as children for each item of a game array; when it scrolls and its rows are all of one height,
/// the engine makes only those in view
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Node))]
pub struct UiList {
    /// Array field of a ViewModel, such as BagViewModel.items; in a row's own template a field of its item, such as
    /// item.options
    pub from: UiBindSource,
    /// Item .ui.json file
    pub template: String,
    /// Other item files an item object picks by naming one in its "template" field (an editor's bool and number rows);
    /// other items use template
    pub item_templates: Vec<String>,
}

/// A UiList of tree items that expand and collapse
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(UiList))]
pub struct UiTree {
    /// Indent per depth level, reference pixels
    #[field(default = 24.0)]
    pub indent_pixels: f32,
}

/// Which items of a UiTree are expanded
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = UiKey, runtime_of = UiTree)]
pub struct UiTreeRuntime {
    /// The rows' keys of the expanded items, sorted
    pub expanded: Vec<String>,
}

/// The Checkbox that expands its tree row's item
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Checkbox, Visibility))]
pub struct TreeToggle {}

#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct UiListRow {
    #[field(skip)]
    pub entity: EntityRef,
    /// The array item it shows
    pub item: u32,
    /// The file it copies: 0 for template, n for item_templates[n - 1]
    pub template: u32,
    /// What it is kept by: its item's key, or the item's index
    pub key: String,
}

/// The rows a UiList made
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = UiKey, runtime_of = UiList)]
pub struct UiListRuntime {
    /// Of all items, or of those in view and in use
    pub rows: Vec<UiListRow>,
    /// Rows the list has: every array item, for a UiTree those whose ancestors are expanded
    pub shown_item_count: u32,
    /// To say it only once
    #[field(skip)]
    pub warned_of_equal_keys: bool,
}
