//! Screens of a game: nodes that flexbox lays out, their texts and controls, and what the renderer draws for them.

pub mod binding;
pub mod components;
pub mod resources;
pub mod style;
pub mod values;

use components as c;
use plana_core::reflect::Reflect as _;
use plana_world::components::{ChildOf, Visibility};
use plana_world::world::World;

plana_world::write_key! {
    pub UiKey;
}

/// Returns the names of the components that a screen file may hold.
pub fn register_types(world: &mut World) -> Vec<&'static str> {
    macro_rules! register {
        ($($name:ident)*) => {{
            $(world.register_component::<c::$name>();)*
            [$(c::$name::NAME),*]
        }};
    }
    let of_screens = register!(
        Node Panel ZIndex GlobalZIndex ScrollPosition ImageNode InputPrompt VideoNode UiTransform UiOpacity
        UiRadialFill UiWorldAnchor UiTransition UiAnimation Text TextLayout UiBind UiList UiTree TreeToggle Button
        UiAction Checkbox Slider Dropdown Popup Menu Tooltip Tabs TabPage TabButton Splitter TextureNode DrawingNode
        DragSource DropTarget TextInput
    );
    register!(
        NodeRuntime UiTransitionRuntime UiAnimationRuntime UiListRuntime UiTreeRuntime InteractionRuntime
        DropdownRuntime MenuRuntime SplitterRuntime TextInputRuntime TextRuntime
    );
    let mut names = of_screens.to_vec();
    names.extend([ChildOf::NAME, Visibility::NAME]);
    names
}
