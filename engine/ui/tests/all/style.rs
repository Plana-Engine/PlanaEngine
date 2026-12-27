use plana_core::json::Json;
use plana_core::math::{Vec2, Vec4};
use plana_ui::UiPurpose;
use plana_ui::style::{UiButtonState, UiStyles};
use plana_ui::values::UiTextArgs;

use crate::support::{TestUi, id, json};

const ENGINE_STYLES: &str = r#"{
  "Palette": {"white": [1, 1, 1, 1], "dark": [0.1, 0.1, 0.1, 1]},
  "TextStyles": {"body": {"Color": "white", "SizePixels": 32}, "title": {"Color": "white", "SizePixels": 48}},
  "PanelStyles": {"panel": {"BackgroundColor": "dark"}, "outline": {"BorderColor": "white"}},
  "ButtonStyles": {"button": {
    "Normal": {"Panel": "panel", "Text": "body"}, "Hovered": {"Panel": "outline", "Text": "body"},
    "Pressed": {"Panel": "outline", "Text": "title"}, "Disabled": {"Panel": "panel", "Text": "body"}}}
}"#;
const DARK: Vec4 = Vec4::new(0.1, 0.1, 0.1, 1.0);

fn read_over(files: &[&str], previous: &UiStyles) -> (UiStyles, Vec<String>) {
    let files: Vec<_> = files
        .iter()
        .map(|text| Json::parse(text.as_bytes()).unwrap())
        .collect();
    let (styles, problems) = UiStyles::read(&files, previous);
    let problems = problems.into_iter().map(|error| error.message).collect();
    (styles, problems)
}

#[track_caller]
fn read(files: &[&str]) -> UiStyles {
    let (styles, problems) = read_over(files, &UiStyles::default());
    assert_eq!(problems, [""; 0]);
    styles
}

#[test]
fn palette_colors_resolve_and_the_names_of_the_game_replace_those_of_the_engine() {
    let styles = read(&[
        ENGINE_STYLES,
        r#"{"Palette": {"white": [1, 0.9, 0.8, 1]}, "TextStyles": {"body": {"Color": "dark", "SizePixels": 40}}}"#,
    ]);
    let body = &styles.texts[&id("body")];
    assert_eq!((body.size_pixels, body.color), (40.0, DARK));
    assert_eq!(body.font, plana_ui::style::UiTextStyle::default().font);
    let cream = Vec4::new(1.0, 0.9, 0.8, 1.0);
    assert_eq!(styles.texts[&id("title")].color, cream);
    let outline = &styles.panels[&id("outline")];
    assert_eq!(
        (outline.background, outline.border_color),
        (None, Some(cream))
    );
    let button = &styles.buttons[&id("button")];
    assert_eq!(button.look(UiButtonState::Pressed).text, id("title"));
    assert_eq!(button.look(UiButtonState::Hovered).panel, id("outline"));
}

