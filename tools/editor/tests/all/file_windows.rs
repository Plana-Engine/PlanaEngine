use std::path::PathBuf;

use plana_editor::file_windows::file_window_arguments;

use crate::yard::{LAMP, Yard, yard};

impl Yard {
    fn open_path(&self) -> Option<&str> {
        self.commands.runtime().scene_path()
    }
}

#[test]
fn a_file_window_has_the_content_of_this_editor_but_its_own_size_and_port() {
    let yard = Yard::with_files(&[(crate::yard::YARD, &yard())], |config| {
        config.platform.window.maximized = true;
    });
    let arguments = file_window_arguments(yard.commands.runtime(), LAMP);
    let texts: Vec<_> = arguments
        .iter()
        .map(|argument| argument.to_str().unwrap())
        .collect();
    let value_after = |option| {
        let place = texts.iter().position(|text| *text == option);
        texts[place.unwrap() + 1]
    };
    assert_eq!(value_after("--scene"), LAMP);
    assert_eq!(
        PathBuf::from(value_after("--game-content-root")),
        yard.folder.path().join("game")
    );
    for left in ["--maximized", "--agent-port"] {
        assert!(!texts.contains(&left));
    }
}

#[test]
fn a_prefab_that_another_window_has_open_is_closed_again() {
    let mut first = Yard::new();
    first.open(LAMP);
    assert_eq!(first.open_path(), Some(LAMP));

    let game = first.folder.path().join("game");
    let mut second = Yard::with_files(&[(crate::yard::YARD, &yard())], |config| {
        config.files.game_content_root = Some(game);
    });
    second.open(LAMP);
    assert_eq!(second.open_path(), None);
    assert!(
        second.status().contains("already open"),
        "{}",
        second.status()
    );

    first.open(crate::yard::YARD);
    second.open(LAMP);
    assert_eq!(second.open_path(), Some(LAMP));
}

/// The program is a script, which Windows cannot start.
#[cfg(unix)]
mod launches {
    use std::fs;
    use std::os::unix::fs::PermissionsExt as _;
    use std::path::PathBuf;

    use plana_editor::{EditorOptions, ProgramStart, RunningEditor};

    use crate::yard::{FIRST_LAMP, LAMP, Yard};

    impl Yard {
        /// Starts the Editor again, which opens files in windows of this program.
        fn with_program(mut self, program: PathBuf) -> Self {
            self.editor.stop(&mut self.commands);
            let options = EditorOptions {
                starts_paused: true,
                start: Some(ProgramStart {
                    program,
                    ..ProgramStart::default()
                }),
                ..EditorOptions::default()
            };
            self.editor = RunningEditor::start(&mut self.commands, options).unwrap();
            self.step(2);
            self
        }
    }

    #[test]
    fn a_double_click_on_a_prefab_opens_it_in_one_window() {
        let mut yard = Yard::new();
        let script = yard.folder.path().join("editor.sh");
        let opened = yard.folder.path().join("opened.txt");
        let text = format!("#!/bin/sh\necho \"$*\" >> '{}'\n", opened.display());
        fs::write(&script, text).unwrap();
        fs::set_permissions(&script, fs::Permissions::from_mode(0o700)).unwrap();
        yard = yard.with_program(script);
        yard.open_content_browser();
        let tile = yard.tile(LAMP);

        yard.click_at(tile, &[]);
        yard.step(60);
        yard.click_at(tile, &[]);
        assert!(!opened.exists());
        yard.click_at(tile, &[]);
        yard.wait_until(|_| opened.exists());
        assert!(yard.content().status.contains("lamp"));

        yard.click_at(tile, &[]);
        yard.click_at(tile, &[]);
        assert!(
            yard.status().contains("already opening"),
            "{}",
            yard.status()
        );
        yard.select(&[FIRST_LAMP]);
        yard.click("open_prefab");
        assert!(
            yard.status().contains("already opening"),
            "{}",
            yard.status()
        );
        let launched = fs::read_to_string(&opened).unwrap();
        assert!(launched.contains(LAMP));
        assert_eq!(launched.lines().count(), 1);

        // The new window never loads its file.
        yard.step(16 * 60);
        assert!(yard.status().contains("did not open"), "{}", yard.status());
    }
}
