use plana_world::{Reflect, Resource};

use crate::context::EditorContext;
use crate::fields::EditorFieldItem;
use crate::panel::{Panel, PanelAction};

/// What the Details page shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct EditorDetails {
    pub title: String,
    pub note: String,
    pub can_add: bool,
    pub can_open_prefab: bool,
    pub search: String,
    pub rows: Vec<EditorFieldItem>,
}
#[derive(Default)]
pub struct Details {}
impl Details {
    #[expect(clippy::unused_self, reason = "the page is not ported yet")]
    pub(crate) fn ask_for_component(&mut self, _cx: &mut EditorContext) {}
}
impl Panel for Details {
    const SCREEN: &'static str = "engine://editor/ui/panels/details.ui.json";
    const PARENT: &'static str = "details";
    type View = EditorDetails;
    const ACTIONS: &'static [(&'static str, PanelAction<Self>)] = &[
        ("editor.add_component", |_, _, _| {}),
        ("editor.details_search", |_, _, _| {}),
        ("editor.open_prefab", |_, _, _| {}),
    ];
    fn update(&mut self, _cx: &mut EditorContext) {}
}