#[test]
fn a_wrong_style_file_is_refused_with_the_reason() {
    for (file, reason) in [
        ("[1]", "one JSON object"),
        (r#"{"Colors": {}}"#, "unknown key 'Colors'"),
        (r#"{"Palette": {"a": [1, 2]}}"#, "palette 'a'"),
        (
            r#"{"TextStyles": {"a": {"SizePixels": 10}}}"#,
            "TextStyles.a.Color: is required",
        ),
        (
            r#"{"PanelStyles": {"a": {"BackgroundColor": "red"}}}"#,
            "'red' is not a palette color",
        ),
        (
            r#"{"Palette": {"w": [1, 1, 1, 1]}, "TextStyles": {"a": {"Color": "w", "Size": 10}}}"#,
            "unknown key 'Size'",
        ),
        (
            r#"{"Palette": {"w": [1, 1, 1, 1]}, "TextStyles": {"a": {"Color": "w", "SizePixels": 0}}}"#,
            "above 0",
        ),
        (
            r#"{"Palette": {"w": [1, 1, 1, 1]}, "TextStyles": {"a": {"Color": "w", "OutlinePixels": 2}}}"#,
            "goes with an OutlineColor",
        ),
        (
            r#"{"Palette": {"w": [1, 1, 1, 1]},
                "TextStyles": {"a": {"Color": "w", "SizePixels": 14, "OutlineColor": "w", "OutlinePixels": 3}}}"#,
            "at most a seventh",
        ),
        (
            r#"{"Palette": {"w": [1, 1, 1, 1]}, "PanelStyles": {"a": {"BackgroundEndColor": "w"}}}"#,
            "goes with a BackgroundColor",
        ),
        (
            r#"{"ButtonStyles": {"b": {"Normal": {"Panel": "p", "Text": "t"}}}}"#,
            "'p' is not a panel style",
        ),
    ] {
        let (_, problems) = read_over(&[file], &UiStyles::default());
        assert!(
            problems.iter().any(|problem| problem.contains(reason)),
            "{file}: {problems:?}"
        );
    }
}

#[test]
fn a_button_style_needs_a_look_for_every_state() {
    let half = r#"{"ButtonStyles": {"half": {"Normal": {"Panel": "panel", "Text": "body"}}}}"#;
    let (_, problems) = read_over(&[ENGINE_STYLES, half], &UiStyles::default());
    assert!(
        problems[0].contains("ButtonStyles.half.Hovered"),
        "{problems:?}"
    );
}

#[test]
fn the_click_sound_of_a_button_style_is_a_sound_cue_path() {
    let with_sound = |path: &str| {
        let look = r#"{"Panel": "panel", "Text": "body"}"#;
        format!(
            r#"{{"ButtonStyles": {{"clicky": {{"Normal": {look}, "Hovered": {look}, "Pressed": {look},
                "Disabled": {look}, "ClickSound": "{path}"}}}}}}"#
        )
    };
    let styles = read(&[
        ENGINE_STYLES,
        &with_sound("game://audio/click.soundcue.json"),
    ]);
    let sound = |name| &styles.buttons[&id(name)].click_sound;
    assert_eq!(
        sound("clicky").as_deref(),
        Some("game://audio/click.soundcue.json")
    );
    assert_eq!(sound("button").as_deref(), None);
    let wrong = with_sound("game://audio/click.wav");
    let (_, problems) = read_over(&[ENGINE_STYLES, &wrong], &UiStyles::default());
    assert!(
        problems[0].contains("ButtonStyles.clicky.ClickSound"),
        "{problems:?}"
    );
}

#[test]
fn outlines_and_gradients_read_as_written() {
    let styles = read(&[
        ENGINE_STYLES,
        r#"{"TextStyles": {"loud": {"Color": "white", "SizePixels": 42, "OutlineColor": "dark", "OutlinePixels": 4}},
            "PanelStyles": {"fade": {"BackgroundColor": "dark", "BackgroundEndColor": "white",
                                     "BackgroundDirection": [1, 0]}}}"#,
    ]);
    let loud = &styles.texts[&id("loud")];
    assert_eq!((loud.outline_pixels, loud.outline_color), (4.0, DARK));
    let background = styles.panels[&id("fade")].background.unwrap();
    let gradient = background.gradient.unwrap();
    assert_eq!(gradient.end_color, Vec4::splat(1.0));
    assert_eq!(gradient.direction, Vec2::new(1.0, 0.0));
}

#[test]
fn a_wrong_style_keeps_what_it_was_and_the_others_change() {
    let first = read(&[
        ENGINE_STYLES,
        r#"{"PanelStyles": {"torn": {"BackgroundColor": "white"}}}"#,
    ]);
    let (styles, problems) = read_over(
        &[
            ENGINE_STYLES,
            r#"{"PanelStyles": {"torn": {"BackgroundColor": "whte"}}, "TextStyles": {"body": {"Color": "dark"}}}"#,
        ],
        &first,
    );
    assert_eq!(problems.len(), 1);
    assert_eq!(styles.panels[&id("torn")], first.panels[&id("torn")]);
    assert_eq!(styles.texts[&id("body")].color, DARK);
}

