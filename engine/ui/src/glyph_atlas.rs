//! One picture that holds every letter shown, each as a distance field.

use parley::FontData;
use plana_core::math::Vec2;
use plana_core::ui_draw::UiQuad;
use rustc_hash::FxHashMap;
use skrifa::instance::{LocationRef, Size};
use skrifa::outline::{DrawSettings, OutlinePen};
use skrifa::{FontRef, GlyphId, MetadataProvider as _};
use zeno::PathBuilder as _;

use crate::distance_field::{GlyphCoverage, GlyphDistanceField};

const SMALL_EM_PIXELS: u16 = 48;
/// Large letters show the corners a small distance field rounds off.
const LARGE_EM_PIXELS: u16 = 192;
const LARGEST_SMALL_EM_PIXELS: f32 = 128.0;
const SPREAD_PIXELS: usize = 8;
const PADDING_PIXELS: usize = 1;

/// The size at which a letter is put into the atlas to be drawn at `em_pixels`.
pub(crate) fn atlas_em_pixels(em_pixels: f32, outline_pixels: f32) -> u16 {
    // Both sizes reach SPREAD_PIXELS past a letter, so a wide outline fits only around the small one.
    let large_reach = (SPREAD_PIXELS - 1) as f32 * em_pixels / f32::from(LARGE_EM_PIXELS);
    if em_pixels > LARGEST_SMALL_EM_PIXELS && outline_pixels <= large_reach {
        LARGE_EM_PIXELS
    } else {
        SMALL_EM_PIXELS
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
struct GlyphKey {
    font_file: u64,
    font_in_file: u32,
    glyph: u32,
    em_pixels: u16,
}

#[derive(Clone, Copy, Debug)]
struct AtlasGlyph {
    uv_min: Vec2,
    uv_max: Vec2,
    /// Of the em, from the pen to the top left.
    offset: Vec2,
    size: Vec2,
}

struct Shelf {
    y: usize,
    height: usize,
    next_x: usize,
}

/// Where a letter goes, and how large.
#[derive(Clone, Copy)]
pub(crate) struct GlyphPlace {
    pub glyph: u32,
    pub pen: Vec2,
    pub em_pixels: f32,
    pub atlas_em_pixels: u16,
}

pub(crate) struct AtlasFull;

pub(crate) struct GlyphAtlas {
    pub size_pixels: usize,
    /// How far inside a letter each pixel is.
    pub levels: Vec<u8>,
    /// Changes with the levels.
    pub revision: u64,
    /// Changes when letters lose their place.
    pub generation: u64,
    shelves: Vec<Shelf>,
    /// `None` for a letter that shows nothing.
    glyphs: FxHashMap<GlyphKey, Option<AtlasGlyph>>,
}

impl GlyphAtlas {
    pub fn new(size_pixels: u32) -> Self {
        let size_pixels = size_pixels.max(64) as usize;
        Self {
            size_pixels,
            levels: vec![0; size_pixels * size_pixels],
            revision: 1,
            generation: 1,
            shelves: Vec::new(),
            glyphs: FxHashMap::default(),
        }
    }
    pub fn glyph_count(&self) -> usize {
        self.glyphs.len()
    }
    pub fn clear(&mut self) {
        self.levels.fill(0);
        self.shelves.clear();
        self.glyphs.clear();
        self.revision += 1;
        self.generation += 1;
    }

    /// `None` for a letter that shows nothing, such as a space.
    pub fn place(
        &mut self,
        font: &FontData,
        place: GlyphPlace,
    ) -> Result<Option<UiQuad>, AtlasFull> {
        let key = GlyphKey {
            font_file: font.data.id(),
            font_in_file: font.index,
            glyph: place.glyph,
            em_pixels: place.atlas_em_pixels,
        };
        let glyph = if let Some(known) = self.glyphs.get(&key) {
            *known
        } else {
            let added = self.add(font, key)?;
            self.glyphs.insert(key, added);
            added
        };
        Ok(glyph.map(|glyph| UiQuad {
            min: place.pen + glyph.offset * place.em_pixels,
            size: glyph.size * place.em_pixels,
            uv_min: glyph.uv_min,
            uv_max: glyph.uv_max,
        }))
    }

    fn allocate(&mut self, width: usize, height: usize) -> Result<(usize, usize), AtlasFull> {
        let (width, height) = (width + PADDING_PIXELS, height + PADDING_PIXELS);
        let size = self.size_pixels;
        if let Some(shelf) = self
            .shelves
            .iter_mut()
            .find(|shelf| height <= shelf.height && shelf.next_x + width <= size)
        {
            let place = (shelf.next_x, shelf.y);
            shelf.next_x += width;
            return Ok(place);
        }
        let y = self.shelves.last().map_or(0, |last| last.y + last.height);
        if width > size || y + height > size {
            return Err(AtlasFull);
        }
        self.shelves.push(Shelf {
            y,
            height,
            next_x: width,
        });
        Ok((0, y))
    }

    fn add(&mut self, font: &FontData, key: GlyphKey) -> Result<Option<AtlasGlyph>, AtlasFull> {
        let Some((coverage, placement)) = cover_pixels(font, key.glyph, key.em_pixels) else {
            return Ok(None);
        };
        let coverage = GlyphCoverage {
            levels: &coverage,
            width: placement.width as usize,
        };
        let field = GlyphDistanceField::new(coverage, SPREAD_PIXELS);
        let (x, y) = self.allocate(field.width, field.height)?;
        for (row, levels) in field.levels.chunks_exact(field.width).enumerate() {
            let start = (y + row) * self.size_pixels + x;
            self.levels[start..start + field.width].copy_from_slice(levels);
        }
        self.revision += 1;
        let of_atlas = |x: usize, y: usize| Vec2::new(x as f32, y as f32) / self.size_pixels as f32;
        let em_pixels = f32::from(key.em_pixels);
        let corner = Vec2::new(placement.left as f32, -placement.top as f32);
        Ok(Some(AtlasGlyph {
            uv_min: of_atlas(x, y),
            uv_max: of_atlas(x + field.width, y + field.height),
            offset: (corner - Vec2::splat(SPREAD_PIXELS as f32)) / em_pixels,
            size: Vec2::new(field.width as f32, field.height as f32) / em_pixels,
        }))
    }
}

struct Outline(Vec<zeno::Command>);

impl OutlinePen for Outline {
    fn move_to(&mut self, x: f32, y: f32) {
        self.0.move_to([x, y]);
    }
    fn line_to(&mut self, x: f32, y: f32) {
        self.0.line_to([x, y]);
    }
    fn quad_to(&mut self, control_x: f32, control_y: f32, x: f32, y: f32) {
        self.0.quad_to([control_x, control_y], [x, y]);
    }
    fn curve_to(&mut self, x0: f32, y0: f32, x1: f32, y1: f32, x: f32, y: f32) {
        self.0.curve_to([x0, y0], [x1, y1], [x, y]);
    }
    fn close(&mut self) {
        self.0.close();
    }
}

fn cover_pixels(font: &FontData, glyph: u32, em_pixels: u16) -> Option<(Vec<u8>, zeno::Placement)> {
    let font = FontRef::from_index(font.data.data(), font.index).ok()?;
    let mut outline = Outline(Vec::new());
    let settings = DrawSettings::unhinted(Size::new(f32::from(em_pixels)), LocationRef::default());
    let glyphs = font.outline_glyphs();
    let glyph = glyphs.get(GlyphId::new(glyph))?;
    glyph.draw(settings, &mut outline).ok()?;
    let mut mask = zeno::Mask::new(outline.0.as_slice());
    mask.origin(zeno::Origin::BottomLeft);
    // Makes zeno 0.3.3 find the size first, without which it places every letter as if it were 0 pixels high.
    mask.inspect(|_, _, _| {});
    let (coverage, placement) = mask.render();
    (placement.width > 0 && placement.height > 0).then_some((coverage, placement))
}
