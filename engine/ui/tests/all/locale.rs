//! Which language the texts show.

use std::rc::Rc;

use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::logging;
use plana_platform::files::Files;
use plana_ui::components::TextRuntime;
use plana_ui::{UiLanguageSource, UiWorld, UiWorldConfig, pick_start_language};

use plana_world::entity::EntityId;

use crate::support::TestUi;

const TABLES: [(&str, &str); 4] = [
    (
        "engine://localization/engine_ko.json",
        r#"{"menu.start": "시작", "menu.quit": "끝내기", "hud.ammo": "탄약 {ammo}"}"#,
    ),
    (
        "game://localization/ko.json",
        r#"{"menu.quit": "그만하기", "game.title": "숲의 노래"}"#,
    ),
    (
        "engine://localization/engine_en.json",
        r#"{"menu.start": "Start", "hud.ammo": "Ammo {ammo}"}"#,
    ),
    (
        "game://localization/en.json",
        r#"{"game.title": "Song of the Forest"}"#,
    ),
];

/// Korean is the default language.
struct Locale {
    test: TestUi,
    root: EntityId,
}

impl Locale {
    fn new(language: &str) -> Self {
        let mut test = TestUi::with(&TABLES, |config| config.default_language = "ko".to_owned());
        test.ui.set_language(language).unwrap();
        let root =
            test.spawn(r#"{"Node": {"FlexDirection": "Column", "AlignItems": "FlexStart"}}"#);
        Self { test, root }
    }
    fn add(&mut self, key: &str) -> EntityId {
        let components =
            format!(r#"{{"Node": {{}}, "Text": {{"Key": "{key}", "Style": "body"}}}}"#);
        self.test.spawn_in(self.root, &components)
    }
    fn set_file(&self, path: &str, text: &str) {
        self.test.files.0.set(path, text);
    }
    fn text(&self, text: EntityId) -> &TextRuntime {
        self.test.text(text)
    }
    fn string(&self, text: EntityId) -> &str {
        &self.text(text).string
    }
}

#[test]
fn a_string_table_changed_on_disk_shows_once_its_language_is_read_again() {
    let mut locale = Locale::new("en");
    let title = locale.add("game.title");
    locale.test.update();
    assert_eq!(locale.string(title), "Song of the Forest");

    let table = r#"{"game.title": "Forest Song"}"#;
    locale.set_file("game://localization/en.json", table);
    locale.test.ui.reload_language().unwrap();
    locale.test.update();
    assert_eq!(locale.string(title), "Forest Song");
}

#[test]
fn a_new_language_changes_every_text_and_the_default_one_fills_its_gaps() {
    let mut locale = Locale::new("ko");
    let [start, quit, title, ammo] =
        ["menu.start", "menu.quit", "game.title", "hud.ammo"].map(|key| locale.add(key));
    let args = r#"{"Text": {"Args": {"ammo": 12}}}"#;
    locale.test.set(ammo, args);
    locale.test.update();
    let shown =
        |locale: &Locale| [start, quit, title, ammo].map(|text| locale.string(text).to_owned());
    let korean = ["시작", "그만하기", "숲의 노래", "탄약 12"];
    assert_eq!(shown(&locale), korean);
    let korean_letters = locale.text(title).glyphs.len();

    locale.test.ui.set_language("en").unwrap();
    locale.test.update();
    let english = ["Start", "그만하기", "Song of the Forest", "Ammo 12"];
    assert_eq!(shown(&locale), english);
    assert!(locale.text(title).glyphs.len() > korean_letters);
    let inspected = locale.test.ui.inspect();
    assert_eq!(inspected.get("Language").as_str(), Some("en"));
    assert_eq!(inspected.get("DefaultLanguage").as_str(), Some("ko"));

    locale.test.ui.set_language("ko").unwrap();
    locale.test.update();
    assert_eq!(shown(&locale), korean);
    assert_eq!(locale.text(title).glyphs.len(), korean_letters);
}

#[test]
fn a_key_without_a_string_shows_itself_and_is_reported_once() {
    let mut locale = Locale::new("ko");
    let empty = locale.add("");
    let ((), lines) = logging::capture(|| locale.test.update());
    assert_eq!(locale.string(empty), "");
    assert_eq!(lines, []);

    let missing = locale.add("menu.options");
    let ((), lines) = logging::capture(|| {
        locale.test.update();
        locale.test.ui.set_language("en").unwrap();
        locale.test.update();
        locale.test.ui.set_pseudo_localized(true);
        locale.test.update();
    });
    assert_eq!(lines.len(), 1, "{lines:?}");
    assert!(lines[0].1.contains("'menu.options' has no string"));
    assert_eq!(locale.string(missing), "[menu.options~~~]");
    assert_eq!(locale.string(empty), "");
}

#[test]
fn a_language_that_does_not_load_is_refused_and_the_shown_one_stays() {
    let mut locale = Locale::new("ko");
    let start = locale.add("menu.start");
    for (path, table) in [
        (
            "engine://localization/engine_fr.json",
            r#"{"menu.start": 1}"#,
        ),
        ("engine://localization/engine_de.json", r#"{"menu.start": "#),
        ("game://localization/ja.json", r#"["menu.start"]"#),
    ] {
        locale.set_file(path, table);
    }
    for (language, code, reason) in [
        (
            "fr",
            ErrorCode::InvalidData,
            "engine://localization/engine_fr.json",
        ),
        (
            "de",
            ErrorCode::InvalidData,
            "engine://localization/engine_de.json",
        ),
        ("ja", ErrorCode::InvalidData, "game://localization/ja.json"),
        ("es", ErrorCode::NotFound, "no string table"),
        ("../ko", ErrorCode::InvalidData, "not a language code"),
        ("KO", ErrorCode::InvalidData, "not a language code"),
        ("", ErrorCode::InvalidData, "not a language code"),
    ] {
        let error = locale.test.ui.set_language(language).unwrap_err();
        assert_eq!(error.code, code, "{language}: {error}");
        assert!(error.message.contains(reason), "{language}: {error}");
    }
    // The default language has to load too.
    locale.set_file("game://localization/ko.json", "{");
    let error = locale.test.ui.set_language("en").unwrap_err();
    assert!(error.message.contains("default language"), "{error}");

    locale.test.update();
    assert_eq!(locale.string(start), "시작");
}

#[test]
fn a_table_that_cannot_be_read_is_not_taken_for_a_missing_one() {
    struct Unreadable;
    impl Files for Unreadable {
        fn read(&self, path: &str) -> Result<Vec<u8>> {
            let problem = format!("'{path}' could not be read");
            Err(Error::new(ErrorCode::IoFailed, problem))
        }
        fn write(&self, _: &str, _: &str) -> Result<()> {
            unreachable!()
        }
        fn list(&self, _: &str, _: &str) -> Vec<String> {
            Vec::new()
        }
    }
    let mut config = UiWorldConfig::new(Rc::new(Unreadable));
    config.default_language = "ko".to_owned();
    let mut ui = UiWorld::new(config).unwrap();
    assert_eq!(ui.set_language("ko").unwrap_err().code, ErrorCode::IoFailed);
}

#[test]
fn a_ui_without_a_default_language_takes_none() {
    let mut test = TestUi::with_files(&TABLES);
    let error = test.ui.set_language("ko").unwrap_err();
    assert!(error.message.contains("no default language"), "{error}");
}

#[test]
fn pseudo_localization_makes_every_string_longer_and_puts_it_in_brackets() {
    let mut locale = Locale::new("en");
    let title = locale.add("game.title");
    let ammo = locale.add("hud.ammo");
    let args = r#"{"Text": {"Args": {"ammo": 7}}}"#;
    locale.test.set(ammo, args);
    let korean = locale.add("menu.quit");
    locale.test.update();
    let plain_letters = locale.text(title).glyphs.len();

    locale.test.ui.set_pseudo_localized(true);
    assert_eq!(
        locale.test.ui.inspect().get("PseudoLocalized"),
        &Json::Bool(true)
    );
    locale.test.update();
    assert_eq!(locale.string(title), "[Song of the Forest~~~~~~]");
    assert_eq!(locale.string(ammo), "[Ammo 7~]");
    assert_eq!(locale.string(korean), "[그만하기]");
    assert!(locale.text(title).glyphs.len() > plain_letters);

    locale.test.ui.set_pseudo_localized(false);
    locale.test.update();
    assert_eq!(locale.string(title), "Song of the Forest");
}

#[test]
fn a_game_starts_in_the_chosen_language_or_else_in_that_of_the_os_or_else_in_the_default() {
    let supported = ["ko", "en", "pt-br"].map(str::to_owned);
    for (chosen, of_os, language, source) in [
        (Some("en"), &["ko-kr"][..], "en", UiLanguageSource::Chosen),
        (
            Some("fr"),
            &["fr-fr", "en-us", "ko-kr"],
            "en",
            UiLanguageSource::Os,
        ),
        (None, &["pt-br"], "pt-br", UiLanguageSource::Os),
        (None, &["fr-fr", "de"], "ko", UiLanguageSource::Default),
        (None, &[], "ko", UiLanguageSource::Default),
    ] {
        let of_os: Vec<_> = of_os.iter().map(|&code| code.to_owned()).collect();
        let picked = pick_start_language(chosen, &of_os, &supported, "ko");
        assert_eq!(picked, (language, source), "{chosen:?} {of_os:?}");
    }
}
