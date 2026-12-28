//! Shapes the texts, breaks them into lines and places their letters.

use std::rc::Rc;
use std::sync::Arc;

use fontique::{Blob, Collection, CollectionOptions, FallbackKey, FontInfoOverride, Script};
use parley::{
    FontContext, FontFamily, FontFamilyName, Layout, LayoutContext, OverflowWrap, StyleProperty,
    TextWrapMode, WordBreak,
};
use plana_core::files::Files;
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_core::ui_draw::NO_TEXTURE;
use plana_world::components::ChildOf;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::params::{Res, SrvMut};
use plana_world::world::{Entities, Service};
use rustc_hash::FxHashMap;
use skrifa::instance::{LocationRef, Size};
use skrifa::{FontRef, MetadataProvider as _};

use crate::UiKey;
use crate::components::{
    NodeRuntime, Text, TextInput, TextInputRuntime, TextLayout, TextRuntime, UiCaretStop,
    UiJustifyText, UiLineBreak,
};
use crate::glyph_atlas::{AtlasFull, GlyphAtlas, GlyphPlace, atlas_em_pixels};
use crate::localization::{ReportedOnce, localized_text};
use crate::resources::{UiLocale, UiStringTable};
use crate::style::{DEFAULT_FONT, UiTextStyle};

/// What the lines and letters of a text depend on, next to its string and its width.
#[derive(Clone, Debug, PartialEq)]
pub(crate) struct TextLook {
    pub font: String,
    pub em_pixels: f32,
    pub outline_pixels: f32,
    pub line_height_pixels: f32,
    pub line_break: UiLineBreak,
}

impl TextLook {
    pub fn new(style: &UiTextStyle, line_break: UiLineBreak, scale: f32) -> Self {
        let em_pixels = style.size_pixels * scale;
        Self {
            font: style.font.clone(),
            em_pixels,
            outline_pixels: style.outline_pixels * scale,
            line_height_pixels: em_pixels * style.line_height_factor,
            line_break,
        }
    }
}

/// What a text's letters were last placed for.
#[derive(Clone, Copy, PartialEq)]
struct Placement {
    atlas_generation: u64,
    width_pixels: f32,
    justify: UiJustifyText,
}

struct ShownText {
    string: String,
    look: TextLook,
    layout: Layout<()>,
    first_baseline_pixels: f32,
    placement: Option<Placement>,
    seen_frame: u64,
}

impl ShownText {
    fn height_pixels(&self) -> f32 {
        self.layout.len() as f32 * self.look.line_height_pixels
    }
}

/// Of the em.
#[derive(Clone, Copy)]
struct FontHeight {
    ascender: f32,
    descender: f32,
}

pub(crate) struct TextService {
    files: Rc<dyn Files>,
    /// `None` for one that did not load.
    fonts: FxHashMap<String, Option<FontHeight>>,
    font_context: FontContext,
    has_system_fonts: bool,
    layout_context: LayoutContext<()>,
    texts: FxHashMap<EntityId, ShownText>,
    pub atlas: GlyphAtlas,
    pub atlas_texture: u32,
    pub reported: ReportedOnce,
}

impl Service for TextService {
    const SERVICE_NAME: &'static str = "UiText";
    type Key = UiKey;
}

const HAN: Script = Script::from_bytes(*b"Hani");
/// Whose fonts are asked for a Chinese character, in this order: the first one's shapes fit the default font, and a rare
/// character may be only in a later one.
const HAN_LOCALES: [&str; 4] = ["ko", "ja", "zh-CN", "zh-TW"];

/// Lets the letters that no font of ours has come from the fonts of the computer.
fn add_system_fonts(collection: &mut Collection) {
    collection.load_system_fonts();
    let mut families = Vec::new();
    for locale in HAN_LOCALES {
        for family in collection.fallback_families((HAN, locale)) {
            if !families.contains(&family) {
                families.push(family);
            }
        }
    }
    collection.set_fallbacks(FallbackKey::from(HAN), families.into_iter());
}

