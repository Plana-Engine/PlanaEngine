//! The ViewModel of the menu and the bar of the pages: what the buttons do and the values that are shown. The Model is
//! `ui_pages`.

use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Reflect, ViewModel};

use super::ui_pages::{UiPage, UiPages, turn_page};

/// What the player does in the menu and the bar of the pages.
#[derive(Clone, Debug, UiActions)]
pub enum PageAction {
    Next,
    Previous,
    Choose(UiRowPlace),
    OpenMenu,
    CloseMenu,
}

fn use_page_buttons(
    actions: Actions<PageAction>,
    pages: Query<&UiPage>,
    mut shown: ResMut<UiPages>,
) {
    let count = pages.iter().count() as u32;
    for action in actions.iter().filter(|_| count > 0) {
        match action {
            PageAction::Next => shown.turn(count, 1),
            PageAction::Previous => shown.turn(count, count - 1),
            PageAction::Choose(row) if row.item < count => {
                shown.page = row.item;
                shown.menu_open = false;
            }
            PageAction::Choose(_) => {}
            PageAction::OpenMenu => shown.menu_open = true,
            PageAction::CloseMenu => shown.menu_open = false,
        }
    }
}

/// UI showcase: a page in the menu
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct UiPageItem {
    pub style_key: String,
    pub title_key: String,
    pub number: String,
    pub selected: bool,
}

/// UI showcase: the page shown and the list of all pages
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct UiPagesViewModel {
    pub style_key: String,
    pub title_key: String,
    pub number: String,
    pub pages: Vec<UiPageItem>,
}

fn ui_pages_view_model(pages: Query<&UiPage>, shown: Res<UiPages>) -> UiPagesViewModel {
    let mut pages: Vec<_> = pages.iter().collect();
    pages.sort_by_key(|page| page.order);
    let items = (0..).zip(pages).map(|(index, page)| UiPageItem {
        style_key: format!("style.{}", page.style),
        title_key: format!("page.{}", page.title),
        number: format!("{:02}", index + 1),
        selected: index == shown.page,
    });
    let pages: Vec<_> = items.collect();
    let selected = pages.iter().find(|page| page.selected).cloned();
    let selected = selected.unwrap_or_default();
    UiPagesViewModel {
        style_key: selected.style_key,
        title_key: selected.title_key,
        number: selected.number,
        pages,
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.ui_actions::<PageAction>();
    types.view_model(ui_pages_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, use_page_buttons)
        .before(turn_page);
}
