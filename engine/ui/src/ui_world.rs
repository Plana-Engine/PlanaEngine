//! A world of its own for the UI: it opens screens, takes input and makes what is drawn.

use std::rc::Rc;

use plana_core::error::{Error, Result};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::string_id::StringId;
use plana_core::ui_control::UiActionInfo;
use plana_core::ui_draw::UiDrawList;
use plana_core::{NamedEnum, bail, json_object};
use plana_world::Resource;
use plana_world::components::Name;
use plana_world::entity::EntityId;
use plana_world::scheduler::Scheduler;
use plana_world::system::{Stage, StageRules};
use plana_world::world::{Service, World};

use crate::bind::{GameValues, apply_bindings, show_input_prompts};
use crate::components::{NodeArea, NodeRuntime, TextInput, TextInputRuntime};
use crate::focus::{UiDrag, UiKeyWait, UiPointer, UiScrollBarDrag};
use crate::layout::LayoutService;
use crate::list::sync_lists;
use crate::localization::{
    EDITOR_STRING_TABLE_FOLDER, check_language_code, check_same_args, localized_text, read_language,
};
use crate::navigation::UiNavigation;
use crate::pictures::{Pictures, UiDrawing, UiImage, UiImageResolver, UiShownVideo, UiVideoFrame};
use crate::resources::{
    FileOrder, InputFocus, NodeTree, UiCamera, UiDrawOutput, UiInput, UiInputMode, UiInputResult,
    UiLocale, UiSafeArea, UiScale, UiScreens, UiStringTable, UiTime, UiViewport, UiWorldView,
};
use crate::screen_file::{ScreenFile, ScreenRules, check_screen_texts, read_screen_file};
use crate::screens::Screens;
use crate::style::{UiStyles, read_style_files};
use crate::text::TextService;
use crate::values::UiTextArgs;
use crate::{UiKey, animation, button_look, draw, focus, layout, register_types, text, text_input};

