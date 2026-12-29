//! The levels of the showcase as a player uses them.

mod ai_showcase;
mod character_window;
mod content;
mod destruction_showcase;
mod escape_showcase;
mod interaction_showcase;
mod magic_showcase;
mod marsh_showcase;
mod material_showcase;
mod on_foot;
mod replays;
mod rules;
mod sequence_showcase;
mod sound_showcase;
mod system_order;
mod toon_showcase;
mod ui_showcase;
mod water_showcase;
mod weather_showcase;

use std::ops::{Deref, DerefMut};
use std::sync::Once;

use plana_core::string_id::StringId;
use plana_core::ui_control::{UiControlValue, UiRowPlace};
use plana_gameplay::game_state::{GameState, state_name};
use plana_gameplay::ui::UiActionRequest;
use plana_playtest::Playtest;
use plana_runtime::config::RuntimeConfig;
use plana_world::entity::EntityId;
use plana_world::world::Resource;
use plana_world::{Component, ViewModel};
use showcase::Showcase;
use showcase::level_variants::LevelVariants;
use showcase::level_variants_view_model::LevelVariantsViewModel;
use showcase::play::PlayState;
use showcase::ui_showcase::ui_pages::{UiPage, UiPages};

/// A level of the showcase after its second tick.
struct Level {
    play: Playtest,
}

impl Deref for Level {
    type Target = Playtest;
    fn deref(&self) -> &Playtest {
        &self.play
    }
}
impl DerefMut for Level {
    fn deref_mut(&mut self) -> &mut Playtest {
        &mut self.play
    }
}

/// The levels look only at the item, not at the list it is in.
fn row(item: u32) -> UiRowPlace {
    UiRowPlace { list: None, item }
}

fn cook_what_the_levels_need() {
    static COOKED: Once = Once::new();
    COOKED.call_once(|| {
        let files = [
            "models/avatar_flora/avatar_flora.vrm",
            "models/avatar_lumen/avatar_lumen.vrm",
            "models/avatar_mora/avatar_mora.vrm",
            "models/concrete_road_barrier_02/concrete_road_barrier_02.glb",
            "models/destruction_showcase/concrete_column.gltf",
            "models/destruction_showcase/concrete_wall.gltf",
            "models/destruction_showcase/glass_frame.gltf",
            "models/destruction_showcase/glass_pane.gltf",
            "models/oak_barrel/oak_barrel.glb",
            "models/toon_2a7/toon_2a7.vrm",
            "models/water_showcase/stream_terrain.glb",
            "water/water_showcase/stream.water.json",
        ];
        plana_playtest::cook_files_of("showcase", &files);
    });
}

impl Level {
    fn start(name: &str) -> Self {
        Self::with(name, |_| {})
    }
    fn with(name: &str, change: impl FnOnce(&mut RuntimeConfig)) -> Self {
        cook_what_the_levels_need();
        let mut play = Playtest::before_first_tick(Box::new(Showcase), |config| {
            config.scene = Some(format!("game://scenes/{name}.scene.json"));
            change(config);
        });
        play.ticks(2);
        Self { play }
    }

    fn shown<T: Resource>(&self) -> &T {
        self.world.resource().expect("the showcase registered it")
    }

    fn view<T: ViewModel>(&self) -> T {
        self.world.view().expect("the showcase registered it")
    }

    fn send(&mut self, request: UiActionRequest) {
        self.world.send_request(request);
        self.ticks(2);
    }
    fn press(&mut self, action: &str) {
        self.send(UiActionRequest {
            action: StringId::new(action),
            ..UiActionRequest::default()
        });
    }
    fn press_item(&mut self, action: &str, item: u32) {
        self.send(UiActionRequest {
            action: StringId::new(action),
            row: Some(row(item)),
            ..UiActionRequest::default()
        });
    }
    fn slide(&mut self, action: &str, slider: f32) {
        self.send(UiActionRequest {
            action: StringId::new(action),
            value: UiControlValue::Slider(slider),
            ..UiActionRequest::default()
        });
    }

    fn open_page(&mut self, title: &str) {
        let pages = self.world.query::<&UiPage>();
        let mut pages = pages.iter();
        let page = pages.find(|page| page.title.text() == title);
        let order = page.expect("the level has the page").order;
        self.press_item("page.choose", order);
        assert!(self.shown::<UiPages>().shows(title));
    }

    fn only<T: Component>(&self) -> &T {
        let found = self.world.query::<(EntityId, &T)>();
        let (entity, _) = found.first().expect("the level has one");
        self.get(entity)
    }
}

#[test]
fn leaving_the_list_of_pages_ends_the_game() {
    let mut level = Level::start("ui");
    assert!(level.shown::<UiPages>().menu_open);
    assert!(!level.platform().should_quit());
    let action = StringId::new("game.quit");
    level.world.send_request(UiActionRequest {
        action,
        ..UiActionRequest::default()
    });
    level.step_frames(1).expect("a tick runs");
    assert!(level.platform().should_quit());
}

#[test]
fn a_level_with_a_day_and_a_night_scene_switches_between_them() {
    for name in ["smoke", "explosion"] {
        let mut level = Level::start(name);
        assert_eq!(level.view::<LevelVariantsViewModel>().variants.len(), 2);
        level.press_item("level_variant.open", 7);
        assert_eq!(level.world.scene_name, name);
        level.press_item("level_variant.open", 1);
        assert_eq!(level.world.scene_name, format!("{name}_night"));
        assert!(level.only::<LevelVariants>().opened);
        level.press_item("level_variant.open", 0);
        assert_eq!(level.world.scene_name, name);
    }
}

#[test]
fn a_level_that_is_only_looked_at_is_not_played() {
    let level = Level::start("smoke");
    let state = level.shown::<GameState>();
    assert!(state.is_in(PlayState::Viewing));
    assert_eq!(
        state.screen_of(state_name(PlayState::Viewing)),
        None,
        "it has no HUD"
    );
}