#[test]
fn the_styles_of_controls_name_panel_styles_that_exist() {
    let panels = r#"{"Palette": {"white": [1, 1, 1, 1]}, "PanelStyles": {"box": {"BackgroundColor": "white"}}}"#;
    let styles = read(&[
        panels,
        r#"{"CheckboxStyles": {"check": {"Box": "box", "Check": "box", "BoxSizePixels": 40}},
            "SliderStyles": {"bar": {"Track": "box", "Fill": "box", "Thumb": "box", "ThumbSizePixels": [10, 30]}},
            "ScrollBarStyles": {"bar": {"Track": "box", "Thumb": "box", "ThumbDragged": "box", "WidthPixels": 12,
                                        "MinThumbPixels": 40}}}"#,
    ]);
    assert_eq!(styles.checkboxes[&id("check")].box_size_pixels, 40.0);
    let slider = &styles.sliders[&id("bar")];
    assert_eq!(slider.thumb_size_pixels, Vec2::new(10.0, 30.0));
    let bar = &styles.scroll_bars[&id("bar")];
    assert_eq!([bar.width_pixels, bar.min_thumb_pixels], [12.0, 40.0]);

    for (kind, style, reason) in [
        ("Checkbox", r#""Box": "box", "Check": "missing""#, "missing"),
        ("Slider", r#""Track": "box", "Fill": "box""#, "Thumb"),
        (
            "Slider",
            r#""Track": "box", "Fill": "box", "Thumb": "box", "TrackThicknessPixels": -1"#,
            "TrackThicknessPixels",
        ),
        (
            "ScrollBar",
            r#""Track": "box", "Thumb": "box""#,
            "ThumbDragged",
        ),
        (
            "ScrollBar",
            r#""Track": "box", "Thumb": "box", "ThumbDragged": "missing""#,
            "missing",
        ),
        (
            "ScrollBar",
            r#""Track": "box", "Thumb": "box", "ThumbDragged": "box", "WidthPixels": -1"#,
            "WidthPixels",
        ),
    ] {
        let file = format!(r#"{{"{kind}Styles": {{"wrong": {{{style}}}}}}}"#);
        let (_, problems) = read_over(&[panels, &file], &UiStyles::default());
        assert!(problems[0].contains(reason), "{file}: {problems:?}");
    }
}

const STYLES_OF_ENGINE: &str = "engine://ui/default_styles.json";
const STYLES_OF_GAME: &str = "game://ui/styles.json";

fn styles(test: &TestUi) -> &UiStyles {
    test.ui.world().resource().unwrap()
}
fn body_size(test: &TestUi) -> f32 {
    styles(test).texts[&id("body")].size_pixels
}
fn screen_with_panel(name: &str, style: &str) -> Json {
    json(&format!(
        r#"{{"SchemaVersion": 5, "Screen": "{name}", "Entities": [
            {{"Name": "{name}_box", "Components": {{"Node": {{}}, "Panel": {{"Style": "{style}"}}}}}}]}}"#
    ))
}

#[test]
fn the_style_files_of_the_engine_and_the_game_are_read_again_as_one() {
    let mut test = TestUi::with_files(&[(STYLES_OF_ENGINE, ENGINE_STYLES)]);
    assert_eq!(body_size(&test), 32.0);
    assert_eq!(test.ui.inspect()["TextStyles"].as_u64(), Some(2));

    let small = r#"{"TextStyles": {"body": {"Color": "white", "SizePixels": 20}}}"#;
    test.files.0.set(STYLES_OF_GAME, small);
    assert_eq!(test.ui.load_styles().unwrap(), []);
    assert_eq!(body_size(&test), 20.0);
    test.files.0.set(STYLES_OF_GAME, "{");
    test.ui.load_styles().unwrap_err();
    assert_eq!(body_size(&test), 20.0);
}

