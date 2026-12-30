//! A UI world for tests: engine files come from the content folder, game files from memory.

use std::cell::RefCell;
use std::path::{Path, PathBuf};
use std::rc::Rc;

use plana_core::error::Result;
use plana_core::files::{Files, MemoryFiles};
use plana_core::json::Json;
use plana_core::math::Vec2;
use plana_core::reflect::{FieldFilter, FieldKind, FieldValue};
use plana_core::string_id::StringId;
use plana_core::ui_control::UiControlValue;
use plana_core::ui_draw::{UiDrawCommand, UiRect, UiShape};
use plana_ui::components::{NodeRuntime, TextRuntime};
use plana_ui::resources::{
    InputFocus, UiEdit, UiInput, UiInputResult, UiRequestedAction, UiStringTable, UiViewport,
};
use plana_ui::{UiFrame, UiImage, UiImageScale, UiWorld, UiWorldConfig};
use plana_world::Component;
use plana_world::components::{ChildOf, Name};
use plana_world::entity::EntityId;
use plana_world::pool::Open;
use plana_world::view_model::ViewModel;
use plana_world::world::params::Res;
use plana_world::world::{Resource, World};

pub const ICON: UiImage = UiImage {
    texture: 41,
    size_pixels: Vec2::splat(16.0),
};
pub const FRAME: UiImage = UiImage {
    texture: 42,
    size_pixels: Vec2::splat(48.0),
};

pub fn json(text: &str) -> Json {
    Json::parse(text.as_bytes()).unwrap()
}
pub fn id(name: &str) -> StringId {
    StringId::new(name)
}
pub fn at(x: f32, y: f32) -> Vec2 {
    Vec2::new(x, y)
}

/// `text` with one part of it changed.
#[track_caller]
pub fn replaced(text: &str, old: &str, new: &str) -> String {
    assert_eq!(text.matches(old).count(), 1, "'{old}'");
    text.replace(old, new)
}

/// A 60th of a second on a display of 1920 x 1080.
pub fn frame() -> UiFrame {
    UiFrame {
        delta_sec: 1.0 / 60.0,
        display: UiViewport {
            width_pixels: 1920,
            height_pixels: 1080,
        },
        ..UiFrame::default()
    }
}

fn content() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../content")
}

#[derive(Default)]
pub struct TestFiles(pub MemoryFiles);

impl Files for TestFiles {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        let on_disk = path
            .strip_prefix("engine://")
            .and_then(|path| std::fs::read(content().join(path)).ok());
        match self.0.read(path) {
            Ok(bytes) => Ok(bytes),
            Err(error) => on_disk.ok_or(error),
        }
    }
    fn write(&self, path: &str, text: &str) -> Result<()> {
        self.0.write(path, text)
    }
    fn list(&self, folder: &str, suffix: &str) -> Vec<String> {
        self.0.list(folder, suffix)
    }
}

/// Stands in the world for what a real ViewModel is made from.
#[derive(Clone)]
struct Shown<T>(T);
impl<T: ViewModel> Resource for Shown<T> {
    const RESOURCE_NAME: &'static str = T::NAME;
    type Key = Open;
}

pub struct TestUi {
    pub ui: UiWorld,
    pub files: Rc<TestFiles>,
    /// The images that were asked for, and how large.
    pub asked_images: Rc<RefCell<Vec<(String, UiImageScale)>>>,
    pub game: Option<World>,
}

impl TestUi {
    pub fn new() -> Self {
        Self::with_files(&[])
    }
    /// `styles` go over those of the engine.
    pub fn with_styles(styles: &str) -> Self {
        Self::with_files(&[("game://ui/styles.json", styles)])
    }
    pub fn with_files(files: &[(&str, &str)]) -> Self {
        Self::with(files, |_| {})
    }
    pub fn with(files: &[(&str, &str)], configure: impl FnOnce(&mut UiWorldConfig)) -> Self {
        let test_files = Rc::new(TestFiles::default());
        for (path, text) in files {
            test_files.0.set(path, *text);
        }
        let asked_images = Rc::new(RefCell::new(Vec::new()));
        let asked = asked_images.clone();
        let mut config = UiWorldConfig::new(test_files.clone());
        config.resolve_image = Some(Box::new(move |path, scale| {
            asked.borrow_mut().push((path.to_owned(), scale));
            match path {
                "game://ui/icon.png" | "game://ui/icon.svg" => Some(ICON),
                "game://ui/frame.png" => Some(FRAME),
                _ => None,
            }
        }));
        configure(&mut config);
        let mut ui = UiWorld::new(config).unwrap();
        assert_eq!(ui.load_styles().unwrap(), []);
        Self {
            ui,
            files: test_files,
            asked_images,
            game: None,
        }
    }