/// The language that the engine's own texts are written in.
pub const ENGINE_CONTENT_LANGUAGE: &str = "ko";

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, NamedEnum)]
pub enum UiStage {
    Focus,
    Prepare,
    Layout,
    PostLayout,
    Stack,
}
impl Stage for UiStage {
    fn rules(self) -> StageRules {
        StageRules {
            on_fixed_tick: false,
            changes_structure: self <= Self::Layout,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum UiPurpose {
    Runtime,
    /// Reads only `engine://` files, so that a game cannot change it.
    Editor,
}

pub struct UiWorldConfig {
    pub purpose: UiPurpose,
    pub files: Rc<dyn Files>,
    pub resolve_image: Option<UiImageResolver>,
    pub glyph_atlas_size_pixels: u32,
    pub default_language: String,
}
impl UiWorldConfig {
    pub fn new(files: Rc<dyn Files>) -> Self {
        Self {
            purpose: UiPurpose::Runtime,
            files,
            resolve_image: None,
            glyph_atlas_size_pixels: 2048,
            default_language: String::new(),
        }
    }
}

/// What one frame of the UI is made for.
#[derive(Clone, Copy, Debug, Default)]
pub struct UiFrame {
    pub delta_sec: f64,
    pub display: UiViewport,
    pub safe_area: UiSafeArea,
    pub camera: Option<UiCamera>,
    /// Images are looked up again when this changes, because a swapped image has a new texture.
    pub image_revision: u64,
}

/// The distances to the edges of the glyphs, one byte per pixel.
#[derive(Clone, Copy, Debug)]
pub struct UiGlyphAtlas<'a> {
    pub size_pixels: usize,
    pub levels: &'a [u8],
    /// Goes up with every change.
    pub revision: u64,
}

struct EngineFiles(Rc<dyn Files>);

impl EngineFiles {
    fn check(path: &str) -> Result<()> {
        if path.starts_with("engine://") {
            return Ok(());
        }
        Err(Error::not_found(format!(
            "'{path}': Editor UI reads only engine:// files, so a game cannot change it"
        )))
    }
}
impl Files for EngineFiles {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        Self::check(path)?;
        self.0.read(path)
    }
    fn write(&self, path: &str, text: &str) -> Result<()> {
        Self::check(path)?;
        self.0.write(path, text)
    }
    fn list(&self, folder: &str, suffix: &str) -> Vec<String> {
        if Self::check(folder).is_err() {
            return Vec::new();
        }
        self.0.list(folder, suffix)
    }
}

pub struct UiWorld {
    purpose: UiPurpose,
    files: Rc<dyn Files>,
    default_language: String,
    world: World,
    systems: Scheduler<UiStage>,
    screens: Screens,
}

fn set_resources(world: &mut World, default_language: &str) {
    macro_rules! set {
        ($($name:ident)*) => { $(world.set_resource($name::default());)* };
    }
    set!(
        UiTime UiViewport UiWorldView UiScale UiSafeArea UiDrawOutput UiInput InputFocus UiInputResult UiStringTable
        UiStyles UiScreens FileOrder NodeTree UiDrag UiScrollBarDrag UiPointer
        UiNavigation UiKeyWait
    );
    world.set_resource(UiLocale {
        default_language: default_language.to_owned(),
        ..UiLocale::default()
    });
}

fn add_systems(systems: &mut Scheduler<UiStage>) {
    let key = UiKey(());
    systems
        .add_with(&key, UiStage::Focus, focus::follow_input)
        .named("ui.focus");
    systems
        .add_with(&key, UiStage::Focus, text_input::type_in_fields)
        .named("ui.text_input")
        .after(focus::follow_input);
    systems
        .add_with(&key, UiStage::Prepare, button_look::update_button_looks)
        .named("ui.button_look");
    systems
        .add_with(&key, UiStage::Prepare, text::resolve_texts)
        .named("ui.text_resolve")
        .after(button_look::update_button_looks);
    systems
        .add_with(&key, UiStage::Layout, layout::lay_out)
        .named("ui.layout");
    systems
        .add_with(&key, UiStage::PostLayout, text::lay_out_texts)
        .named("ui.text_layout");
    systems
        .add_with(&key, UiStage::PostLayout, text_input::follow_carets)
        .named("ui.text_input_view")
        .after(text::lay_out_texts);
    systems
        .add_with(&key, UiStage::PostLayout, animation::run_transitions)
        .named("ui.transition");
    systems
        .add_with(&key, UiStage::PostLayout, animation::play_clips)
        .named("ui.clip");
    systems
        .add_with(&key, UiStage::Stack, draw::draw_nodes)
        .named("ui.stack");
}

impl UiWorld {
    pub fn new(config: UiWorldConfig) -> Result<Self> {
        let files = match config.purpose {
            UiPurpose::Runtime => config.files,
            UiPurpose::Editor => Rc::new(EngineFiles(config.files)),
        };
        let mut world = World::default();
        let components = register_types(&mut world);
        set_resources(&mut world, &config.default_language);
        world.set_service(LayoutService::new());
        world.set_service(TextService::new(
            files.clone(),
            config.glyph_atlas_size_pixels,
        ));
        world.set_service(Pictures::new(config.resolve_image));
        let mut systems = Scheduler::default();
        add_systems(&mut systems);
        systems.build()?;
        Ok(Self {
            purpose: config.purpose,
            files,
            default_language: config.default_language,
            world,
            systems,
            screens: Screens::new(components),
        })
    }

    pub fn purpose(&self) -> UiPurpose {
        self.purpose
    }
    pub fn world(&self) -> &World {
        &self.world
    }
    pub fn world_mut(&mut self) -> &mut World {
        &mut self.world
    }

    // Both kinds are there from `new` on, and only this crate can write them.
    fn resource<T: Resource>(&self) -> &T {
        self.world.resource().expect("a resource of UiWorld::new")
    }
    fn resource_mut<T: Resource>(&mut self) -> &mut T {
        self.world
            .resource_mut()
            .expect("a resource of UiWorld::new")
    }
    fn service<T: Service>(&self) -> &T {
        self.world.service().expect("a service of UiWorld::new")
    }
    fn service_mut<T: Service>(&mut self) -> &mut T {
        self.world.service_mut().expect("a service of UiWorld::new")
    }

    pub fn handle_input(&mut self, input: UiInput) -> UiInputResult {
        *self.resource_mut() = input;
        *self.resource_mut() = UiInputResult::default();
        self.world.apply_commands();
        if let Err(error) = self.systems.run_stage(UiStage::Focus, &mut self.world) {
            log::error!("UI input: {error}");
            return UiInputResult::default();
        }
        std::mem::take(self.resource_mut())
    }