#[test]
fn styles_that_an_open_screen_uses_stay() {
    let mut test = TestUi::with_files(&[(STYLES_OF_ENGINE, ENGINE_STYLES)]);
    let screen = screen_with_panel("hud", "outline");
    test.load_json(&screen);
    let without_it = r#"{"Palette": {"w": [1, 1, 1, 1]}, "TextStyles": {"body": {"Color": "w"}}}"#;
    test.files.0.set(STYLES_OF_ENGINE, without_it);
    let error = test.ui.load_styles().unwrap_err();
    assert!(error.message.contains("'outline'"), "{error}");
    assert!(styles(&test).panels.contains_key(&id("outline")));
}

#[test]
fn a_wrong_style_stops_only_the_screens_that_use_it() {
    let mut test = TestUi::with_files(&[(STYLES_OF_ENGINE, ENGINE_STYLES)]);
    let torn = r#"{"PanelStyles": {"torn": {"BackgroundColor": "whte"}}}"#;
    test.files.0.set(STYLES_OF_GAME, torn);
    let problems = test.ui.load_styles().unwrap();
    assert_eq!(problems.len(), 1);
    for part in [STYLES_OF_GAME, "PanelStyles.torn.BackgroundColor", "whte"] {
        assert!(problems[0].message.contains(part), "{problems:?}");
    }
    let whole = screen_with_panel("whole", "panel");
    let using_torn = screen_with_panel("torn", "torn");
    let path = "game://ui/torn.ui.json";
    test.ui
        .open_screen("game://ui/whole.ui.json", &whole, None)
        .unwrap();
    let error = test.ui.open_screen(path, &using_torn, None).unwrap_err();
    assert!(error.message.contains(path), "{error}");
    assert_eq!(test.ui.open_screens().count(), 1);

    test.files
        .0
        .set(STYLES_OF_GAME, torn.replace("whte", "white"));
    assert_eq!(test.ui.load_styles().unwrap(), []);
    test.ui.open_screen(path, &using_torn, None).unwrap();
}

#[test]
fn the_editor_and_a_game_each_add_their_own_styles_and_strings() {
    let body = |size_pixels: u32| {
        format!(
            r#"{{"TextStyles": {{"body": {{"Color": "white", "SizePixels": {size_pixels}}}}}}}"#
        )
    };
    let files = [
        (STYLES_OF_ENGINE, ENGINE_STYLES),
        (STYLES_OF_GAME, &body(20)),
        ("engine://editor/ui/styles.json", &body(14)),
        (
            "engine://localization/engine_ko.json",
            r#"{"menu.file": "파일"}"#,
        ),
        ("game://localization/ko.json", r#"{"menu.file": "게임"}"#),
        (
            "engine://editor/localization/ko.json",
            r#"{"menu.file": "편집"}"#,
        ),
    ];
    for (purpose, size_pixels, file_menu) in [
        (UiPurpose::Runtime, 20.0, "게임"),
        (UiPurpose::Editor, 14.0, "편집"),
    ] {
        let mut test = TestUi::with(&files, |config| {
            config.purpose = purpose;
            config.default_language = "ko".to_owned();
        });
        test.ui.set_language("ko").unwrap();
        assert_eq!(body_size(&test), size_pixels);
        let shown = test.ui.text(id("menu.file"), &UiTextArgs::default());
        assert_eq!(shown, file_menu);
    }
}

#[test]
fn a_panel_without_its_style_is_not_drawn() {
    let mut test = TestUi::new();
    let panel = test.spawn(r#"{"Node": {}, "Panel": {"Style": "panel"}}"#);
    test.update();
    assert_eq!(test.commands().len(), 1);
    test.set(panel, r#"{"Panel": {"Style": "nothing"}}"#);
    test.update();
    assert_eq!(test.commands().len(), 0);
}