fn lacks_a_letter(layout: &Layout<()>) -> bool {
    let mut runs = layout.lines().flat_map(|line| line.runs());
    runs.any(|run| {
        run.clusters()
            .any(|cluster| cluster.glyphs().any(|glyph| glyph.id == 0))
    })
}

/// Japanese and Chinese write no spaces; Korean does, so its lines break there.
fn is_hangul(character: char) -> bool {
    matches!(character, '\u{1100}'..='\u{11FF}' | '\u{3130}'..='\u{318F}' | '\u{A960}'..='\u{A97F}' | '\u{AC00}'..='\u{D7FF}')
}

fn hangul_runs(text: &str) -> impl Iterator<Item = std::ops::Range<usize>> {
    let mut from = 0;
    std::iter::from_fn(move || {
        let start = from + text[from..].find(is_hangul)?;
        let length = text[start..].find(|character| !is_hangul(character));
        from = length.map_or(text.len(), |length| start + length);
        Some(start..from)
    })
}

fn read_font_height(bytes: &[u8]) -> Option<FontHeight> {
    let font = FontRef::from_index(bytes, 0).ok()?;
    let metrics = font.metrics(Size::unscaled(), LocationRef::default());
    let units_per_em = f32::from(metrics.units_per_em.max(1));
    Some(FontHeight {
        ascender: metrics.ascent / units_per_em,
        descender: -metrics.descent / units_per_em,
    })
}

impl TextService {
    pub fn new(files: Rc<dyn Files>, atlas_size_pixels: u32) -> Self {
        let options = CollectionOptions {
            shared: false,
            system_fonts: false,
        };
        Self {
            files,
            fonts: FxHashMap::default(),
            font_context: FontContext {
                collection: Collection::new(options),
                ..FontContext::default()
            },
            has_system_fonts: false,
            layout_context: LayoutContext::new(),
            texts: FxHashMap::default(),
            atlas: GlyphAtlas::new(atlas_size_pixels),
            atlas_texture: NO_TEXTURE,
            reported: ReportedOnce::default(),
        }
    }
    pub fn font_count(&self) -> usize {
        self.fonts.len()
    }

    /// Fonts are families named by their path.
    fn load_font(&mut self, path: &str) -> Option<FontHeight> {
        if let Some(known) = self.fonts.get(path) {
            return *known;
        }
        let height = match self.files.read(path) {
            Err(error) => {
                log::error!("UI font '{path}' did not load: {error}");
                None
            }
            Ok(bytes) => {
                let height = read_font_height(&bytes);
                if height.is_none() {
                    log::error!("UI font '{path}' is not a font file");
                }
                let name = FontInfoOverride {
                    family_name: Some(path),
                    ..FontInfoOverride::default()
                };
                let collection = &mut self.font_context.collection;
                collection.register_fonts(Blob::new(Arc::new(bytes)), Some(name));
                height
            }
        };
        self.fonts.insert(path.to_owned(), height);
        height
    }

    fn shape(&mut self, string: &str, look: &TextLook) -> Layout<()> {
        // Fonts have no letter for a tab.
        let string = &string.replace('\t', " ");
        let mut layout = self.shape_with_known_fonts(string, look);
        if !self.has_system_fonts {
            layout.break_all_lines(None);
            // Finding them takes a moment, which most games never need.
            if lacks_a_letter(&layout) {
                add_system_fonts(&mut self.font_context.collection);
                self.has_system_fonts = true;
                layout = self.shape_with_known_fonts(string, look);
            }
        }
        layout
    }