    fn begin_frame(&mut self, frame: &UiFrame) {
        let pictures = self.service_mut::<Pictures>();
        pictures.follow_image_revision(frame.image_revision);
        pictures.shown_videos.clear();
        let time: &mut UiTime = self.resource_mut();
        time.delta_sec = frame.delta_sec.max(0.0);
        time.elapsed_sec += time.delta_sec;
        time.frame += 1;
        *self.resource_mut() = frame.display;
        *self.resource_mut() = frame.safe_area;
        *self.resource_mut() = UiWorldView(frame.camera);
        let scale: &mut UiScale = self.resource_mut();
        let fit_width = frame.display.width_pixels as f32 / scale.reference_width_pixels;
        let fit_height = frame.display.height_pixels as f32 / scale.reference_height_pixels;
        scale.factor = fit_width.min(fit_height) * scale.user_scale;
    }

    /// Lays out and draws the next frame, with the values that the screens show from `game`.
    pub fn update(&mut self, game: Option<&World>, frame: &UiFrame) -> Result<()> {
        self.begin_frame(frame);
        if let Some(game) = game {
            let mut values = GameValues::new(game, self.purpose, self.screens.preview_item.clone());
            sync_lists(&mut self.world, &self.screens.templates, &mut values);
            apply_bindings(&mut self.world, &mut values);
            show_input_prompts(&mut self.world, game);
        }
        self.world.apply_commands();
        for stage in UiStage::all().filter(|stage| *stage != UiStage::Focus) {
            self.systems.run_stage(stage, &mut self.world)?;
        }
        Ok(())
    }

    fn read_screen(&self, path: &str, file: &Json, game: Option<&World>) -> Result<ScreenFile> {
        let rules = ScreenRules {
            purpose: self.purpose,
            files: &*self.files,
            ui: &self.world,
            game,
            components: &self.screens.components,
            styles: self.resource(),
            actions: &self.screens.actions,
        };
        read_screen_file(&rules, path, file)
    }

    /// Opens the screen above the others. Its bindings are checked against `game`, where one is given.
    pub fn open_screen(&mut self, path: &str, file: &Json, game: Option<&World>) -> Result<()> {
        if self.screens.is_open(path) {
            return Ok(());
        }
        let mut next = self.screens.open.clone();
        next.push(Rc::new(self.read_screen(path, file, game)?));
        self.screens.show(&mut self.world, next)
    }

    fn find_open(&self, path: &str) -> Result<usize> {
        self.screens.place_of(path).ok_or_else(|| {
            let problem = format!("screen '{path}' is not open");
            Error::not_found(problem)
        })
    }

    pub fn close_screen(&mut self, path: &str) -> Result<()> {
        let mut next = self.screens.open.clone();
        next.remove(self.find_open(path)?);
        self.screens.show(&mut self.world, next)
    }

    /// Shows this screen alone.
    pub fn load_screen(&mut self, path: &str, file: &Json, game: Option<&World>) -> Result<()> {
        let next = vec![Rc::new(self.read_screen(path, file, game)?)];
        self.screens.show(&mut self.world, next)
    }

    pub fn reload_screen(&mut self, path: &str, file: &Json, game: Option<&World>) -> Result<()> {
        let place = self.find_open(path)?;
        let mut next = self.screens.open.clone();
        next[place] = Rc::new(self.read_screen(path, file, game)?);
        self.screens.show(&mut self.world, next)
    }

    /// Reads it as `open_screen` would, also compares its texts with the default language, and opens nothing.
    pub fn check_screen(&self, path: &str, file: &Json, game: Option<&World>) -> Result<()> {
        self.read_screen(path, file, game)?;
        // A string table that does not load is a problem of its own file.
        match read_language(&*self.files, self.purpose, &self.default_language) {
            Ok(strings) => check_screen_texts(file, &strings),
            Err(_) => Ok(()),
        }
    }

    pub fn check_string_table(&self, path: &str, table: &Json) -> Result<()> {
        let strings = UiStringTable::read_strings(table)?;
        let defaults = if path.starts_with(EDITOR_STRING_TABLE_FOLDER) {
            read_language(&*self.files, UiPurpose::Editor, ENGINE_CONTENT_LANGUAGE)
        } else {
            read_language(&*self.files, UiPurpose::Runtime, &self.default_language)
        };
        defaults.map_or(Ok(()), |defaults| check_same_args(&strings, &defaults))
    }

