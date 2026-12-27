//! Writes the game's values into the nodes that name them.

use std::rc::Rc;

use plana_core::bail;
use plana_core::error::Result;
use plana_core::hash::FastMap;
use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, FieldInfo, FieldKind, FieldValue, Reflect, TypeInfo};
use plana_world::components::{Visibility, VisibilityMode};
use plana_world::entity::EntityId;
use plana_world::input::InputPrompts;
use plana_world::query::Query;
use plana_world::world::{GameField, World};

use crate::binding::{UiBindSource, UiBindTarget, UiBinding};
use crate::components::{
    Button, Checkbox, DragSource, DrawingNode, Dropdown, ImageNode, InputPrompt, Node, Panel,
    Slider, Text, TextInput, TextInputRuntime, TextLayout, TextureNode, UiAnimation, UiBind,
    UiDisplay, UiOpacity, UiRadialFill, UiTransform, UiWorldAnchor,
};
use crate::links::{Links, ancestry};

pub(crate) fn find_game_field<'g>(game: &'g World, source: &UiBindSource) -> Option<GameField<'g>> {
    game.find_game_field(source.resource.text(), &source.field)
}

/// What a frame reads from the game, each value once.
pub(crate) struct GameValues<'g> {
    pub game: &'g World,
    /// Stands in for the list item of a template that is opened alone.
    pub preview_item: Option<Rc<Json>>,
    /// The items of the rows that show.
    pub row_items: FastMap<EntityId, Rc<Json>>,
    fields: FastMap<UiBindSource, Option<Rc<Json>>>,
}

impl<'g> GameValues<'g> {
    pub fn new(game: &'g World, preview_item: Option<Rc<Json>>) -> Self {
        Self {
            game,
            preview_item,
            row_items: FastMap::default(),
            fields: FastMap::default(),
        }
    }

    fn game_value(&mut self, source: &UiBindSource) -> Option<Rc<Json>> {
        if let Some(known) = self.fields.get(source) {
            return known.clone();
        }
        let value = find_game_field(self.game, source).map(|field| Rc::new(field.read()));
        self.fields.insert(source.clone(), value.clone());
        value
    }

    /// The list item that an entity shows, given the entity and everything it is in.
    pub fn item_of(&self, mut ancestry: impl Iterator<Item = EntityId>) -> Option<&Rc<Json>> {
        ancestry
            .find_map(|at| self.row_items.get(&at))
            .or(self.preview_item.as_ref())
    }
}

/// What the items of a list are.
#[derive(Clone, Copy)]
pub(crate) struct ItemKind {
    pub kind: FieldKind,
    /// `None` when the fields are known only once an item is read: a preview item, or an item that holds any JSON.
    pub fields: Option<&'static TypeInfo>,
}

impl ItemKind {
    pub fn of_list(list: &FieldInfo) -> Self {
        Self {
            kind: list.element_kind,
            fields: (list.element_type)(),
        }
    }
}

fn is_text(kind: FieldKind) -> bool {
    matches!(kind, FieldKind::String | FieldKind::StringId)
}
fn is_whole_number(kind: FieldKind) -> bool {
    use FieldKind::{Int32, Int64, UInt32, UInt64};
    matches!(kind, Int32 | UInt32 | Int64 | UInt64)
}
fn is_number(kind: FieldKind) -> bool {
    is_whole_number(kind) || matches!(kind, FieldKind::Float32 | FieldKind::Float64)
}