    fn shape_with_known_fonts(&mut self, string: &str, look: &TextLook) -> Layout<()> {
        let families = [&look.font, DEFAULT_FONT].map(FontFamilyName::named);
        let mut builder =
            self.layout_context
                .ranged_builder(&mut self.font_context, string, 1.0, false);
        builder.push_default(StyleProperty::FontFamily(FontFamily::List(
            (&families).into(),
        )));
        builder.push_default(StyleProperty::FontSize(look.em_pixels));
        builder.push_default(StyleProperty::OverflowWrap(OverflowWrap::Anywhere));
        match look.line_break {
            UiLineBreak::NoWrap => builder.push_default(TextWrapMode::NoWrap),
            UiLineBreak::AnyCharacter => builder.push_default(WordBreak::BreakAll),
            UiLineBreak::WordOrCharacter => {
                for run in hangul_runs(string) {
                    builder.push(WordBreak::KeepAll, run);
                }
            }
        }
        builder.build(string)
    }

    /// Returns whether the size of the text may have changed.
    pub fn show(&mut self, entity: EntityId, string: &str, look: TextLook, frame: u64) -> bool {
        if let Some(shown) = self.texts.get_mut(&entity)
            && shown.string == string
            && shown.look == look
        {
            shown.seen_frame = frame;
            return false;
        }
        let fallback = self.load_font(DEFAULT_FONT);
        let font = self.load_font(&look.font).or(fallback);
        let font = font.unwrap_or(FontHeight {
            ascender: 0.8,
            descender: 0.2,
        });
        let empty_pixels =
            look.line_height_pixels - (font.ascender + font.descender) * look.em_pixels;
        let shown = ShownText {
            string: string.to_owned(),
            layout: self.shape(string, &look),
            first_baseline_pixels: empty_pixels * 0.5 + font.ascender * look.em_pixels,
            look,
            placement: None,
            seen_frame: frame,
        };
        self.texts.insert(entity, shown);
        true
    }

    /// Forgets the texts that were not shown in this frame and returns them.
    pub fn forget_unseen(&mut self, frame: u64) -> Vec<EntityId> {
        let unseen = self.texts.extract_if(|_, text| text.seen_frame != frame);
        unseen.map(|(entity, _)| entity).collect()
    }

    /// The size of the text where its lines may be `most_width_pixels` wide.
    pub fn measure(&mut self, entity: EntityId, most_width_pixels: Option<f32>) -> Vec2 {
        let Some(text) = self.texts.get_mut(&entity) else {
            return Vec2::ZERO;
        };
        text.layout.break_all_lines(most_width_pixels);
        // The next placement breaks the lines again.
        text.placement = None;
        Vec2::new(text.layout.width(), text.height_pixels()).ceil()
    }

    fn place(
        &mut self,
        entity: EntityId,
        placement: Placement,
        out: &mut TextRuntime,
    ) -> Result<(), AtlasFull> {
        let Some(text) = self.texts.get_mut(&entity) else {
            return Ok(());
        };
        if text.placement == Some(placement) {
            return Ok(());
        }
        // One pixel more, because the node's width is rounded.
        text.layout
            .break_all_lines(Some(placement.width_pixels + 1.0));
        text.placement = Some(placement);
        let look = &text.look;
        out.glyphs.clear();
        out.caret_stops.clear();
        out.size_pixels = Vec2::new(text.layout.width(), text.height_pixels());
        out.line_count = text.layout.len() as u32;
        out.line_height_pixels = look.line_height_pixels;
        let atlas_em_pixels = atlas_em_pixels(look.em_pixels, look.outline_pixels);
        let mut full = Ok(());
        let mut end_x = 0.0;
        for (index, line) in text.layout.lines().enumerate() {
            let metrics = line.metrics();
            let spare_pixels = placement.width_pixels - (metrics.advance - metrics.hanging_advance);
            let left = match placement.justify {
                UiJustifyText::Left => 0.0,
                UiJustifyText::Center => spare_pixels * 0.5,
                UiJustifyText::Right => spare_pixels,
            };
            let baseline = text.first_baseline_pixels + index as f32 * look.line_height_pixels;
            let mut pen = Vec2::new(left, baseline);
            for run in line.runs() {
                for cluster in run.visual_clusters() {
                    out.caret_stops.push(UiCaretStop {
                        byte: cluster.text_range().start as u32,
                        x_pixels: pen.x,
                        line: index as u32,
                    });
                    let mut glyph_x = pen.x;
                    for glyph in cluster.glyphs() {
                        let place = GlyphPlace {
                            glyph: glyph.id,
                            pen: Vec2::new(glyph_x + glyph.x, pen.y + glyph.y),
                            em_pixels: look.em_pixels,
                            atlas_em_pixels,
                        };
                        match self.atlas.place(run.font(), place) {
                            Ok(quad) => out.glyphs.extend(quad),
                            Err(is_full) => full = Err(is_full),
                        }
                        glyph_x += glyph.advance;
                    }
                    pen.x += cluster.advance();
                }
            }
            end_x = pen.x;
        }
        out.caret_stops.push(UiCaretStop {
            byte: text.string.len() as u32,
            x_pixels: end_x,
            line: out.line_count.saturating_sub(1),
        });
        full
    }
}

