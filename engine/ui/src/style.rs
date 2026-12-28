//! The looks that nodes name: colors, texts, panels and controls, read from the style files.

use plana_core::asset_path::SoundCuePath;
use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::math::{Vec2, Vec4};
use plana_core::names::describe_unknown_name;
use plana_core::reader::{FromJson as _, JsonObjectReader, read_object};
use plana_core::string_id::StringId;
use plana_world::{NamedEnum, Resource};
use rustc_hash::FxHashMap;

use crate::UiKey;
use crate::ui_world::UiPurpose;

/// The letters' distance fields reach no further than this share of the text size.
pub const MAX_OUTLINE_PER_SIZE: f32 = 1.0 / 7.0;
pub(crate) const DEFAULT_FONT: &str = "engine://fonts/pretendard/Pretendard-SemiBold.otf";

#[derive(Clone, Debug, PartialEq)]
pub struct UiTextStyle {
    pub font: String,
    pub size_pixels: f32,
    pub line_height_factor: f32,
    pub color: Vec4,
    pub outline_color: Vec4,
    pub outline_pixels: f32,
}
impl Default for UiTextStyle {
    fn default() -> Self {
        Self {
            font: DEFAULT_FONT.to_owned(),
            size_pixels: 32.0,
            line_height_factor: 1.25,
            color: Vec4::splat(1.0),
            outline_color: Vec4::new(0.0, 0.0, 0.0, 1.0),
            outline_pixels: 0.0,
        }
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct UiPanelStyle {
    pub background: Option<UiBackground>,
    pub border_color: Option<Vec4>,
    pub image: Option<UiPanelImage>,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct UiBackground {
    pub color: Vec4,
    pub gradient: Option<UiGradient>,
}
impl UiBackground {
    pub(crate) fn end_color(&self) -> Vec4 {
        self.gradient
            .map_or(self.color, |gradient| gradient.end_color)
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct UiGradient {
    pub end_color: Vec4,
    /// x right, y down.
    pub direction: Vec2,
}

#[derive(Clone, Debug, PartialEq)]
pub struct UiPanelImage {
    pub path: String,
    /// Left, top, right, bottom.
    pub slice_pixels: Vec4,
    pub color: Vec4,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, NamedEnum)]
#[named_enum(snake_case)]
pub enum UiButtonState {
    Normal,
    Hovered,
    Pressed,
    Disabled,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct UiButtonLook {
    pub panel: StringId,
    pub text: StringId,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct UiButtonStyle {
    looks: [UiButtonLook; 4],
    pub click_sound: Option<SoundCuePath>,
}
impl UiButtonStyle {
    pub fn look(&self, state: UiButtonState) -> UiButtonLook {
        self.looks[state as usize]
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct UiCheckboxStyle {
    pub box_panel: StringId,
    pub check: StringId,
    pub box_size_pixels: f32,
    pub check_inset_pixels: f32,
    pub corner_radius_pixels: f32,
    pub border_pixels: f32,
}

#[derive(Clone, Debug, PartialEq)]
pub struct UiSliderStyle {
    pub track: StringId,
    pub fill: StringId,
    pub thumb: StringId,
    pub track_thickness_pixels: f32,
    pub thumb_size_pixels: Vec2,
    pub corner_radius_pixels: f32,
    pub border_pixels: f32,
}

#[derive(Clone, Debug, PartialEq)]
pub struct UiTextInputStyle {
    pub caret: StringId,
    pub selection: StringId,
    pub placeholder: StringId,
    pub caret_width_pixels: f32,
}

#[derive(Clone, Debug, PartialEq)]
pub struct UiScrollBarStyle {
    pub track: StringId,
    pub thumb: StringId,
    pub thumb_dragged: StringId,
    pub width_pixels: f32,
    pub min_thumb_pixels: f32,
    pub corner_radius_pixels: f32,
}

type Styles<T> = FxHashMap<StringId, T>;

#[derive(Clone, Debug, Default, Resource)]
#[resource(key = UiKey)]
pub struct UiStyles {
    pub palette: Styles<Vec4>,
    pub texts: Styles<UiTextStyle>,
    pub panels: Styles<UiPanelStyle>,
    pub buttons: Styles<UiButtonStyle>,
    pub checkboxes: Styles<UiCheckboxStyle>,
    pub sliders: Styles<UiSliderStyle>,
    pub text_inputs: Styles<UiTextInputStyle>,
    pub scroll_bars: Styles<UiScrollBarStyle>,
}

const SECTIONS: [&str; 8] = [
    "palette",
    "text_styles",
    "panel_styles",
    "button_styles",
    "checkbox_styles",
    "slider_styles",
    "text_input_styles",
    "scroll_bar_styles",
];

impl UiStyles {
    /// A name in a later file replaces the same name of an earlier one. A style that is wrong keeps what it was in
    /// `previous`, and the errors say what is wrong with it.
    pub fn read(files: &[Json], previous: &Self) -> (Self, Vec<Error>) {
        let (sections, mut problems) = merge_files(files);
        let [
            palette,
            texts,
            panels,
            buttons,
            checkboxes,
            sliders,
            text_inputs,
            scroll_bars,
        ] = &sections;
        let wrong = &mut problems;
        let mut styles = Self {
            palette: read_section(palette, &previous.palette, wrong, |name, color| {
                Vec4::from_json(color)
                    .map_err(|error| Error::invalid(format!("palette '{name}': {error}")))
            }),
            ..Self::default()
        };
        styles.texts = read_section(texts, &previous.texts, wrong, |name, style| {
            read_object(style, format!("text_styles.{name}"), |reader| {
                styles.read_text(reader)
            })
        });
        styles.panels = read_section(panels, &previous.panels, wrong, |name, style| {
            read_object(style, format!("panel_styles.{name}"), |reader| {
                styles.read_panel(reader)
            })
        });
        styles.buttons = read_section(buttons, &previous.buttons, wrong, |name, style| {
            read_object(style, format!("button_styles.{name}"), |reader| {
                styles.read_button(reader)
            })
        });
        styles.checkboxes = read_section(checkboxes, &previous.checkboxes, wrong, |name, style| {
            read_object(style, format!("CheckboxStyles.{name}"), |reader| {
                Ok(UiCheckboxStyle {
                    box_panel: styles.panel_name(reader, "box")?,
                    check: styles.panel_name(reader, "check")?,
                    box_size_pixels: size(reader, "box_size_pixels", 32.0)?,
                    check_inset_pixels: size(reader, "check_inset_pixels", 6.0)?,
                    corner_radius_pixels: size(reader, "corner_radius_pixels", 0.0)?,
                    border_pixels: size(reader, "border_pixels", 0.0)?,
                })
            })
        });
        styles.sliders = read_section(sliders, &previous.sliders, wrong, |name, style| {
            read_object(style, format!("SliderStyles.{name}"), |reader| {
                Ok(UiSliderStyle {
                    track: styles.panel_name(reader, "track")?,
                    fill: styles.panel_name(reader, "fill")?,
                    thumb: styles.panel_name(reader, "thumb")?,
                    track_thickness_pixels: size(reader, "track_thickness_pixels", 8.0)?,
                    thumb_size_pixels: {
                        let thumb = reader.get_or("thumb_size_pixels", Vec2::splat(24.0))?;
                        if thumb.x < 0.0 || thumb.y < 0.0 {
                            return Err(reader.error("thumb_size_pixels", NOT_A_SIZE));
                        }
                        thumb
                    },
                    corner_radius_pixels: size(reader, "corner_radius_pixels", 0.0)?,
                    border_pixels: size(reader, "border_pixels", 0.0)?,
                })
            })
        });
        styles.text_inputs =
            read_section(text_inputs, &previous.text_inputs, wrong, |name, style| {
                read_object(style, format!("TextInputStyles.{name}"), |reader| {
                    Ok(UiTextInputStyle {
                        caret: styles.panel_name(reader, "caret")?,
                        selection: styles.panel_name(reader, "selection")?,
                        placeholder: styles.text_name(reader, "placeholder")?,
                        caret_width_pixels: size(reader, "caret_width_pixels", 2.0)?,
                    })
                })
            });
        styles.scroll_bars =
            read_section(scroll_bars, &previous.scroll_bars, wrong, |name, style| {
                read_object(style, format!("scroll_bar_styles.{name}"), |reader| {
                    Ok(UiScrollBarStyle {
                        track: styles.panel_name(reader, "track")?,
                        thumb: styles.panel_name(reader, "thumb")?,
                        thumb_dragged: styles.panel_name(reader, "thumb_dragged")?,
                        width_pixels: size(reader, "width_pixels", 8.0)?,
                        min_thumb_pixels: size(reader, "min_thumb_pixels", 24.0)?,
                        corner_radius_pixels: size(reader, "corner_radius_pixels", 0.0)?,
                    })
                })
            });
        (styles, problems)
    }

    fn color(&self, reader: &JsonObjectReader, key: &str) -> Result<Option<Vec4>> {
        let Some(name) = reader.get::<StringId>(key)? else {
            return Ok(None);
        };
        let color = self.palette.get(&name).copied();
        color
            .ok_or_else(|| reader.error(key, format!("'{}' is not a palette color", name.text())))
            .map(Some)
    }
    fn panel_name(&self, reader: &JsonObjectReader, key: &str) -> Result<StringId> {
        let name: StringId = reader.required(key)?;
        if !self.panels.contains_key(&name) {
            return Err(reader.error(key, format!("'{}' is not a panel style", name.text())));
        }
        Ok(name)
    }
    fn text_name(&self, reader: &JsonObjectReader, key: &str) -> Result<StringId> {
        let name: StringId = reader.required(key)?;
        if !self.texts.contains_key(&name) {
            return Err(reader.error(key, format!("'{}' is not a text style", name.text())));
        }
        Ok(name)
    }

    fn read_text(&self, reader: &JsonObjectReader) -> Result<UiTextStyle> {
        let default = UiTextStyle::default();
        let outline_color = self.color(reader, "outline_color")?;
        let style = UiTextStyle {
            font: reader.get_or("font", default.font)?,
            size_pixels: reader.get_or("size_pixels", default.size_pixels)?,
            line_height_factor: reader.get_or("line_height_factor", default.line_height_factor)?,
            color: self
                .color(reader, "color")?
                .ok_or_else(|| reader.error("color", "is required"))?,
            outline_color: outline_color.unwrap_or(default.outline_color),
            outline_pixels: reader.get_or("outline_pixels", default.outline_pixels)?,
        };
        if style.size_pixels <= 0.0 || style.line_height_factor <= 0.0 {
            return Err(reader.error("size_pixels", "and line_height_factor must be above 0"));
        }
        if outline_color.is_some() != (style.outline_pixels > 0.0) {
            return Err(reader.error("outline_pixels", "above 0 goes with an outline_color"));
        }
        if style.outline_pixels > style.size_pixels * MAX_OUTLINE_PER_SIZE {
            return Err(reader.error("outline_pixels", "is at most a seventh of size_pixels"));
        }
        Ok(style)
    }

    fn read_panel(&self, reader: &JsonObjectReader) -> Result<UiPanelStyle> {
        let color = self.color(reader, "background_color")?;
        let end_color = self.color(reader, "background_end_color")?;
        let direction: Option<Vec2> = reader.get("background_direction")?;
        if end_color.is_some() && color.is_none() {
            return Err(reader.error("background_end_color", "goes with a background_color"));
        }
        if direction.is_some() && end_color.is_none() {
            return Err(reader.error("background_direction", "goes with a background_end_color"));
        }
        if direction == Some(Vec2::ZERO) {
            return Err(reader.error(
                "background_direction",
                "points somewhere: [0, 1] is down, [1, 0] is right",
            ));
        }
        let border_color = self.color(reader, "border_color")?;
        let path: String = reader.get_or_default("image")?;
        let slice_pixels: Option<Vec4> = reader.get("slice_pixels")?;
        let image_color = self.color(reader, "image_color")?;
        if slice_pixels.is_some_and(|sides| sides.to_array().iter().any(|side| *side < 0.0)) {
            return Err(reader.error(
                "slice_pixels",
                "are [left, top, right, bottom], none below 0",
            ));
        }
        if path.is_empty() && (slice_pixels.is_some() || image_color.is_some()) {
            return Err(reader.error("image", "is required with slice_pixels and image_color"));
        }
        Ok(UiPanelStyle {
            background: color.map(|color| UiBackground {
                color,
                gradient: end_color.map(|end_color| UiGradient {
                    end_color,
                    direction: direction.unwrap_or(Vec2::new(0.0, 1.0)),
                }),
            }),
            border_color,
            image: (!path.is_empty()).then(|| UiPanelImage {
                path,
                slice_pixels: slice_pixels.unwrap_or(Vec4::ZERO),
                color: image_color.unwrap_or(Vec4::splat(1.0)),
            }),
        })
    }

    fn read_button(&self, reader: &JsonObjectReader) -> Result<UiButtonStyle> {
        let mut style = UiButtonStyle::default();
        for (look, &(name, _)) in style.looks.iter_mut().zip(UiButtonState::ALL) {
            let read = reader.object(name, |look| {
                Ok(UiButtonLook {
                    panel: self.panel_name(look, "panel")?,
                    text: self.text_name(look, "text")?,
                })
            })?;
            *look = read.ok_or_else(|| {
                reader.error(name, "is required (normal, hovered, pressed and disabled)")
            })?;
        }
        style.click_sound = reader.get("click_sound")?;
        Ok(style)
    }
}

const NOT_A_SIZE: &str = "is in pixels, 0 or more";

fn size(reader: &JsonObjectReader, key: &str, default: f32) -> Result<f32> {
    let pixels = reader.get_or(key, default)?;
    if pixels < 0.0 {
        return Err(reader.error(key, NOT_A_SIZE));
    }
    Ok(pixels)
}

fn merge_files(files: &[Json]) -> ([Json; SECTIONS.len()], Vec<Error>) {
    let mut merged = std::array::from_fn(|_| Json::object());
    let mut problems = Vec::new();
    for file in files {
        if !file.is_object() {
            problems.push(Error::invalid("a style file is one JSON object"));
        }
        for (key, styles) in file.members() {
            let Some(section) = SECTIONS.iter().position(|known| known == key) else {
                problems.push(Error::invalid(describe_unknown_name("key", key, &SECTIONS)));
                continue;
            };
            if !styles.is_object() {
                problems.push(Error::invalid(format!("'{key}' is an object of names")));
            }
            for (name, style) in styles.members() {
                merged[section].set(name, style.clone());
            }
        }
    }
    (merged, problems)
}

fn read_section<T: Clone>(
    section: &Json,
    previous: &Styles<T>,
    problems: &mut Vec<Error>,
    read: impl Fn(&str, &Json) -> Result<T>,
) -> Styles<T> {
    let mut styles = Styles::default();
    for (name, value) in section.members() {
        let id = StringId::new(name);
        let style = read(name, value).map_or_else(
            |error| {
                problems.push(error);
                previous.get(&id).cloned()
            },
            Some,
        );
        styles.extend(style.map(|style| (id, style)));
    }
    styles
}

/// The files the styles are read from, there or not. The later one wins.
pub fn list_style_files(purpose: UiPurpose) -> [&'static str; 2] {
    let of_purpose = match purpose {
        UiPurpose::Runtime => "game://ui/styles.json",
        UiPurpose::Editor => "engine://editor/ui/styles.json",
    };
    ["engine://ui/default_styles.json", of_purpose]
}

/// Fails when a file cannot be read; the errors beside the styles are those of single styles.
pub(crate) fn read_style_files(
    files: &dyn Files,
    purpose: UiPurpose,
    previous: &UiStyles,
) -> Result<(UiStyles, Vec<Error>)> {
    let mut read = Vec::new();
    let mut styles = UiStyles::default();
    let mut problems: Vec<(String, Error)> = Vec::new();
    for path in list_style_files(purpose) {
        let file = files.read_json(path);
        if path.starts_with("game://")
            && let Err(error) = &file
            && error.code == ErrorCode::NotFound
        {
            continue;
        }
        read.push(file.context(format!("style file '{path}'"))?);
        // Read again with each file, so that a problem names the file that brought it.
        let (merged, found) = UiStyles::read(&read, previous);
        styles = merged;
        for problem in found {
            if !problems.iter().any(|(known, _)| *known == problem.message) {
                let message = problem.message.clone();
                problems.push((message, problem.context(format!("style file '{path}'"))));
            }
        }
    }
    let problems = problems.into_iter().map(|(_, problem)| problem);
    Ok((styles, problems.collect()))
}
