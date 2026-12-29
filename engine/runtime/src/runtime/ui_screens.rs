//! Which UI screens are open, and the files of the UI while they change.

use log::error;
use plana_core::error::{Error, Result, ResultContext};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_gameplay::ui::{CloseScreenRequest, OpenScreenRequest};
use plana_ui::{UiPurpose, list_string_tables, list_style_files};

use super::Runtime;
use super::ui::GameUi;

impl GameUi {
    pub fn copy_open_screens(&self) -> Vec<String> {
        self.world.open_screens().map(str::to_owned).collect()
    }
}

impl Runtime {
    pub fn open_screens(&self) -> Vec<&str> {
        self.ui.world.open_screens().collect()
    }

    fn read_screen_file(&mut self, path: &str) -> Result<Json> {
        self.content.watch(&self.files, path);
        self.files.read_json(path).context("UI screen")
    }

    /// Shows this screen alone.
    pub fn load_ui_screen(&mut self, path: &str) -> Result<()> {
        let file = self.read_screen_file(path)?;
        self.ui.world.load_screen(path, &file, Some(&self.world))?;
        self.watch_templates();
        Ok(())
    }

    fn watch_templates(&mut self) {
        for path in self.ui.world.template_paths() {
            self.content.watch(&self.files, path);
        }
    }

    fn reload_screen(&mut self, path: &str, file: &Json) -> Result<()> {
        self.ui.world.reload_screen(path, file, Some(&self.world))?;
        self.watch_templates();
        Ok(())
    }

    /// A screen reads its templates again with itself.
    fn reload_screens(&mut self, paths: &[String]) -> Result<()> {
        paths.iter().try_for_each(|path| {
            let file = self.files.read_json(path).context("UI screen")?;
            self.reload_screen(path, &file)
        })
    }

    pub(super) fn open_screen(&mut self, path: &str) -> Result<()> {
        if self.ui.world.is_screen_open(path) {
            return Ok(());
        }
        let file = self.read_screen_file(path)?;
        self.ui.world.open_screen(path, &file, Some(&self.world))?;
        self.watch_templates();
        Ok(())
    }

    pub(super) fn change_screens(
        &mut self,
        closed: &[CloseScreenRequest],
        opened: &[OpenScreenRequest],
    ) {
        for request in closed {
            if let Err(problem) = self.ui.world.close_screen(request.path.as_str()) {
                error!("CloseScreenRequest failed: {}", problem.message);
            }
        }
        for request in opened {
            if let Err(problem) = self.open_screen(request.path.as_str()) {
                error!("OpenScreenRequest failed: {}", problem.message);
            }
        }
    }

    /// Of a replay, a keyframe or a Fast Restart.
    pub(super) fn restore_screens(&mut self, paths: &[String]) -> Result<()> {
        if self.open_screens() == paths {
            return Ok(());
        }
        self.ui.world.clear_screens();
        paths.iter().try_for_each(|path| self.open_screen(path))
    }

    /// A screen given at the start stays: no game is there to open it again.
    pub(super) fn reset_ui(&mut self) {
        self.ui.drop_input(&mut self.platform);
        if self.config.ui.screen.is_none() {
            self.ui.world.clear_screens();
        }
    }

    pub(super) fn watch_ui_files(&mut self) {
        for path in list_style_files(UiPurpose::Runtime) {
            self.content.watch(&self.files, path);
        }
        for language in &self.config.ui.languages {
            for path in list_string_tables(UiPurpose::Runtime, language) {
                self.content.watch(&self.files, &path);
            }
        }
    }

    /// Returns what the file is; `None` when it is none of the UI's.
    pub(super) fn reload_ui_file(
        &mut self,
        path: &str,
        root: &Json,
    ) -> Option<(&'static str, Result<()>)> {
        let ui = &mut self.ui.world;
        if list_style_files(UiPurpose::Runtime).contains(&path) {
            let loaded = ui.load_styles().and_then(|problems| {
                let problems: Vec<_> = problems.into_iter().map(|error| error.message).collect();
                if problems.is_empty() {
                    Ok(())
                } else {
                    Err(Error::invalid(problems.join("; ")))
                }
            });
            return Some(("UI styles", loaded));
        }
        let is_text = self.config.ui.languages.iter().any(|language| {
            list_string_tables(UiPurpose::Runtime, language)
                .iter()
                .any(|table| table == path)
        });
        if is_text {
            return Some(("UI texts", ui.reload_language()));
        }
        if ui.is_screen_open(path) {
            return Some(("UI screen", self.reload_screen(path, root)));
        }
        let users: Vec<_> = ui.screens_with_template(path).map(str::to_owned).collect();
        (!users.is_empty()).then(|| ("UI list template", self.reload_screens(&users)))
    }
}
