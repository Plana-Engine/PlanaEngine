//! SVG images of the UI, drawn at the size they are shown at.

use plana_asset::texture::Texture;
use plana_core::bail;
use plana_core::error::{Error, Result, ResultContext as _};
use plana_core::files::Files;
use plana_core::math::Vec2;
use plana_ui::style::DEFAULT_FONT;
use resvg::tiny_skia::{Pixmap, PremultipliedColorU8, Transform};
use resvg::usvg::roxmltree::{Document, ParsingOptions};
use resvg::usvg::{Font, FontData, FontKey, FontResolver, Options, Resolvers, Tree};

pub struct VectorImage(Tree);

/// The font of all texts in the images.
#[derive(Default)]
struct OneFont(Option<FontData>);

impl FontResolver for OneFont {
    fn select_font(&self, _: &Font) -> Option<FontKey> {
        Some(FontKey(0))
    }
    fn select_fallback(&self, _: char, _: &Font, _: &[FontKey]) -> Option<FontKey> {
        None
    }
    fn load(&self, _: FontKey) -> Option<FontData> {
        self.0.clone()
    }
}

#[derive(Default)]
pub struct VectorImageReader {
    /// Read for the first image with a text.
    font: OneFont,
}

impl VectorImageReader {
    pub fn read(&mut self, files: &dyn Files, path: &str) -> Result<VectorImage> {
        self.parse(files, &files.read(path)?)
    }

    /// Every text gets the engine's own font.
    pub fn parse(&mut self, files: &dyn Files, svg: &[u8]) -> Result<VectorImage> {
        let refuse = |problem: &dyn std::fmt::Display| {
            Error::invalid(format!("it is not an SVG image: {problem}"))
        };
        let text = std::str::from_utf8(svg).map_err(|error| refuse(&error))?;
        let parsing = ParsingOptions {
            allow_dtd: true,
            ..ParsingOptions::default()
        };
        let document =
            Document::parse_with_options(text, parsing).map_err(|error| refuse(&error))?;
        let has = |name: &str| {
            let mut nodes = document.descendants();
            nodes.any(|node| node.tag_name().name() == name)
        };
        for unsupported in ["image", "feImage"] {
            if has(unsupported) {
                bail!("<{unsupported}> is not drawn: use shapes, or a .png for a painted picture");
            }
        }
        if self.font.0.is_none() && has("text") {
            let font = files.read(DEFAULT_FONT).context("the font of its text")?;
            self.font.0 = Some(FontData::new(font, 0));
        }
        let resolvers = Resolvers {
            font: &self.font,
            ..Resolvers::default()
        };
        let tree = Tree::from_xmltree(&document, &Options::default(), &resolvers);
        Ok(VectorImage(tree.map_err(|error| refuse(&error))?))
    }
}

impl VectorImage {
    /// As the file gives it.
    pub fn size(&self) -> Vec2 {
        Vec2::new(self.0.size().width(), self.0.size().height())
    }

    /// Stretched over all of a texture of this size.
    pub fn draw(&self, name: &str, (width, height): (u32, u32)) -> Result<Texture> {
        let Some(mut pixels) = Pixmap::new(width, height) else {
            bail!("'{name}' cannot be drawn at {width}x{height}");
        };
        let scale = Vec2::new(width as f32, height as f32) / self.size();
        let transform = Transform::from_scale(scale.x, scale.y);
        resvg::render(&self.0, transform, &mut pixels.as_mut());
        let straight = to_straight_alpha(pixels.pixels(), width as usize);
        Ok(Texture::from_rgba8(
            name.to_owned(),
            (width, height),
            straight,
        ))
    }
}

/// The UI mixes neighbors before it blends, so a clear pixel takes the color of those around it: black would show as a
/// dark edge.
fn to_straight_alpha(pixels: &[PremultipliedColorU8], width: usize) -> Vec<u8> {
    let height = pixels.len() / width;
    let color_around = |at: usize| {
        let (x, y) = (at % width, at / width);
        let rows = y.saturating_sub(1)..(y + 2).min(height);
        let around = rows.flat_map(|row| {
            let columns = x.saturating_sub(1)..(x + 2).min(width);
            columns.map(move |column| row * width + column)
        });
        let strongest = around.max_by_key(|&near| pixels[near].alpha());
        strongest.map_or(pixels[at], |near| pixels[near])
    };
    let mut straight = Vec::with_capacity(pixels.len() * 4);
    for (at, pixel) in pixels.iter().enumerate() {
        let color = if pixel.alpha() == 0 {
            color_around(at)
        } else {
            *pixel
        };
        let color = color.demultiply();
        straight.extend([color.red(), color.green(), color.blue(), pixel.alpha()]);
    }
    straight
}