#[derive(plana_world::SystemParam)]
pub(crate) struct TextFields<'w> {
    entities: &'w Entities,
    parents: Query<'w, &'static ChildOf>,
    fields: Query<'w, (&'static TextInput, Option<&'static TextInputRuntime>)>,
}

impl TextFields<'_> {
    /// The text of an edited field with the IME's unfinished text at the caret; `None` when nothing was typed.
    fn typed_in(&self, text: EntityId) -> Option<String> {
        let field = self.entities.resolve(&self.parents.get(text)?.parent)?;
        let (input, state) = self.fields.get(field)?;
        let mut typed = input.text.clone();
        if let Some(state) = state {
            let caret = typed.floor_char_boundary(state.caret_byte as usize);
            typed.insert_str(caret, &state.composition);
        }
        Some(typed).filter(|typed| !typed.is_empty())
    }
}

pub(crate) fn resolve_texts(
    mut texts: Query<(EntityId, &Text, &mut TextRuntime)>,
    fields: TextFields,
    table: Res<UiStringTable>,
    locale: Res<UiLocale>,
    service: SrvMut<TextService>,
) {
    for (entity, text, shown) in &mut texts {
        shown.string = fields.typed_in(entity).unwrap_or_else(|| {
            text.key.map_or_else(String::new, |key| {
                localized_text(key, &text.args, &table, &locale, &service.reported)
            })
        });
    }
}

pub(crate) type PlacedTexts<'w> = Query<
    'w,
    (
        EntityId,
        &'static mut TextRuntime,
        &'static NodeRuntime,
        Option<&'static TextLayout>,
    ),
>;

fn place_all(texts: &mut PlacedTexts, service: &mut TextService) -> Result<(), AtlasFull> {
    let mut full = Ok(());
    for (entity, shown, node, layout) in texts {
        let placement = Placement {
            atlas_generation: service.atlas.generation,
            width_pixels: node.inside_padding().size_pixels.x,
            justify: layout.map_or_else(Default::default, |layout| layout.justify),
        };
        if let Err(is_full) = service.place(entity, placement, shown) {
            full = Err(is_full);
        }
    }
    full
}

pub(crate) fn lay_out_texts(mut texts: PlacedTexts, mut service: SrvMut<TextService>) {
    if place_all(&mut texts, &mut service).is_ok() {
        return;
    }
    // Letters that nothing shows any more make room.
    service.atlas.clear();
    if place_all(&mut texts, &mut service).is_err() {
        log::warn!(
            "UI glyph atlas too small for one frame's text: raise UiWorldConfig::glyph_atlas_size_pixels"
        );
    }
}

/// Reports a missing style once.
pub(crate) fn note_missing_style(service: &TextService, style: Option<StringId>) {
    let style = style.unwrap_or_default();
    if service.reported.note("text style", style) {
        log::error!(
            "Text style '{}' does not exist; the text is not shown",
            style.text()
        );
    }
}