    pub fn world(&mut self) -> &mut World {
        self.ui.world_mut()
    }
    /// Adds an entity with these components.
    pub fn spawn(&mut self, components: &str) -> EntityId {
        let entity = self.world().spawn("");
        self.set(entity, components);
        entity
    }
    pub fn spawn_in(&mut self, parent: EntityId, components: &str) -> EntityId {
        let entity = self.spawn(components);
        self.move_into(entity, parent);
        entity
    }
    pub fn move_into(&mut self, entity: EntityId, parent: EntityId) {
        let parent = self.world().entities().make_ref(parent);
        self.world().insert(
            entity,
            ChildOf {
                parent: Some(parent),
            },
        );
    }
    /// Changes these fields.
    #[track_caller]
    pub fn set(&mut self, entity: EntityId, components: &str) {
        self.world()
            .patch_components_json(entity, &json(components), FieldFilter::All)
            .unwrap();
    }
    pub fn set_strings(&mut self, table: &str) {
        let strings = UiStringTable::read_strings(&json(table)).unwrap();
        self.world().set_resource(UiStringTable {
            strings,
            ..UiStringTable::default()
        });
    }

    /// Lets a game run that shows this ViewModel.
    pub fn with_game<T: ViewModel>(mut self, shown: T) -> Self {
        let mut game = World::new(0);
        game.register_view_model(|shown: Res<Shown<T>>| -> T { shown.0.clone() });
        game.set_resource(Shown(shown));
        self.game = Some(game);
        self
    }
    pub fn game_mut<T: ViewModel>(&mut self) -> &mut T {
        let game = self.game.as_mut().unwrap();
        &mut game.resource_mut::<Shown<T>>().unwrap().0
    }
    pub fn allow_actions(&mut self, names: &[&str]) {
        self.ui.set_actions(names.iter().map(|name| id(name)));
    }

    pub fn load(&mut self, screen: &str) {
        self.load_as("game://ui/test.ui.json", screen);
    }
    #[track_caller]
    pub fn load_as(&mut self, path: &str, screen: &str) {
        self.ui
            .load_screen(path, &json(screen), self.game.as_ref())
            .unwrap();
    }
    #[track_caller]
    pub fn load_json(&mut self, screen: &Json) {
        self.load(&screen.to_compact_text());
    }
    /// What is wrong with a screen.
    #[track_caller]
    pub fn load_error(&mut self, screen: &str) -> String {
        let path = "game://ui/wrong.ui.json";
        let loaded = self.ui.load_screen(path, &json(screen), self.game.as_ref());
        loaded.unwrap_err().message
    }

    pub fn update(&mut self) {
        self.update_with(&frame());
    }
    pub fn update_at(&mut self, width_pixels: u32, height_pixels: u32) {
        self.update_with(&UiFrame {
            display: UiViewport {
                width_pixels,
                height_pixels,
            },
            ..frame()
        });
    }
    pub fn update_after(&mut self, delta_sec: f64) {
        self.update_with(&UiFrame {
            delta_sec,
            ..frame()
        });
    }
    pub fn update_with(&mut self, frame: &UiFrame) {
        self.ui.update(self.game.as_ref(), frame).unwrap();
    }

    #[track_caller]
    pub fn entity(&self, name: &str) -> EntityId {
        self.ui.world().find_by_name(name).unwrap()
    }
    #[track_caller]
    pub fn get<T: Component>(&self, entity: EntityId) -> &T {
        self.ui.world().get(entity).unwrap()
    }
    #[track_caller]
    pub fn of<T: Component>(&self, name: &str) -> &T {
        self.get(self.entity(name))
    }
    #[track_caller]
    pub fn placed(&self, entity: EntityId) -> &NodeRuntime {
        self.get(entity)
    }
    #[track_caller]
    pub fn text(&self, entity: EntityId) -> &TextRuntime {
        self.get(entity)
    }
    /// Left, top, width and height.
    #[track_caller]
    pub fn area(&self, entity: EntityId) -> [f32; 4] {
        let placed = self.placed(entity);
        let (min, size) = (placed.position_pixels, placed.size_pixels);
        [min.x, min.y, size.x, size.y]
    }
    #[track_caller]
    pub fn center(&self, name: &str) -> Vec2 {
        let placed: &NodeRuntime = self.of(name);
        placed.position_pixels + placed.size_pixels * 0.5
    }

