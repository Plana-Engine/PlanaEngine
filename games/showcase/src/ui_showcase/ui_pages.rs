//! Turns the pages of the level. A page is a camera of the scene with a `UiPage`, which names the screen it opens; the
//! menu lists every page. Adding a page needs no code: put another camera into the scene.

use plana_core::asset_path::UiScreenPath;
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::player::{PlayerInputs, Players};
use plana_gameplay::ui::{CloseScreenRequest, OpenScreenRequest, UiActionMessage};
use plana_world::components::Camera;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Messages, Res, ResMut, Sender};
use plana_world::{Component, Reflect, Resource, SystemParam};

const NEXT_PAGE: &str = "ui_showcase.next_page";
const PREVIOUS_PAGE: &str = "ui_showcase.previous_page";
const CHOOSE_PAGE: &str = "ui_showcase.choose_page";
const OPEN_MENU: &str = "ui_showcase.open_menu";
const CLOSE_MENU: &str = "ui_showcase.close_menu";

/// UI showcase: opens a screen and films it from this camera
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct UiPage {
    /// Place in the level, from 0
    pub order: u32,
    /// The look the page is an example of: its text is the key style.<Style>
    pub style: StringId,
    /// Its text is the key page.<Title>
    pub title: StringId,
    pub screen: UiScreenPath,
}

/// UI showcase: a page in the menu
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct UiPageItem {
    pub style_key: String,
    pub title_key: String,
    pub number: String,
    pub current: bool,
}

/// UI showcase: the page shown and the list of all pages
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct UiPages {
    #[field(transient, read_only)]
    pub page: u32,
    #[field(default = true, transient, read_only)]
    pub menu_open: bool,
    /// The page that is open; none while the menu is
    #[field(transient, read_only)]
    pub title: Option<StringId>,
    /// Time since the open page came up
    #[field(transient, read_only)]
    pub open_sec: f32,
    #[field(transient, read_only)]
    pub shown_screen: Option<UiScreenPath>,
    #[field(transient, read_only)]
    pub style_key: String,
    #[field(transient, read_only)]
    pub title_key: String,
    #[field(transient, read_only)]
    pub number: String,
    #[field(transient, read_only)]
    pub page_count: u32,
    #[field(transient, read_only)]
    pub pages: Vec<UiPageItem>,
}

impl UiPages {
    pub fn shows(&self, title: &str) -> bool {
        self.title.is_some_and(|shown| shown.text() == title)
    }

    fn turn(&mut self, count: u32, steps: u32) {
        self.page = (self.page + steps) % count;
        self.menu_open = false;
    }

    /// A menu screen keeps the keyboard to itself, so only the pages that are played take these keys.
    fn apply_keys(&mut self, players: &Players, inputs: &PlayerInputs, count: u32) {
        for (_, player) in players.iter() {
            let input = inputs.for_player(player);
            let is_pressed = |action| input.was_action_pressed(StringId::new(action));
            if is_pressed("menu") {
                self.menu_open = true;
            } else if is_pressed("next_page") {
                self.turn(count, 1);
            } else if is_pressed("previous_page") {
                self.turn(count, count - 1);
            }
        }
    }

    fn apply_actions(&mut self, actions: &[UiActionMessage], count: u32) {
        for message in actions {
            match (message.action.text(), message.row.map(|row| row.item)) {
                (NEXT_PAGE, _) => self.turn(count, 1),
                (PREVIOUS_PAGE, _) => self.turn(count, count - 1),
                (CHOOSE_PAGE, Some(page)) if page < count => {
                    self.page = page;
                    self.menu_open = false;
                }
                (OPEN_MENU, _) => self.menu_open = true,
                (CLOSE_MENU, _) => self.menu_open = false,
                _ => {}
            }
        }
    }

    fn describe(&mut self, pages: &[(&UiPage, &mut Camera)]) {
        let items = (0..).zip(pages);
        self.pages = items
            .map(|(index, (page, _))| UiPageItem {
                style_key: format!("style.{}", page.style),
                title_key: format!("page.{}", page.title),
                number: format!("{:02}", index + 1),
                current: index == self.page,
            })
            .collect();
        let current = &self.pages[self.page as usize];
        self.style_key.clone_from(&current.style_key);
        self.title_key.clone_from(&current.title_key);
        self.number.clone_from(&current.number);
    }
}

#[derive(SystemParam)]
pub(super) struct Screens<'w> {
    opened: Sender<'w, OpenScreenRequest>,
    closed: Sender<'w, CloseScreenRequest>,
}

impl Screens<'_> {
    /// The bar opens last so that its buttons work over a page that is a menu.
    fn change(&mut self, from: Option<&UiScreenPath>, to: &UiScreenPath) {
        let bar = page_bar();
        if let Some(path) = from {
            self.closed.send(CloseScreenRequest { path: path.clone() });
            if *path != menu() {
                self.closed.send(CloseScreenRequest { path: bar.clone() });
            }
        }
        self.opened.send(OpenScreenRequest { path: to.clone() });
        if *to != menu() {
            self.opened.send(OpenScreenRequest { path: bar });
        }
    }
}

fn menu() -> UiScreenPath {
    UiScreenPath::from_text("game://ui/ui_showcase/menu.ui.json")
}
fn page_bar() -> UiScreenPath {
    UiScreenPath::from_text("game://ui/ui_showcase/page_bar.ui.json")
}

pub(super) fn turn_page(
    actions: Messages<UiActionMessage>,
    players: Players,
    inputs: Res<PlayerInputs>,
    time: Res<FixedTime>,
    mut pages: Query<(&UiPage, &mut Camera)>,
    mut shown: ResMut<UiPages>,
    mut screens: Screens,
) {
    let mut pages: Vec<_> = pages.iter_mut().collect();
    if pages.is_empty() {
        return;
    }
    pages.sort_by_key(|(page, _)| page.order);
    let count = pages.len() as u32;
    shown.page_count = count;
    shown.page = shown.page.min(count - 1);
    shown.apply_keys(&players, &inputs, count);
    shown.apply_actions(&actions, count);
    shown.describe(&pages);

    for (index, (_, camera)) in (0..).zip(&mut pages) {
        camera.is_active = index == shown.page;
    }
    let page = pages[shown.page as usize].0;
    let screen = if shown.menu_open {
        shown.title = None;
        menu()
    } else {
        shown.title = Some(page.title);
        page.screen.clone()
    };
    if shown.shown_screen.as_ref() == Some(&screen) {
        shown.open_sec += time.delta_sec;
    } else {
        screens.change(shown.shown_screen.as_ref(), &screen);
        shown.shown_screen = Some(screen);
        shown.open_sec = 0.0;
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<UiPage>();
    types.resource::<UiPages>();
    for action in [NEXT_PAGE, PREVIOUS_PAGE, CHOOSE_PAGE, OPEN_MENU, CLOSE_MENU] {
        types.ui_action(action);
    }
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, turn_page);
}