impl UiBindTarget {
    fn component(&self) -> &'static str {
        match self {
            Self::TextArg(_) | Self::TextKey | Self::TextStyle => Text::NAME,
            Self::PanelStyle => Panel::NAME,
            Self::ButtonStyle | Self::ButtonDisabled => Button::NAME,
            Self::Image => ImageNode::NAME,
            Self::Visibility => Visibility::NAME,
            Self::WorldAnchor => UiWorldAnchor::NAME,
            Self::CheckboxChecked => Checkbox::NAME,
            Self::SliderValue | Self::SliderEndless => Slider::NAME,
            Self::DropdownSelected => Dropdown::NAME,
            Self::TextInputText => TextInput::NAME,
            Self::NodeLeft
            | Self::NodeTop
            | Self::NodeWidth
            | Self::NodeHeight
            | Self::NodeDisplay => Node::NAME,
            Self::DragPayload => DragSource::NAME,
            Self::Texture => TextureNode::NAME,
            Self::Drawing => DrawingNode::NAME,
            Self::TransformTranslation | Self::TransformScale | Self::TransformRotation => {
                UiTransform::NAME
            }
            Self::Opacity => UiOpacity::NAME,
            Self::AnimationReplayTrigger => UiAnimation::NAME,
            Self::TextVisibleRatio => TextLayout::NAME,
            Self::RadialFraction => UiRadialFill::NAME,
        }
    }

    fn takes(&self, kind: FieldKind) -> bool {
        // An object without a described type can hold any kind, which is known only when it is read.
        if kind == FieldKind::Object {
            return true;
        }
        match self {
            Self::TextArg(_) => {
                is_text(kind)
                    || is_number(kind)
                    || matches!(kind, FieldKind::Bool | FieldKind::Enum)
            }
            Self::TextKey
            | Self::TextStyle
            | Self::PanelStyle
            | Self::ButtonStyle
            | Self::Image
            | Self::TextInputText
            | Self::NodeLeft
            | Self::NodeTop
            | Self::NodeWidth
            | Self::NodeHeight
            | Self::DragPayload
            | Self::Texture
            | Self::Drawing => is_text(kind),
            Self::Visibility
            | Self::CheckboxChecked
            | Self::SliderEndless
            | Self::NodeDisplay
            | Self::ButtonDisabled => kind == FieldKind::Bool,
            Self::WorldAnchor => matches!(kind, FieldKind::WorldPosition64 | FieldKind::Vector3),
            Self::SliderValue
            | Self::TransformRotation
            | Self::Opacity
            | Self::TextVisibleRatio
            | Self::RadialFraction => is_number(kind),
            Self::DropdownSelected | Self::AnimationReplayTrigger => is_whole_number(kind),
            Self::TransformTranslation | Self::TransformScale => kind == FieldKind::Vector2,
        }
    }
}

/// A value of another kind changes nothing: the fields of a list's items are not checked when the screen opens.
fn assign<T: FieldValue>(field: Option<&mut T>, value: &Json) {
    if let Some(field) = field
        && let Ok(read) = T::from_json(value, FieldFilter::All)
    {
        *field = read;
    }
}

#[derive(plana_world::SystemParam)]
struct BoundNodes<'w> {
    links: Links<'w>,
    bindings: Query<'w, (EntityId, &'static UiBind)>,
    edited: Query<'w, &'static TextInputRuntime>,
    texts: Query<'w, &'static mut Text>,
    text_layouts: Query<'w, &'static mut TextLayout>,
    text_inputs: Query<'w, &'static mut TextInput>,
    panels: Query<'w, &'static mut Panel>,
    buttons: Query<'w, &'static mut Button>,
    images: Query<'w, &'static mut ImageNode>,
    visibility: Query<'w, &'static mut Visibility>,
    anchors: Query<'w, &'static mut UiWorldAnchor>,
    checkboxes: Query<'w, &'static mut Checkbox>,
    sliders: Query<'w, &'static mut Slider>,
    dropdowns: Query<'w, &'static mut Dropdown>,
    nodes: Query<'w, &'static mut Node>,
    drags: Query<'w, &'static mut DragSource>,
    textures: Query<'w, &'static mut TextureNode>,
    drawings: Query<'w, &'static mut DrawingNode>,
    transforms: Query<'w, &'static mut UiTransform>,
    opacities: Query<'w, &'static mut UiOpacity>,
    radial_fills: Query<'w, &'static mut UiRadialFill>,
    animations: Query<'w, &'static mut UiAnimation>,
}

