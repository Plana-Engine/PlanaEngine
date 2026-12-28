//! A panel: a screen, what the screen shows and what answers its actions.

use plana_core::string_id::StringId;
use plana_ui::resources::UiRequestedAction;
use plana_world::world::GameResource;

use crate::context::EditorContext;
use crate::shell::PanelScreen;

/// What answers an action that a screen asks for.
pub type PanelAction<P> = fn(&mut P, &mut EditorContext, &UiRequestedAction);

pub trait Panel: 'static {
    /// The file under engine://editor/ui/panels/.
    const SCREEN: &'static str;
    /// The node of the shell that the file's outermost nodes go into.
    const PARENT: &'static str;
    /// What the screen binds to.
    type View: GameResource;
    /// A screen that names an action that nobody answers does not open.
    const ACTIONS: &'static [(&'static str, PanelAction<Self>)];
    /// The list whose rows are fields; their actions come to `run_row_action`.
    const FIELD_LIST: Option<&'static str> = None;

    /// In every frame, before the view shows.
    fn update(&mut self, cx: &mut EditorContext);

    fn run_row_action(&mut self, _cx: &mut EditorContext, _asked: &UiRequestedAction) {}
}

pub(crate) trait AnyPanel {
    fn action_names(&self) -> Vec<StringId>;
    /// Returns whether the action is one of this panel's.
    fn run_action(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) -> bool;
    /// Returns whether the list of the action is this panel's.
    fn run_field_action(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) -> bool;
    fn update_view(&mut self, cx: &mut EditorContext);
}

impl<P: Panel> AnyPanel for P {
    fn action_names(&self) -> Vec<StringId> {
        let names = P::ACTIONS.iter().map(|(name, _)| StringId::new(name));
        names.collect()
    }
    fn run_action(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) -> bool {
        let name = asked.action.text();
        let Some((_, answer)) = P::ACTIONS.iter().find(|(known, _)| *known == name) else {
            return false;
        };
        answer(self, cx, asked);
        true
    }
    fn run_field_action(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) -> bool {
        let is_own = asked
            .row
            .is_some_and(|row| row.list.is_some() && row.list == P::FIELD_LIST.map(StringId::new));
        if is_own {
            self.run_row_action(cx, asked);
        }
        is_own
    }
    fn update_view(&mut self, cx: &mut EditorContext) {
        self.update(cx);
    }
}

pub(crate) const fn screen_of<P: Panel>() -> PanelScreen {
    PanelScreen {
        file: P::SCREEN,
        parent: P::PARENT,
        register_view: |views| views.register_game_resource::<P::View>(),
    }
}
