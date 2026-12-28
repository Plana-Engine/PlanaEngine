//! The fields of a node that a binding may write.

use std::sync::LazyLock;

use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, FieldKind};
use plana_world::components::{Visibility, VisibilityMode};
use plana_world::entity::EntityId;
use plana_world::pool::{Component, Open};
use plana_world::world::World;

use crate::components::{
    Button, Checkbox, DragSource, DrawingNode, Dropdown, ImageNode, Node, Panel, Slider, Text,
    TextInput, TextInputRuntime, TextLayout, TextureNode, UiAnimation, UiDisplay, UiOpacity,
    UiRadialFill, UiTransform, UiWorldAnchor,
};

pub struct BoundField {
    pub component: &'static str,
    pub key: &'static str,
    /// What the source gives.
    kind: FieldKind,
    write: Box<dyn Fn(&mut World, EntityId, &Json) + Send + Sync>,
}

pub static BOUND_FIELDS: LazyLock<Vec<BoundField>> = LazyLock::new(|| {
    use FieldKind::{Bool, F32, String, U32};
    vec![
        field::<Text>("key"),
        field::<Text>("style"),
        field::<Panel>("style"),
        field::<Button>("style"),
        field::<ImageNode>("image"),
        special_field::<Visibility>("value", Bool, write_visibility),
        field::<UiWorldAnchor>("position"),
        field::<Checkbox>("checked"),
        special_field::<Slider>("value", F32, write_slider_value),
        field::<Slider>("endless"),
        special_field::<Dropdown>("selected", U32, write_dropdown_selected),
        special_field::<TextInput>("text", String, write_text_input),
        field::<Node>("left"),
        field::<Node>("top"),
        field::<Node>("width"),
        field::<Node>("height"),
        special_field::<Node>("display", Bool, write_node_display),
        field::<Button>("disabled"),
        field::<DragSource>("payload"),
        field::<TextureNode>("texture"),
        field::<DrawingNode>("drawing"),
        field::<UiTransform>("translation_pixels"),
        field::<UiTransform>("scale"),
        field::<UiTransform>("rotation"),
        field::<UiOpacity>("value"),
        field::<UiAnimation>("replay_trigger"),
        field::<TextLayout>("visible_ratio"),
        field::<UiRadialFill>("fraction"),
    ]
});

impl BoundField {
    pub fn takes(&self, kind: FieldKind) -> bool {
        match self.kind {
            FieldKind::String | FieldKind::StringId => is_text(kind),
            FieldKind::WorldPosition => {
                matches!(kind, FieldKind::WorldPosition | FieldKind::Vec3)
            }
            own if own.is_whole_number() => kind.is_whole_number(),
            own if own.is_number() => kind.is_number(),
            own => kind == own,
        }
    }

    /// A value of another kind changes nothing: the fields of a list's items are not checked when the screen opens.
    pub fn write(&self, ui: &mut World, entity: EntityId, value: &Json) {
        (self.write)(ui, entity, value);
    }
}

impl std::fmt::Debug for BoundField {
    fn fmt(&self, formatter: &mut std::fmt::Formatter) -> std::fmt::Result {
        write!(formatter, "{}.{}", self.component, self.key)
    }
}

pub fn is_text(kind: FieldKind) -> bool {
    matches!(kind, FieldKind::String | FieldKind::StringId)
}

fn index_of<T: Component>(key: &str) -> usize {
    let index = T::info().fields.iter().position(|field| field.key == key);
    index.unwrap_or_else(|| panic!("{} has no field {key}", T::NAME))
}

fn field<T>(key: &'static str) -> BoundField
where
    T: for<'a> Component<Key = Open, Write<'a> = &'a mut T>,
{
    let index = index_of::<T>(key);
    BoundField {
        component: T::NAME,
        key,
        kind: T::info().fields[index].kind,
        write: Box::new(move |ui, entity, value| {
            if let Some(component) = ui.get_mut::<T>(entity) {
                let _ = component.write_field(index, value, FieldFilter::All);
            }
        }),
    }
}

/// A field that takes the game's value in its own way.
fn special_field<T: Component>(
    key: &'static str,
    kind: FieldKind,
    write: fn(&mut World, EntityId, &Json),
) -> BoundField {
    index_of::<T>(key);
    BoundField {
        component: T::NAME,
        key,
        kind,
        write: Box::new(write),
    }
}

fn write_visibility(ui: &mut World, entity: EntityId, value: &Json) {
    if let Some(visible) = value.as_bool()
        && let Some(mut visibility) = ui.get_mut::<Visibility>(entity)
    {
        let value = if visible {
            VisibilityMode::Inherited
        } else {
            VisibilityMode::Hidden
        };
        visibility.set(Visibility { value });
    }
}

fn write_node_display(ui: &mut World, entity: EntityId, value: &Json) {
    if let Some(shown) = value.as_bool()
        && let Some(node) = ui.get_mut::<Node>(entity)
    {
        node.display = if shown {
            UiDisplay::Flex
        } else {
            UiDisplay::None
        };
    }
}

fn write_slider_value(ui: &mut World, entity: EntityId, value: &Json) {
    if let Some(number) = value.as_f64()
        && let Some(slider) = ui.get_mut::<Slider>(entity)
    {
        slider.value = slider.clamp(number as f32);
    }
}

fn write_dropdown_selected(ui: &mut World, entity: EntityId, value: &Json) {
    if let Some(number) = value.as_f64()
        && let Some(dropdown) = ui.get_mut::<Dropdown>(entity)
    {
        dropdown.selected = number.max(0.0) as u32;
    }
}

/// What the player is typing stays.
fn write_text_input(ui: &mut World, entity: EntityId, value: &Json) {
    let is_edited = ui
        .get::<TextInputRuntime>(entity)
        .is_some_and(|state| state.editing);
    if !is_edited
        && let Some(text) = value.as_str()
        && let Some(input) = ui.get_mut::<TextInput>(entity)
    {
        text.clone_into(&mut input.text);
    }
}
