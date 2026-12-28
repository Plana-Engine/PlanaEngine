use fontique::{Collection, CollectionOptions, Script};
use plana_core::ui_draw::{UiQuad, UiShape, UiVertex};
use plana_ui::components::{TextRuntime, UiCaretStop};
use plana_ui::style::UiStyles;
use plana_world::entity::EntityId;

use crate::support::{TestUi, assert_near, json};

struct Texts {
    test: TestUi,
    root: EntityId,
}

impl Texts {
    fn new(strings: &str) -> Self {
        Self::over(TestUi::new(), strings)
    }
    fn over(mut test: TestUi, strings: &str) -> Self {
        let root = test.spawn(
            r#"{"Node": {"width": "100%", "height": "100%", "flex_direction": "Column", "align_items": "FlexStart"}}"#,
        );
        test.set_strings(strings);
        Self { test, root }
    }
    fn add(&mut self, key: &str) -> EntityId {
        self.add_with(key, "{}", "{}")
    }
    fn add_with(&mut self, key: &str, node: &str, layout: &str) -> EntityId {
        self.test.spawn_in(
            self.root,
            &format!(
                r#"{{"Node": {node}, "Text": {{"key": "{key}", "style": "body"}}, "TextLayout": {layout}}}"#
            ),
        )
    }
    fn add_wide(&mut self, key: &str, width_pixels: f32, layout: &str) -> EntityId {
        self.add_with(key, &format!(r#"{{"width": "{width_pixels}px"}}"#), layout)
    }
    /// Lays the texts out and returns this one.
    fn shown(&mut self, text: EntityId) -> TextRuntime {
        self.test.update();
        self.test.text(text).clone()
    }
}

fn leftmost(text: &TextRuntime) -> f32 {
    let lefts = text.glyphs.iter().map(|glyph| glyph.min.x);
    lefts.fold(f32::MAX, f32::min)
}
fn rightmost(text: &TextRuntime) -> f32 {
    let rights = text.glyphs.iter().map(|glyph| glyph.min.x + glyph.size.x);
    rights.fold(f32::MIN, f32::max)
}

#[test]
fn a_text_fills_the_string_of_its_key_with_its_arguments() {
    let mut texts =
        Texts::new(r#"{"hud.ammo": "탄약 {ammo} / {max}", "hud.unknown": "{missing} 남음"}"#);
    let ammo = texts.add("hud.ammo");
    let args = r#"{"Text": {"args": {"ammo": 12, "max": 30}}}"#;
    texts.test.set(ammo, args);
    let unknown = texts.add("hud.unknown");
    let missing = texts.add("hud.not_in_table");
    texts.test.update();
    assert_eq!(texts.test.text(ammo).string, "탄약 12 / 30");
    assert_eq!(texts.test.text(unknown).string, "{missing} 남음");
    assert_eq!(texts.test.text(missing).string, "hud.not_in_table");

    let args = r#"{"Text": {"args": {"ammo": 11, "max": 30}}}"#;
    texts.test.set(ammo, args);
    assert_eq!(texts.shown(ammo).string, "탄약 11 / 30");
}

const LONG: &str = r#"{"line": "PlanaEngine 엔진 2026",
    "long": "한글 English 섞인 긴 문장은 상자 너비에서 줄을 바꾼다 12345"}"#;

#[test]
fn a_node_is_as_large_as_its_text_and_a_narrower_one_wraps_it() {
    let mut texts = Texts::new(LONG);
    let line = texts.add("line");
    let long = texts.add_wide("long", 240.0, "{}");
    texts.test.update();
    let one = texts.test.text(line);
    let [_, _, width, height] = texts.test.area(line);
    assert_eq!((one.line_count, one.glyphs.len()), (1, 17));
    assert_near(one.size_pixels.y, 40.0);
    assert!((one.size_pixels.x..=one.size_pixels.x + 1.0).contains(&width));
    assert_near(height, 40.0);

    let wrapped = texts.test.text(long);
    assert!(wrapped.line_count >= 3);
    assert!(wrapped.size_pixels.x <= 241.0);
    let lines_height = 40.0 * wrapped.line_count as f32;
    assert_near(texts.test.area(long)[3], lines_height);
    assert!(leftmost(wrapped) >= -6.0);
    assert!(rightmost(wrapped) <= 247.0);
    for glyph in &wrapped.glyphs {
        assert!(glyph.uv_min.x >= 0.0 && glyph.uv_max.y <= 1.0);
    }
}

#[test]
fn an_absolute_text_with_a_max_width_is_as_tall_as_its_lines() {
    let mut texts = Texts::new(LONG);
    let node = r#"{"position_type": "Absolute", "max_width": "256px", "padding.left": "8px", "padding.right": "8px"}"#;
    let tip = texts.add_with("long", node, "{}");
    let wrapped = texts.shown(tip);
    assert!(wrapped.line_count >= 3);
    let [_, _, width, height] = texts.test.area(tip);
    assert!(width <= 256.0);
    assert_near(height, 40.0 * wrapped.line_count as f32);
}

#[test]
fn lines_break_at_spaces_or_letters_or_only_where_the_string_does() {
    let mut texts = Texts::new(
        r#"{"words": "alpha beta", "hangul": "가나다라마바사아자차카타", "lines": "첫 줄\n\n셋째 줄"}"#,
    );
    let by_word = texts.add_wide("words", 130.0, "{}");
    let by_letter = texts.add_wide("words", 130.0, r#"{"line_break": "AnyCharacter"}"#);
    let unbroken = texts.add_wide("words", 40.0, r#"{"line_break": "NoWrap"}"#);
    let hangul = texts.add_wide("hangul", 130.0, "{}");
    let lines = texts.add("lines");
    texts.test.update();
    let line_count = |text| texts.test.text(text).line_count;
    assert_eq!(line_count(by_word), 2);
    assert_eq!(line_count(by_letter), 2);
    let width = |text| texts.test.text(text).size_pixels.x;
    assert!(width(by_letter) > width(by_word));
    assert_eq!(line_count(unbroken), 1);
    assert!(line_count(hangul) >= 3);
    assert_eq!(line_count(lines), 3);
}

#[test]
fn hangul_words_stay_whole_and_only_one_wider_than_the_line_is_cut() {
    let mut texts =
        Texts::new(r#"{"one": "공격력", "two": "공격력 증가", "long": "공격력증가속도"}"#);
    let one = texts.add("one");
    let word_width = texts.shown(one).size_pixels.x;
    let two = texts.add_wide("two", word_width * 1.5, "{}");
    let long = texts.add_wide("long", word_width * 1.5, "{}");
    let two = texts.shown(two);
    assert_eq!(two.line_count, 2);
    assert_near(two.size_pixels.x, word_width);
    let long = texts.shown(long);
    assert_eq!(long.line_count, 2);
    assert!(long.size_pixels.x > word_width);
}

#[test]
fn lines_align_left_center_and_right() {
    let mut texts = Texts::new(r#"{"score": "점수 1,234"}"#);
    let left = texts.add_wide("score", 600.0, "{}");
    let center = texts.add_wide("score", 600.0, r#"{"justify": "Center"}"#);
    let right = texts.add_wide("score", 600.0, r#"{"justify": "Right"}"#);
    let left = texts.shown(left);
    let center = texts.shown(center);
    let right = texts.shown(right);
    let width = left.size_pixels.x;
    assert!((50.0..600.0).contains(&width));
    assert!(leftmost(&left) < 8.0);
    assert_near(leftmost(&center) - leftmost(&left), (600.0 - width) * 0.5);
    assert_near(leftmost(&right) - leftmost(&left), 600.0 - width);
    assert!(rightmost(&right) > 590.0);
}

#[test]
fn a_text_scales_with_its_size_and_the_display() {
    let test = TestUi::with_styles(
        r#"{"palette": {"ink": [1, 1, 1, 1]}, "text_styles": {"big": {"size_pixels": 64, "color": "ink"}}}"#,
    );
    let mut texts = Texts::over(test, r#"{"label": "체력"}"#);
    let label = texts.add("label");
    let width = texts.shown(label).size_pixels.x;
    texts.test.set(label, r#"{"Text": {"style": "big"}}"#);
    assert_near(texts.shown(label).size_pixels.x, width * 2.0);

    texts.test.update_at(960, 540);
    let size = texts.test.text(label).size_pixels;
    assert_near(size.x, width);
    assert_near(size.y, 40.0);
}

#[test]
fn letters_that_a_font_lacks_come_from_the_default_font() {
    let test = TestUi::with_styles(
        r#"{"palette": {"ink": [1, 1, 1, 1]},
            "text_styles": {"missing": {"size_pixels": 32, "color": "ink", "font": "engine://fonts/missing/Missing.otf"}}}"#,
    );
    let mut texts = Texts::over(test, r#"{"label": "Missing 폰트 42"}"#);
    let label = texts.add("label");
    texts.test.set(label, r#"{"Text": {"style": "missing"}}"#);
    let shown = texts.shown(label);
    assert_eq!((shown.line_count, shown.glyphs.len()), (1, 11));
    assert_eq!(texts.test.ui.inspect()["fonts"].as_u64(), Some(2));
}

#[test]
fn a_full_glyph_atlas_is_emptied_and_every_text_placed_again() {
    let test = TestUi::with(&[], |config| config.glyph_atlas_size_pixels = 320);
    let mut texts = Texts::over(test, "{}");
    let label = texts.add("text");
    let letters: Vec<char> =
        "가나다라마바사아자차카타파하거너더러머버서어저처커터퍼허고노도로모보소오조초코토포호"
            .chars()
            .collect();
    let mut last_count = 0;
    let mut was_emptied = false;
    for six in letters.as_chunks::<6>().0 {
        let string: String = six.iter().collect();
        texts
            .test
            .set_strings(&format!(r#"{{"text": "{string}"}}"#));
        assert_eq!(texts.shown(label).glyphs.len(), 6);
        let count = texts.test.ui.inspect()["atlas_glyphs"].as_u64().unwrap();
        was_emptied |= count < last_count;
        last_count = count;
        for glyph in &texts.test.text(label).glyphs {
            assert!(glyph.uv_min.x >= 0.0 && glyph.uv_max.x <= 1.0 && glyph.uv_max.y <= 1.0);
        }
    }
    assert!(was_emptied);
}

/// The levels of the atlas under a glyph, row by row from the top.
fn atlas_rows(test: &TestUi, glyph: &UiQuad) -> Vec<Vec<u8>> {
    let atlas = test.ui.glyph_atlas();
    let place = |uv: f32| (uv * atlas.size_pixels as f32).round() as usize;
    let columns = place(glyph.uv_min.x)..place(glyph.uv_max.x);
    let rows = atlas.levels.chunks(atlas.size_pixels);
    rows.take(place(glyph.uv_max.y))
        .skip(place(glyph.uv_min.y))
        .map(|row| row[columns.clone()].to_vec())
        .collect()
}

#[test]
fn a_glyph_in_the_atlas_falls_to_nothing_eight_texels_outside_its_edge() {
    let mut texts = Texts::new(r#"{"label": "l"}"#);
    let label = texts.add("label");
    let shown = texts.shown(label);
    assert_eq!(shown.glyphs.len(), 1);
    let rows = atlas_rows(&texts.test, &shown.glyphs[0]);
    let middle = &rows[rows.len() / 2];
    let edge = middle.iter().position(|level| *level >= 128).unwrap();
    assert!((7..=9).contains(&edge), "{middle:?}");
    assert!(middle[..edge].is_sorted());
    assert!(middle[0] < 32);
}

#[test]
fn a_glyph_stands_upright_in_the_atlas() {
    let mut texts = Texts::new(r#"{"label": "L"}"#);
    let label = texts.add("label");
    let shown = texts.shown(label);
    let rows = atlas_rows(&texts.test, &shown.glyphs[0]);
    let inked = |row: &&Vec<u8>| row.iter().filter(|level| **level >= 128).count();
    let filled: Vec<usize> = rows
        .iter()
        .map(|row| inked(&row))
        .filter(|count| *count > 0)
        .collect();
    assert!(filled.last().unwrap() > &(filled[0] * 2), "{filled:?}");
}

#[test]
fn letters_stand_on_one_line() {
    let mut texts = Texts::new(r#"{"label": "lxp"}"#);
    let label = texts.add("label");
    let shown = texts.shown(label);
    let [tall, short, hanging] = shown.glyphs[..] else {
        panic!("{} letters", shown.glyphs.len());
    };
    let bottom = |glyph: UiQuad| glyph.min.y + glyph.size.y;
    let is_near = |a: f32, b: f32| (a - b).abs() < 1.5;
    assert!(is_near(bottom(tall), bottom(short)));
    assert!(bottom(hanging) > bottom(short) + 4.0);
    assert!(is_near(short.min.y, hanging.min.y));
    assert!(tall.min.y < short.min.y - 4.0);
}

#[test]
fn a_text_shown_in_part_keeps_the_place_of_its_letters() {
    let mut texts = Texts::new(r#"{"line": "가나다라"}"#);
    let label = texts.add("line");
    let mut draw = |ratio: f32| -> Vec<UiVertex> {
        let layout = format!(r#"{{"TextLayout": {{"visible_ratio": {ratio}}}}}"#);
        texts.test.set(label, &layout);
        texts.test.update();
        texts.test.ui.draw_list().vertices.clone()
    };
    let whole = draw(1.0);
    let half = draw(0.5);
    assert_eq!((whole.len(), half.len()), (16, 8));
    assert_eq!(half[0].position, whole[0].position);
    assert_eq!(half[7].position, whole[7].position);
    assert_eq!(draw(0.0), [] as [UiVertex; 0]);
}

#[test]
fn large_text_takes_a_finer_glyph_and_is_as_wide_for_its_size() {
    let mut texts = Texts::new(r#"{"label": "가"}"#);
    let styles = r#"{"palette": {"ink": [1, 1, 1, 1]}, "text_styles": {
        "body": {"size_pixels": 32, "color": "ink"}, "poster": {"size_pixels": 320, "color": "ink"}}}"#;
    let (styles, problems) = UiStyles::read(&[json(styles)], &UiStyles::default());
    assert_eq!(problems, []);
    texts.test.world().set_resource(styles);
    let small = texts.add("label");
    let large = texts.add("label");
    texts.test.set(large, r#"{"Text": {"style": "poster"}}"#);
    let small = texts.shown(small).glyphs[0];
    let large = texts.shown(large).glyphs[0];
    assert!(large.uv_max.x - large.uv_min.x > (small.uv_max.x - small.uv_min.x) * 2.0);
    let small_ink = small.size.x - 2.0 * 8.0 * 32.0 / 48.0;
    let large_ink = large.size.x - 2.0 * 8.0 * 320.0 / 192.0;
    assert!((large_ink - small_ink * 10.0).abs() < 20.0);
}

#[test]
fn a_text_lays_out_no_children_and_is_drawn_over_its_background() {
    let mut texts = Texts::new(r#"{"label": "확인"}"#);
    let label = texts.add("label");
    let panel = r#"{"Node": {}, "Panel": {"style": "panel"}}"#;
    texts.test.set(label, panel);
    texts.test.spawn_in(label, panel);
    texts.test.update();
    let commands = texts.test.commands();
    assert_eq!(commands.len(), 2);
    assert!(matches!(commands[0].shape, UiShape::Rect(_)));
    assert!(matches!(commands[1].shape, UiShape::SdfText { .. }));
    assert_eq!(commands[1].index_count, 2 * 6);
}

#[test]
fn every_letter_has_a_place_for_the_caret() {
    let mut texts = Texts::new(r#"{"label": "가b\nc"}"#);
    let label = texts.add("label");
    let stops = texts.shown(label).caret_stops;
    let places: Vec<_> = stops.iter().map(|stop| (stop.byte, stop.line)).collect();
    assert_eq!(places, [(0, 0), (3, 0), (4, 0), (5, 1), (6, 1)]);
    let starts_line = |stop: &UiCaretStop| stop.x_pixels == 0.0;
    assert!(starts_line(&stops[0]) && starts_line(&stops[3]));
    assert!(stops[2].x_pixels > stops[1].x_pixels);
}

#[test]
fn a_glyph_holds_the_distance_to_its_edge() {
    let mut texts = Texts::new(r#"{"disc": "●"}"#);
    let disc = texts.add("disc");
    let quad = texts.shown(disc).glyphs[0];
    let atlas = texts.test.ui.glyph_atlas();
    let texels = |uv: f32| (uv * atlas.size_pixels as f32).round() as usize;
    let (left, top) = (texels(quad.uv_min.x), texels(quad.uv_min.y));
    let size = texels(quad.uv_max.x) - left;
    let level =
        |x: usize, y: usize| f32::from(atlas.levels[(top + y) * atlas.size_pixels + left + x]);
    let inside_pixels = |x, y| (level(x, y) - 128.0) / 16.0;

    // The disc's own place and size, from where its edge crosses the middle row and column.
    let crossings = |inside: &dyn Fn(usize) -> f32| {
        let outer = (1..size).find(|&at| inside(at) >= 0.0).unwrap();
        let first = outer as f32 - inside(outer) / (inside(outer) - inside(outer - 1));
        let inner = (1..size).rfind(|&at| inside(at - 1) >= 0.0).unwrap();
        let last = inner as f32 - inside(inner) / (inside(inner) - inside(inner - 1));
        (f32::midpoint(first, last), (last - first) * 0.5)
    };
    let (center_x, radius) = crossings(&|x| inside_pixels(x, size / 2));
    let (center_y, _) = crossings(&|y| inside_pixels(size / 2, y));
    for y in 0..size {
        for x in 0..size {
            let from_center = (x as f32 - center_x).hypot(y as f32 - center_y);
            let expected = (radius - from_center).clamp(-8.0, 8.0);
            let found = inside_pixels(x, y);
            assert!(
                (found - expected).abs() < 0.3,
                "{x}, {y}: {found}, expected {expected}"
            );
        }
    }
}

/// Whether the font that the computer names for Chinese characters has this one: Linux names some font even if none has.
fn computer_has_letter(letter: char) -> bool {
    let mut computer = Collection::new(CollectionOptions::default());
    let han = Script::from_bytes(*b"Hani");
    let families: Vec<_> = computer.fallback_families(han).collect();
    families.into_iter().any(|family| {
        let family = computer.family(family).unwrap();
        family.fonts().iter().any(|font| {
            let file = font.load(None).unwrap();
            let letters = font.charmap_index().charmap(file.as_ref());
            letters.is_some_and(|letters| letters.map(letter).is_some_and(|glyph| glyph != 0))
        })
    })
}

#[test]
fn letters_that_no_font_of_ours_has_come_from_the_fonts_of_the_computer() {
    if !computer_has_letter('韓') {
        println!("SKIP: this computer has no font with Chinese characters");
        return;
    }
    // The last one is a letter that no font has.
    let mut texts = Texts::new(r#"{"label": "한韓漢\n\uE5A7"}"#);
    let label = texts.add("label");
    let shown = texts.shown(label);
    let [_, first, second, missing] = shown.glyphs[..] else {
        panic!("{} letters", shown.glyphs.len());
    };
    let places = [first.uv_min, second.uv_min, missing.uv_min];
    assert!(places[0] != places[1] && !places[..2].contains(&places[2]));
}

#[test]
fn a_tab_shows_nothing() {
    let mut texts = Texts::new(r#"{"label": "가\t나"}"#);
    let label = texts.add("label");
    assert_eq!(texts.shown(label).glyphs.len(), 2);
}