impl BoundNodes<'_> {
    fn write_text_arg(&mut self, entity: EntityId, name: &str, value: &Json) {
        let is_scalar = value.is_string() || value.is_number() || value.as_bool().is_some();
        if is_scalar
            && let Some(text) = self.texts.get_mut(entity)
            && text.args.0.get(name) != Some(value)
        {
            text.args.set(name, value.clone());
        }
    }

    fn write(&mut self, entity: EntityId, target: &UiBindTarget, value: &Json) {
        use UiBindTarget as To;
        let transform = |transforms| Query::get_mut(transforms, entity);
        match target {
            To::TextArg(name) => self.write_text_arg(entity, name, value),
            To::TextKey => assign(self.texts.get_mut(entity).map(|text| &mut text.key), value),
            To::TextStyle => assign(
                self.texts.get_mut(entity).map(|text| &mut text.style),
                value,
            ),
            To::PanelStyle => assign(
                self.panels.get_mut(entity).map(|panel| &mut panel.style),
                value,
            ),
            To::ButtonStyle => assign(
                self.buttons.get_mut(entity).map(|button| &mut button.style),
                value,
            ),
            To::ButtonDisabled => assign(
                self.buttons
                    .get_mut(entity)
                    .map(|button| &mut button.disabled),
                value,
            ),
            To::Image => assign(
                self.images.get_mut(entity).map(|node| &mut node.image),
                value,
            ),
            To::Visibility => {
                if let Some(visible) = value.as_bool()
                    && let Some(mut visibility) = self.visibility.get_mut(entity)
                {
                    let value = if visible {
                        VisibilityMode::Inherited
                    } else {
                        VisibilityMode::Hidden
                    };
                    visibility.set(Visibility { value });
                }
            }
            To::WorldAnchor => assign(
                self.anchors
                    .get_mut(entity)
                    .map(|anchor| &mut anchor.position),
                value,
            ),
            To::CheckboxChecked => assign(
                self.checkboxes.get_mut(entity).map(|it| &mut it.checked),
                value,
            ),
            To::SliderEndless => assign(
                self.sliders.get_mut(entity).map(|it| &mut it.endless),
                value,
            ),
            To::SliderValue => {
                if let Some(number) = value.as_f64()
                    && let Some(slider) = self.sliders.get_mut(entity)
                {
                    slider.value = slider.clamp(number as f32);
                }
            }
            To::DropdownSelected => {
                if let Some(number) = value.as_f64()
                    && let Some(dropdown) = self.dropdowns.get_mut(entity)
                {
                    dropdown.selected = number.max(0.0) as u32;
                }
            }
            To::TextInputText => {
                let is_edited = self.edited.get(entity).is_some_and(|state| state.editing);
                if !is_edited {
                    let field = self.text_inputs.get_mut(entity);
                    assign(field.map(|field| &mut field.text), value);
                }
            }
            To::NodeLeft => assign(self.nodes.get_mut(entity).map(|node| &mut node.left), value),
            To::NodeTop => assign(self.nodes.get_mut(entity).map(|node| &mut node.top), value),
            To::NodeWidth => assign(
                self.nodes.get_mut(entity).map(|node| &mut node.width),
                value,
            ),
            To::NodeHeight => assign(
                self.nodes.get_mut(entity).map(|node| &mut node.height),
                value,
            ),
            To::NodeDisplay => {
                if let Some(shown) = value.as_bool()
                    && let Some(node) = self.nodes.get_mut(entity)
                {
                    node.display = if shown {
                        UiDisplay::Flex
                    } else {
                        UiDisplay::None
                    };
                }
            }
            To::DragPayload => assign(
                self.drags.get_mut(entity).map(|drag| &mut drag.payload),
                value,
            ),
            To::Texture => assign(
                self.textures.get_mut(entity).map(|node| &mut node.texture),
                value,
            ),
            To::Drawing => assign(
                self.drawings.get_mut(entity).map(|node| &mut node.drawing),
                value,
            ),
            To::TransformTranslation => assign(
                transform(&mut self.transforms).map(|transform| &mut transform.translation_pixels),
                value,
            ),
            To::TransformScale => assign(
                transform(&mut self.transforms).map(|transform| &mut transform.scale),
                value,
            ),
            To::TransformRotation => assign(
                transform(&mut self.transforms).map(|transform| &mut transform.rotation),
                value,
            ),
            To::Opacity => assign(
                self.opacities.get_mut(entity).map(|node| &mut node.value),
                value,
            ),
            To::RadialFraction => assign(
                self.radial_fills
                    .get_mut(entity)
                    .map(|fill| &mut fill.fraction),
                value,
            ),
            To::AnimationReplayTrigger => assign(
                self.animations
                    .get_mut(entity)
                    .map(|clip| &mut clip.replay_trigger),
                value,
            ),
            To::TextVisibleRatio => assign(
                self.text_layouts
                    .get_mut(entity)
                    .map(|layout| &mut layout.visible_ratio),
                value,
            ),
        }
    }
}

