//! Every panel of the Editor. To add one:
//! 1. Write `<name>.rs` with a struct for what the panel remembers and a resource `Editor<Name>` for what it shows.
//!    The fields of the resource are what its screen `engine://editor/ui/panels/<name>.ui.json` binds.
//! 2. Implement `Panel`: `update` fills the resource in every frame, and `ACTIONS` answer the screen's buttons. Every
//!    edit goes through `EditorContext::invoke` or `run`, so that a person and an agent do the same thing.
//! 3. Add a line to `panels!` below, and take the names it answers out of `waiting.rs`.
//!
//! A row of the panel in a menu, and a key, name a `ShortcutCommand`, which `commands::run_command` runs.

mod ai_chat;
mod changes;
mod content_browser;
pub(crate) mod details;
mod dialog;
pub(crate) mod environment_mixer;
mod help;
mod outliner;
mod output_log;
mod performance;
mod preferences;
pub(crate) mod project_settings;
mod timeline;
mod value_editor;

pub(crate) use ai_chat::CHAT_ROWS;
pub use ai_chat::{
    AiChat, CHAT_SESSION, ChatFolder, ChatOptions, EditorChat, EditorChatItem, ReplyUndo,
    SHOWN_ROWS, UndoneReply,
};
pub use changes::{Changes, EditorChanges};
pub use content_browser::{ContentBrowser, EditorContent, EditorContentItem};
pub use details::{Details, EditorDetails};
pub use dialog::DialogPanel;
pub use environment_mixer::{EditorEnvironmentMixer, EnvironmentMixer};
pub use help::{EditorHelp, HelpWindow};
pub use outliner::{EditorEntityItem, EditorOutliner, Outliner};
pub(crate) use output_log::LOG_ROWS;
pub use output_log::{EditorOutputLog, OutputLog};
pub use performance::{EditorBarItem, EditorProfiler, Performance};
pub use preferences::{EditorKeyItem, EditorPreferences, PreferencesWindow};
pub use project_settings::{EditorProjectSettings, ProjectSettings};
pub use timeline::{EditorTimeline, Timeline};
pub use value_editor::{EditorValue, ValueEditor};

use crate::panel::{AnyPanel, screen_of};
use crate::shell::PanelScreen;

/// What the rows under `engine://editor/ui/field_rows/` ask for. The panel whose `FIELD_LIST` they are in answers.
pub(crate) const FIELD_ACTIONS: [&str; 23] = [
    "editor.field_bool",
    "editor.field_button",
    "editor.field_drag",
    "editor.field_drag_w",
    "editor.field_drag_x",
    "editor.field_drag_y",
    "editor.field_drag_z",
    "editor.field_drop",
    "editor.field_enum",
    "editor.field_header",
    "editor.field_key_add",
    "editor.field_open",
    "editor.field_pick",
    "editor.field_pick_in_viewport",
    "editor.field_remove",
    "editor.field_reset",
    "editor.field_set",
    "editor.field_slider",
    "editor.field_text",
    "editor.field_w",
    "editor.field_x",
    "editor.field_y",
    "editor.field_z",
];

macro_rules! panels {
    ($($name:ident: $panel:ty,)*) => {
        #[derive(Default)]
        pub struct Panels {
            $(pub $name: $panel,)*
        }

        impl Panels {
            pub(crate) const SCREENS: &[PanelScreen] = &[$(screen_of::<$panel>()),*];

            pub(crate) fn all(&mut self) -> Vec<&mut dyn AnyPanel> {
                vec![$(&mut self.$name),*]
            }
        }
    };
}

// A later one is drawn over an earlier one in the same place.
panels! {
    outliner: Outliner,
    details: Details,
    content_browser: ContentBrowser,
    changes: Changes,
    ai_chat: AiChat,
    output_log: OutputLog,
    timeline: Timeline,
    performance: Performance,
    environment_mixer: EnvironmentMixer,
    preferences: PreferencesWindow,
    project_settings: ProjectSettings,
    value_editor: ValueEditor,
    help: HelpWindow,
    dialog: DialogPanel,
}