    pub fn clear_screens(&mut self) {
        self.resource_mut::<UiDrawOutput>().draw_list.clear();
        if self.screens.open.is_empty() {
            return;
        }
        if let Err(error) = self.screens.show(&mut self.world, Vec::new()) {
            log::error!("UI screens did not close: {error}");
        }
    }

    pub fn open_screens(&self) -> impl Iterator<Item = &str> {
        self.screens.open.iter().map(|screen| screen.path.as_str())
    }
    pub fn is_screen_open(&self, path: &str) -> bool {
        self.screens.is_open(path)
    }

    /// The files of the list rows in the open screens.
    pub fn template_paths(&self) -> impl Iterator<Item = &str> {
        self.screens.templates.keys().map(String::as_str)
    }
    pub fn screens_with_template(&self, path: &str) -> impl Iterator<Item = &str> {
        let screens = self.screens.open.iter();
        screens
            .filter(move |screen| screen.templates.contains_key(path))
            .map(|screen| screen.path.as_str())
    }

    /// An error means that the old styles stay. Otherwise the errors returned say which single styles were wrong and so
    /// did not change.
    pub fn load_styles(&mut self) -> Result<Vec<Error>> {
        let (styles, problems) = read_style_files(&*self.files, self.purpose, self.resource())?;
        self.screens.check_styles(&styles)?;
        self.world.set_resource(styles);
        Ok(problems)
    }

    /// Returns what is wrong with single styles.
    pub fn check_styles(&self) -> Result<Vec<Error>> {
        let (_, problems) = read_style_files(&*self.files, self.purpose, &UiStyles::default())?;
        Ok(problems)
    }

    /// The actions that a screen may ask for.
    pub fn set_actions(&mut self, actions: impl IntoIterator<Item = impl Into<UiActionInfo>>) {
        let actions = actions.into_iter().map(Into::into);
        self.screens.actions = actions.map(|action| (action.name, action.takes)).collect();
    }

    pub fn set_language(&mut self, language: &str) -> Result<()> {
        if self.default_language.is_empty() {
            bail!("the UI has no default language");
        }
        check_language_code(language)?;
        let strings = read_language(&*self.files, self.purpose, language)?;
        let fallback_strings = if language == self.default_language {
            crate::resources::UiStrings::default()
        } else {
            read_language(&*self.files, self.purpose, &self.default_language)
                .map_err(|error| error.context("default language"))?
        };
        self.world.set_resource(UiStringTable {
            strings,
            fallback_strings,
        });
        language.clone_into(&mut self.resource_mut::<UiLocale>().language);
        Ok(())
    }
    /// Reads the files of the shown language again.
    pub fn reload_language(&mut self) -> Result<()> {
        let language = self.resource::<UiLocale>().language.clone();
        self.set_language(&language)
    }

    /// The text that a node with this key and these arguments shows; the key itself when no string table has it.
    pub fn text(&self, key: StringId, args: &UiTextArgs) -> String {
        let texts: &TextService = self.service();
        localized_text(key, args, self.resource(), self.resource(), &texts.reported)
    }

    pub fn draw_list(&self) -> &UiDrawList {
        &self.resource::<UiDrawOutput>().draw_list
    }
    pub fn draw_list_mut(&mut self) -> &mut UiDrawList {
        &mut self.resource_mut::<UiDrawOutput>().draw_list
    }

    /// What a `TextureNode` with this name shows.
    pub fn set_texture(&mut self, name: StringId, texture: UiImage) {
        self.service_mut::<Pictures>()
            .textures
            .insert(name, texture);
    }
    /// What a `DrawingNode` with this name shows.
    pub fn set_drawing(&mut self, name: StringId, drawing: UiDrawing) {
        self.service_mut::<Pictures>()
            .drawings
            .insert(name, drawing);
    }

    /// The videos of the last frame, to be played on until a frame no longer shows them.
    pub fn shown_videos(&self) -> &[UiShownVideo] {
        &self.service::<Pictures>().shown_videos
    }
    /// The pictures of all videos that have one, by their nodes.
    pub fn set_video_frames(&mut self, frames: impl IntoIterator<Item = (EntityId, UiVideoFrame)>) {
        self.service_mut::<Pictures>().video_frames = frames.into_iter().collect();
    }

