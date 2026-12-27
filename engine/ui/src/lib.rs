//! Screens of a game: nodes that flexbox lays out, their texts and controls, and what the renderer draws for them.

mod animation;
mod bind;
pub mod binding;
mod button_look;
pub mod components;
mod controls;
mod distance_field;
mod draw;
mod focus;
mod glyph_atlas;
mod layout;
mod links;
mod list;
mod localization;
mod pictures;
mod popups;
pub mod resources;
mod screen_file;
mod screens;
mod scrolling;
pub mod style;
mod text;
mod text_input;
mod ui_world;
pub mod values;

pub use localization::{
    EDITOR_STRING_TABLE_FOLDER, UiLanguageSource, list_string_tables, pick_start_language,
};
pub use pictures::{UiDrawing, UiImage, UiImageResolver, UiVideoFrame, UiVideoPlay, UiVideoPlayer};
pub use screen_file::EDITOR_SCREEN_FOLDER;
pub use style::list_style_files;
pub use ui_world::{
    ENGINE_CONTENT_LANGUAGE, UiFrame, UiGlyphAtlas, UiPurpose, UiStage, UiWorld, UiWorldConfig,
};

use components as c;
use plana_core::reflect::Reflect as _;
use plana_world::components::{ChildOf, Visibility};
use plana_world::world::World;

plana_world::write_key! {
    pub UiKey;
}

/// A service whose loss changes nothing that a player sees.
macro_rules! service {
    ($type:ty, $name:literal) => {
        impl plana_world::world::Service for $type {
            const SERVICE_NAME: &'static str = $name;
            type Key = $crate::UiKey;
            type Saved = ();
            fn capture(&self) -> plana_core::error::Result<()> {
                Ok(())
            }
            fn restore(&mut self, (): &()) -> plana_core::error::Result<()> {
                Ok(())
            }
        }
    };
}
use service;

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