    pub fn commands(&self) -> &[UiDrawCommand] {
        &self.ui.draw_list().commands
    }
    #[track_caller]
    pub fn rect(&self, command: usize) -> UiRect {
        match &self.commands()[command].shape {
            UiShape::Rect(rect) => *rect,
            other => panic!("not a rect: {other:?}"),
        }
    }
    /// The color of the first corner.
    pub fn color(&self, command: usize) -> u32 {
        let first = self.commands()[command].vertex_offset;
        self.ui.draw_list().vertices[first as usize].color
    }

    pub fn input(&mut self, input: UiInput) -> UiInputResult {
        self.ui.handle_input(input)
    }
    pub fn point(&mut self, pixels: Vec2) -> UiInputResult {
        self.input(pointer(pixels))
    }
    pub fn press(&mut self, pixels: Vec2) -> UiInputResult {
        self.input(UiInput {
            pointer_pressed: true,
            pointer_down: true,
            ..pointer(pixels)
        })
    }
    /// Moves the pointer with the button down.
    pub fn drag(&mut self, pixels: Vec2) -> UiInputResult {
        self.input(UiInput {
            pointer_down: true,
            ..pointer(pixels)
        })
    }
    pub fn release(&mut self, pixels: Vec2) -> UiInputResult {
        self.input(UiInput {
            pointer_released: true,
            ..pointer(pixels)
        })
    }
    /// Presses and lets go, with a frame after each.
    pub fn click(&mut self, pixels: Vec2) -> UiInputResult {
        self.press(pixels);
        self.update();
        let result = self.release(pixels);
        self.update();
        result
    }
    #[track_caller]
    pub fn click_on(&mut self, name: &str) -> UiInputResult {
        let center = self.center(name);
        self.click(center)
    }
    /// One press of this key of the keyboard or gamepad.
    pub fn key(&mut self, press: impl FnOnce(&mut UiInput)) -> UiInputResult {
        let mut input = UiInput::default();
        press(&mut input);
        self.input(input)
    }
    pub fn edit(&mut self, edits: impl IntoIterator<Item = UiEdit>) -> UiInputResult {
        self.input(UiInput {
            edits: edits.into_iter().collect(),
            ..UiInput::default()
        })
    }

    pub fn focused_entity(&self) -> Option<EntityId> {
        let world = self.ui.world();
        let focus = world.resource::<InputFocus>()?;
        world.entities().resolve(&focus.focused)
    }
    /// The name of the entity that has the focus.
    pub fn focused(&self) -> Option<String> {
        let entity = self.focused_entity()?;
        let name = self.ui.world().get::<Name>(entity)?;
        Some(name.name.clone())
    }
}

pub fn pointer(pixels: Vec2) -> UiInput {
    UiInput {
        pointer_pixels: Some(pixels),
        ..UiInput::default()
    }
}

thread_local! {
    static READ_LABELS: RefCell<Vec<String>> = const { RefCell::new(Vec::new()) };
}

/// A text of the game that remembers that it was read.
#[derive(Clone, Debug, Default)]
pub struct Watched(pub String);

impl FieldValue for Watched {
    const KIND: FieldKind = FieldKind::String;
    fn to_json(&self, _: FieldFilter) -> Json {
        READ_LABELS.with_borrow_mut(|read| read.push(self.0.clone()));
        self.0.as_str().into()
    }
    fn from_json(value: &Json, filter: FieldFilter) -> Result<Self> {
        String::from_json(value, filter).map(Self)
    }
}
/// Every `Watched` read since the last call, sorted.
pub fn read_labels() -> Vec<String> {
    let mut read = READ_LABELS.take();
    read.sort_unstable();
    read
}

/// An action asked for without a value.
pub fn asked(action: &str) -> UiRequestedAction {
    asked_with(action, UiControlValue::Pressed)
}
pub fn asked_with(action: &str, value: UiControlValue) -> UiRequestedAction {
    UiRequestedAction {
        action: id(action),
        value,
        ..UiRequestedAction::default()
    }
}

#[track_caller]
pub fn assert_near(found: f32, expected: f32) {
    let tolerance = 1e-4 * expected.abs().max(1.0);
    assert!(
        (found - expected).abs() <= tolerance,
        "{found}, expected {expected}"
    );
}
#[track_caller]
pub fn assert_vec_near(found: Vec2, expected: Vec2) {
    assert_near(found.x, expected.x);
    assert_near(found.y, expected.y);
}