pub(crate) fn apply_bindings(ui: &mut World, values: &mut GameValues) {
    let mut bound: Vec<(EntityId, UiBindTarget, Rc<Json>)> = Vec::new();
    let mut nodes = ui.split::<BoundNodes>();
    for (entity, bind) in &nodes.bindings {
        for UiBinding { to, from } in &bind.bindings {
            let value = if from.is_item() {
                let item = values.item_of(nodes.links.ancestry(entity));
                if from.field.is_empty() {
                    item.cloned()
                } else {
                    item.and_then(|item| item.find(&from.field))
                        .map(|field| Rc::new(field.clone()))
                }
            } else {
                values.game_value(from)
            };
            if let Some(value) = value {
                bound.push((entity, to.clone(), value));
            }
        }
    }
    for (entity, target, value) in bound {
        nodes.write(entity, &target, &value);
    }
}

pub(crate) fn show_input_prompts(ui: &mut World, game: &World) {
    let prompts = game.resource::<InputPrompts>();
    let mut nodes = ui.split::<Query<(&InputPrompt, &mut ImageNode)>>();
    for (prompt, node) in &mut nodes {
        let found = prompts.and_then(|prompts| prompts.action_images.get(&prompt.action));
        let wanted = found.map_or("", |image| image.as_str());
        if node.image != wanted {
            wanted.clone_into(&mut node.image);
        }
    }
}

/// `item` is what the list items are where the screen file is a template of a list.
fn find_source_kind(
    source: &UiBindSource,
    game: Option<&World>,
    item: Option<&ItemKind>,
) -> Result<FieldKind> {
    if !source.is_item() {
        let Some(game) = game else {
            bail!("source '{source}': no game runs that could have it");
        };
        let Some(found) = find_game_field(game, source) else {
            bail!("source '{source}': the game has no such resource field");
        };
        return Ok(found.info().kind);
    }
    let Some(item) = item else {
        bail!("source '{source}' names a list item outside a UiList template");
    };
    if source.field.is_empty() {
        return Ok(item.kind);
    }
    if item.kind != FieldKind::Object {
        bail!("source '{source}': the list's items are not objects");
    }
    let Some(fields) = item.fields else {
        return Ok(FieldKind::Object);
    };
    let Some(field) = fields.find_field(&source.field) else {
        bail!("source '{source}': a {} has no such field", fields.name);
    };
    Ok(field.kind)
}

/// `components` are those of one entity in a screen file.
pub(crate) fn check_entity_bindings(
    components: &Json,
    game: Option<&World>,
    item: Option<&ItemKind>,
) -> Result<()> {
    let Some(bind) = components.find(UiBind::NAME) else {
        return Ok(());
    };
    let bindings = bind
        .find("Bindings")
        .map(|bindings| Vec::<UiBinding>::from_json(bindings, FieldFilter::All))
        .transpose()
        .map_err(|error| error.context("UiBind"))?;
    for UiBinding { to, from } in bindings.unwrap_or_default() {
        let component = to.component();
        if !components.contains(component) {
            bail!("UiBind writes {component}, which this entity does not have");
        }
        let kind = find_source_kind(&from, game, item).map_err(|error| error.context("UiBind"))?;
        if !to.takes(kind) {
            bail!("UiBind: source '{from}' is a {kind:?}, which its target {to} cannot take");
        }
    }
    Ok(())
}

/// The item that `entity` of the UI shows.
pub(crate) fn item_shown_by<'v>(
    ui: &World,
    values: &'v GameValues,
    entity: EntityId,
) -> Option<&'v Rc<Json>> {
    values.item_of(ancestry(ui, entity))
}