    /// Replaces what the field being typed in holds, as if the person had typed it.
    pub fn retype(&mut self, text: &str) {
        let now_sec = self.resource::<UiTime>().elapsed_sec;
        let focused = self.resource::<InputFocus>().focused;
        let world = &mut self.world;
        let Some(field) = world.entities().resolve(&focused) else {
            return;
        };
        let Some(input) = world.get_mut::<TextInput>(field) else {
            return;
        };
        let before = std::mem::replace(&mut input.text, text.to_owned());
        if let Some(state) = world.get_mut_with::<TextInputRuntime>(&UiKey(()), field)
            && state.editing
        {
            state.note_retyped(before, text.len(), now_sec);
        }
    }

    /// Starts typing in the text field with this name, first giving it `text` where there is one. Returns whether there
    /// is such a field.
    pub fn edit_text(&mut self, entity_name: &str, text: Option<String>) -> bool {
        let now_sec = self.resource::<UiTime>().elapsed_sec;
        let world = &mut self.world;
        let Some(field) = world.find_by_name(entity_name) else {
            return false;
        };
        let Some(input) = world.get_mut::<TextInput>(field) else {
            return false;
        };
        let is_replaced = text.is_some();
        if let Some(text) = text {
            input.text = text;
        }
        let end = input.text.len();
        let Some(state) = world.get_mut_with::<TextInputRuntime>(&UiKey(()), field) else {
            return false;
        };
        if is_replaced {
            state.forget_edits();
        }
        state.start_editing(end, now_sec);
        let focused = world.entities().find_ref(field);
        world.set_resource(InputFocus { focused });
        true
    }

    /// Where the node with this name shows, in display pixels.
    pub fn find_node_area(&self, entity_name: &str) -> Option<NodeArea> {
        let entity = self.world.find_by_name(entity_name)?;
        let placed = self.world.get::<NodeRuntime>(entity)?;
        placed.shown.then_some(NodeArea {
            min_pixels: placed.position_pixels,
            size_pixels: placed.size_pixels,
        })
    }

    pub fn glyph_atlas(&self) -> UiGlyphAtlas<'_> {
        let atlas = &self.service::<TextService>().atlas;
        UiGlyphAtlas {
            size_pixels: atlas.size_pixels,
            levels: &atlas.levels,
            revision: atlas.revision,
        }
    }
    pub fn set_glyph_atlas_texture(&mut self, texture: u32) {
        self.service_mut::<TextService>().atlas_texture = texture;
    }

    fn inspect_focus(&self) -> Json {
        let entities = self.world.entities();
        let Some(focused) = entities.resolve(&self.resource::<InputFocus>().focused) else {
            return Json::Null;
        };
        let name = self.world.get::<Name>(focused);
        json_object! {
            "uuid": entities.uuid(focused).map(|uuid| uuid.to_string()),
            "name": name.map_or("", |name| &name.name),
        }
    }

    pub fn inspect(&self) -> Json {
        let texts: &TextService = self.service();
        let locale: &UiLocale = self.resource();
        let styles: &UiStyles = self.resource();
        let layers = &self.resource::<UiScreens>().layers;
        let screens = layers.iter().map(|layer| {
            json_object! {
                "path": &layer.path,
                "input_mode": if layer.input_mode == UiInputMode::Menu { "menu" } else { "game" },
                "cancel_action": layer.cancel_action.map(StringId::text),
            }
        });
        json_object! {
            "purpose": if self.purpose == UiPurpose::Editor { "editor" } else { "runtime" },
            "entities": self.world.entities().count(),
            "layout_nodes": self.service::<LayoutService>().node_count(),
            "fonts": texts.font_count(),
            "atlas_glyphs": texts.atlas.glyph_count(),
            "images": self.service::<Pictures>().image_count(),
            "screens": Json::Array(screens.collect()),
            "focus": self.inspect_focus(),
            "scale_factor": self.resource::<UiScale>().factor,
            "language": &locale.language,
            "default_language": &locale.default_language,
            "text_styles": styles.texts.len(),
            "panel_styles": styles.panels.len(),
            "button_styles": styles.buttons.len(),
            "frame": self.resource::<UiTime>().frame,
            "draw_commands": self.draw_list().commands.len(),
            "systems": self.systems.inspect(),
        }
    }
}
