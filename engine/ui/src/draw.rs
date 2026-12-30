//! Puts the nodes in the order in which they cover each other, and writes what the renderer draws.

use plana_core::angle::Radians;
use plana_core::math::{Vec2, Vec4};
use plana_core::string_id::StringId;
use plana_core::ui_draw::{
    self, NO_TEXTURE, UiDrawCommand, UiDrawList, UiNineSliceDraw, UiRect, UiRectDraw, UiScissor,
    UiShape, UiTextDraw, pack_color,
};
use plana_world::components::ChildOf;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::Entities;
use plana_world::world::params::{Res, ResMut, Srv, SrvMut};
use rustc_hash::FxHashMap;

use crate::components::{
    Checkbox, DrawingNode, GlobalZIndex, ImageNode, Node, NodeRuntime, Panel, ScrollPosition,
    Slider, TextInput, TextInputRuntime, TextLayout, TextRuntime, TextureNode, UiAnimationPose,
    UiAnimationRuntime, UiCaretStop, UiOpacity, UiOverflow, UiRadialFill, UiTransform,
    UiTransitionRuntime, UiTransitionValues, VideoNode, ZIndex,
};
use crate::controls::{ScrollBar, SliderTrack};
use crate::focus::{UiDrag, UiScrollBarDrag};
use crate::pictures::{Pictures, UiDrawing, UiImageScale, UiShownVideo};
use crate::resources::{NodeTree, UiDrawOutput, UiInput, UiScale, UiScreens, UiTime, UiViewport};
use crate::style::{UiBackground, UiPanelImage, UiPanelStyle, UiStyles, UiTextInputStyle};
use crate::text::TextService;
use crate::text_input::find_caret_stop;

fn fade(opacity: f32) -> Vec4 {
    Vec4::new(1.0, 1.0, 1.0, opacity)
}

/// The part of the display that is left to a node and what is in it.
#[derive(Clone, Copy)]
struct Clip {
    min: Vec2,
    max: Vec2,
}

impl Clip {
    fn whole(display: UiViewport) -> Self {
        Self {
            min: Vec2::ZERO,
            max: Vec2::new(display.width_pixels as f32, display.height_pixels as f32),
        }
    }

    /// What a node leaves to its children.
    fn inside(mut self, node: &Node, placed: &NodeRuntime) -> Self {
        let view = placed.inside_border().moved_by(&placed.draw_transform());
        if node.overflow_x != UiOverflow::Visible {
            self.min.x = self.min.x.max(view.min_pixels.x);
            self.max.x = self.max.x.min(view.max_pixels().x);
        }
        if node.overflow_y != UiOverflow::Visible {
            self.min.y = self.min.y.max(view.min_pixels.y);
            self.max.y = self.max.y.min(view.max_pixels().y);
        }
        self
    }
}

/// Where a node is drawn after its own and its parents' moves.
#[derive(Clone, Copy)]
struct DrawPlace {
    layout_center: Vec2,
    draw_center: Vec2,
    scale: Vec2,
    rotation: Radians,
    opacity: f32,
}

impl DrawPlace {
    const UNMOVED: Self = Self {
        layout_center: Vec2::ZERO,
        draw_center: Vec2::ZERO,
        scale: Vec2::splat(1.0),
        rotation: Radians(0.0),
        opacity: 1.0,
    };

    fn transform(&self) -> ui_draw::UiTransform {
        ui_draw::UiTransform {
            pivot: self.layout_center,
            pivot_position: self.draw_center,
            scale: self.scale,
            rotation: self.rotation,
        }
    }
    fn uniform_scale(&self) -> f32 {
        self.scale.x.min(self.scale.y)
    }
    /// In steps, so that an image is not drawn anew in each frame of an animation, and never below 1.
    fn largest_scale(&self) -> f32 {
        self.scale.abs().max_element().max(1.0).log2().ceil().exp2()
    }
    fn rect(&self, min: Vec2, box_size: Vec2, corner_radii: Vec4) -> UiRect {
        let size = box_size * self.scale;
        UiRect {
            min: self.transform().apply(min + box_size * 0.5) - size * 0.5,
            size,
            corner_radii: corner_radii * self.uniform_scale(),
            rotation: self.rotation,
            ..UiRect::default()
        }
    }
}

struct PanelColors {
    background: Option<Vec4>,
    background_end: Vec4,
    border: Option<Vec4>,
}

impl PanelColors {
    fn of(style: Option<&UiPanelStyle>) -> Self {
        let background = style.and_then(|style| style.background.as_ref());
        Self {
            background: background.map(|background| background.color),
            background_end: background.map_or(Vec4::ZERO, UiBackground::end_color),
            border: style.and_then(|style| style.border_color),
        }
    }
}

/// `None` when nothing of the node is in view.
fn find_scissor(placed: &NodeRuntime) -> Option<UiScissor> {
    let (min, max) = (placed.clip_min_pixels, placed.clip_max_pixels);
    let drawn = placed.drawn_area();
    let (box_min, box_max) = (drawn.min_pixels, drawn.max_pixels());
    let is_hidden = |min, max, box_min, box_max| max <= min || box_max < min || box_min > max;
    if is_hidden(min.x, max.x, box_min.x, box_max.x)
        || is_hidden(min.y, max.y, box_min.y, box_max.y)
    {
        return None;
    }
    let (left, top) = (min.x.floor(), min.y.floor());
    Some(UiScissor {
        x: left as i32,
        y: top as i32,
        width: (max.x.ceil() - left) as u32,
        height: (max.y.ceil() - top) as u32,
    })
}

/// A box of a control, before the node's own move.
struct ControlPart {
    style: StringId,
    min: Vec2,
    size: Vec2,
    corner_radius: f32,
    border_width: f32,
}

/// What the edited text shows besides its letters.
struct EditMarks<'a> {
    style: &'a UiTextInputStyle,
    line_height: f32,
    widest_line: f32,
    selection: (UiCaretStop, UiCaretStop),
    composition: (UiCaretStop, UiCaretStop),
    caret_shows: bool,
}

type Transform<'w> = (
    Option<&'w UiTransform>,
    Option<&'w UiOpacity>,
    Option<&'w UiTransitionRuntime>,
    Option<&'w UiAnimationRuntime>,
);

#[derive(plana_world::SystemParam)]
pub(crate) struct DrawParams<'w> {
    entities: &'w Entities,
    parents: Query<'w, &'static ChildOf>,
    nodes: Query<'w, &'static Node>,
    moves: Query<'w, Transform<'static>>,
    z_indexes: Query<'w, &'static ZIndex>,
    global_z_indexes: Query<'w, &'static GlobalZIndex>,
    panels: Query<'w, &'static Panel>,
    texts: Query<'w, (&'static TextRuntime, Option<&'static TextLayout>)>,
    images: Query<'w, &'static ImageNode>,
    textures: Query<'w, &'static TextureNode>,
    drawings: Query<'w, &'static DrawingNode>,
    videos: Query<'w, &'static VideoNode>,
    radial_fills: Query<'w, &'static UiRadialFill>,
    checkboxes: Query<'w, &'static Checkbox>,
    sliders: Query<'w, &'static Slider>,
    scrolls: Query<'w, &'static ScrollPosition>,
    fields: Query<'w, (&'static TextInput, &'static TextInputRuntime)>,
    scroll_bar_drag: Res<'w, UiScrollBarDrag>,
    drag: Res<'w, UiDrag>,
    input: Res<'w, UiInput>,
    time: Res<'w, UiTime>,
    styles: Res<'w, UiStyles>,
    screens: Res<'w, UiScreens>,
    display: Res<'w, UiViewport>,
    scale: Res<'w, UiScale>,
    text_service: Srv<'w, TextService>,
}

impl DrawParams<'_> {
    fn transition_of(&self, entity: EntityId) -> Option<&UiTransitionValues> {
        let (_, _, transition, _) = self.moves.get(entity)?;
        Some(&transition?.run.as_ref()?.shown)
    }
    fn clip_of(&self, entity: EntityId) -> Option<&UiAnimationPose> {
        let (.., clip) = self.moves.get(entity)?;
        Some(&clip?.run.as_ref()?.pose)
    }

    fn place(&self, entity: EntityId, node: &NodeRuntime, parent: &DrawPlace) -> DrawPlace {
        let mut own = UiTransitionValues::default();
        if let Some(shown) = self.transition_of(entity) {
            own = *shown;
        } else if let Some((transform, opacity, ..)) = self.moves.get(entity) {
            if let Some(transform) = transform {
                own.translation_pixels = transform.translation_pixels;
                own.scale = transform.scale;
                own.rotation = transform.rotation;
            }
            own.opacity = opacity.map_or(1.0, |opacity| opacity.value);
        }
        if let Some(clip) = self.clip_of(entity) {
            own.translation_pixels += clip.translation_pixels;
            own.scale *= clip.scale;
            own.rotation = own.rotation + clip.rotation;
            own.opacity *= clip.opacity;
        }
        let layout_center = node.position_pixels + node.size_pixels * 0.5;
        let moved = layout_center + own.translation_pixels * self.scale.factor;
        DrawPlace {
            layout_center,
            draw_center: parent.transform().apply(moved),
            scale: parent.scale * own.scale,
            rotation: parent.rotation + own.rotation.into(),
            opacity: parent.opacity * own.opacity.clamp(0.0, 1.0),
        }
    }

    /// A playing clip wins over a transition, which wins over the style.
    fn panel_colors(&self, entity: EntityId, style: Option<&UiPanelStyle>) -> PanelColors {
        let mut colors = PanelColors::of(style);
        if let Some(shown) = self
            .transition_of(entity)
            .filter(|_| self.panels.contains(entity))
        {
            let is_filled = shown.fill_color.w > 0.0 || shown.fill_end_color.w > 0.0;
            colors = PanelColors {
                background: is_filled.then_some(shown.fill_color),
                background_end: shown.fill_end_color,
                border: Some(shown.border_color).filter(|color| color.w > 0.0),
            };
        }
        if let Some(clip) = self.clip_of(entity) {
            if let Some(fill) = clip.fill_color {
                colors.background = Some(fill);
                colors.background_end = fill;
            }
            colors.border = clip.border_color.or(colors.border);
        }
        colors
    }

    /// `None` for a text without a style.
    fn text_color(&self, entity: EntityId, text: &TextRuntime) -> Option<Vec4> {
        let own = self.styles.texts.get(&text.style?)?.color;
        let transition = self.transition_of(entity).map(|shown| shown.text_color);
        let clip = self.clip_of(entity).and_then(|clip| clip.text_color);
        Some(clip.or(transition).unwrap_or(own))
    }

    fn sweep(&self, entity: EntityId, rect: &mut UiRect) {
        if let Some(fill) = self.radial_fills.get(entity) {
            rect.radial_fraction = fill.fraction.clamp(0.0, 1.0);
            rect.radial_start = fill.start.into();
        }
    }

    fn edit_marks(&self, entity: EntityId, text: &TextRuntime) -> Option<EditMarks<'_>> {
        const CARET_BLINK_SEC: f64 = 0.5;
        let field = self.entities.resolve(&self.parents.get(entity)?.parent)?;
        let (input, state) = self.fields.get(field)?;
        let style = self.styles.text_inputs.get(&input.style)?;
        if !state.editing {
            return None;
        }
        // Until something is typed, the letters are those of the placeholder.
        let is_typed = !input.text.is_empty() || !state.composition.is_empty();
        let at = |byte| {
            if is_typed {
                find_caret_stop(&text.caret_stops, byte)
            } else {
                UiCaretStop::default()
            }
        };
        let (caret, anchor) = (state.caret_byte, state.anchor_byte);
        let still_sec = (self.time.elapsed_sec - state.caret_moved_sec).max(0.0);
        Some(EditMarks {
            style,
            line_height: text.line_height_pixels,
            widest_line: text.size_pixels.x,
            selection: (at(caret.min(anchor)), at(caret.max(anchor))),
            composition: (at(caret), at(caret + state.composition.len() as u32)),
            caret_shows: still_sec % (2.0 * CARET_BLINK_SEC) < CARET_BLINK_SEC,
        })
    }
}

/// Draws one node.
struct Painter<'a, 'w> {
    params: &'a DrawParams<'w>,
    pictures: &'a mut Pictures,
    out: &'a mut UiDrawList,
    entity: EntityId,
    node: &'a NodeRuntime,
    place: DrawPlace,
    scissor: UiScissor,
}

impl Painter<'_, '_> {
    fn scale(&self) -> f32 {
        self.params.scale.factor
    }

    fn add_panel(&mut self, style: Option<&UiPanelStyle>, colors: &PanelColors, mut rect: UiRect) {
        let fade = fade(self.place.opacity);
        if colors.border.is_none() {
            rect.border_width = 0.0;
        }
        if colors.background.is_none() && rect.border_width <= 0.0 {
            return;
        }
        rect.border_color = colors.border.map_or(0, |color| pack_color(color * fade));
        let gradient = style
            .and_then(|style| style.background.as_ref())
            .and_then(|background| background.gradient);
        if let Some(gradient) = gradient
            && colors
                .background
                .is_some_and(|start| start != colors.background_end)
        {
            rect.gradient_direction = gradient.direction;
            rect.gradient_end_color = pack_color(colors.background_end * fade);
        }
        self.out.add_rect(&UiRectDraw {
            rect,
            fill_color: colors
                .background
                .map_or(0, |color| pack_color(color * fade)),
            scissor: Some(self.scissor),
            ..UiRectDraw::default()
        });
    }

    fn add_panel_image(&mut self, image: &UiPanelImage, min: Vec2, size: Vec2) {
        let shown = if image.slice_pixels == Vec4::ZERO {
            UiImageScale::FillsBox(size * self.place.largest_scale())
        } else {
            UiImageScale::PerPixel(self.params.scale.factor * self.place.largest_scale())
        };
        let Some(found) = self.pictures.image(&image.path, shown) else {
            return;
        };
        self.out.add_nine_slice(&UiNineSliceDraw {
            min,
            size,
            slice_image_pixels: image.slice_pixels,
            image_size_pixels: found.size_pixels,
            scale: self.params.scale.factor,
            color: pack_color(image.color * fade(self.place.opacity)),
            texture: found.texture,
            transform: self.place.transform(),
            scissor: Some(self.scissor),
        });
    }

    fn draw_panel(&mut self) {
        let params = self.params;
        let panel = params.panels.get(self.entity);
        let style = panel.and_then(|panel| params.styles.panels.get(&panel.style));
        let node = self.node;
        let (min, size) = (node.position_pixels, node.size_pixels);
        let mut rect = self.place.rect(min, size, node.border_radius_pixels);
        rect.border_width = node.border_pixels * self.place.uniform_scale();
        params.sweep(self.entity, &mut rect);
        self.add_panel(style, &params.panel_colors(self.entity, style), rect);
        if let Some(image) = style.and_then(|style| style.image.as_ref()) {
            self.add_panel_image(image, min, size);
        }
    }

    fn draw_part(&mut self, part: &ControlPart) {
        let params = self.params;
        let Some(style) = params.styles.panels.get(&part.style) else {
            return;
        };
        if part.size.x <= 0.0 || part.size.y <= 0.0 {
            return;
        }
        let radii = Vec4::splat(part.corner_radius);
        let mut rect = self.place.rect(part.min, part.size, radii);
        rect.border_width = part.border_width * self.place.uniform_scale();
        self.add_panel(Some(style), &PanelColors::of(Some(style)), rect);
        if let Some(image) = &style.image {
            self.add_panel_image(image, part.min, part.size);
        }
    }

    fn draw_checkbox(&mut self, checkbox: &Checkbox) {
        let params = self.params;
        let Some(style) = params.styles.checkboxes.get(&checkbox.style) else {
            return;
        };
        let scale = self.scale();
        let box_size = style.box_size_pixels * scale;
        let mut part = ControlPart {
            style: style.box_panel,
            min: Vec2::new(
                self.node.inside_border().min_pixels.x,
                self.node.position_pixels.y + (self.node.size_pixels.y - box_size) * 0.5,
            ),
            size: Vec2::splat(box_size),
            corner_radius: style.corner_radius_pixels * scale,
            border_width: style.border_pixels * scale,
        };
        self.draw_part(&part);
        if checkbox.checked {
            let inset = style.check_inset_pixels * scale;
            part.style = style.check;
            part.min += Vec2::splat(inset);
            part.size -= Vec2::splat(2.0 * inset);
            part.corner_radius = (part.corner_radius - inset).max(0.0);
            self.draw_part(&part);
        }
    }

    fn draw_slider(&mut self, slider: &Slider) {
        let params = self.params;
        let Some(style) = params.styles.sliders.get(&slider.style) else {
            return;
        };
        let scale = self.scale();
        let track = SliderTrack::new(self.node, style, scale);
        let thumb_x = track.thumb_x(slider.fraction());
        let mut part = ControlPart {
            style: style.track,
            min: track.min,
            size: track.size,
            corner_radius: style.corner_radius_pixels * scale,
            border_width: style.border_pixels * scale,
        };
        self.draw_part(&part);
        part.style = style.fill;
        part.size.x = thumb_x - track.min.x;
        self.draw_part(&part);
        part.style = style.thumb;
        part.min = Vec2::new(thumb_x, track.travel_start.y) - track.thumb_size * 0.5;
        part.size = track.thumb_size;
        self.draw_part(&part);
    }

    fn draw_scroll_bar(&mut self) {
        let params = self.params;
        let scroll = params.scrolls.get(self.entity);
        let style = scroll.and_then(|scroll| params.styles.scroll_bars.get(&scroll.bar?));
        let Some(style) = style else {
            return;
        };
        let scale = self.scale();
        let Some(bar) = ScrollBar::new(self.node, style, scale) else {
            return;
        };
        let dragged = params.scroll_bar_drag.held();
        let dragged = dragged.and_then(|drag| params.entities.resolve(&drag.node));
        let is_dragged = dragged == Some(self.entity);
        let corner_radius = style.corner_radius_pixels * scale;
        self.draw_part(&ControlPart {
            style: style.track,
            min: bar.track_min,
            size: bar.track_size,
            corner_radius,
            border_width: 0.0,
        });
        self.draw_part(&ControlPart {
            style: if is_dragged {
                style.thumb_dragged
            } else {
                style.thumb
            },
            min: bar.thumb_min,
            size: bar.thumb_size,
            corner_radius,
            border_width: 0.0,
        });
    }

    fn draw_drawing(out: &mut UiDrawList, drawing: &UiDrawing, over: &UiRectDraw, opacity: f32) {
        if drawing.indices.is_empty() {
            return;
        }
        let size = drawing.size_pixels;
        let stretch = ui_draw::UiTransform {
            pivot: size * 0.5,
            pivot_position: over.rect.min + over.rect.size * 0.5,
            scale: Vec2::new(over.rect.size.x / size.x, over.rect.size.y / size.y),
            rotation: over.rect.rotation,
        };
        out.commands.push(UiDrawCommand {
            first_index: out.indices.len() as u32,
            index_count: drawing.indices.len() as u32,
            vertex_offset: out.vertices.len() as i32,
            scissor: over.scissor.unwrap_or_default(),
            texture: NO_TEXTURE,
            shape: UiShape::Triangles,
        });
        out.vertices.extend(drawing.vertices.iter().map(|vertex| {
            let [red, green, blue, alpha] = vertex.color.to_le_bytes();
            let faded = (f32::from(alpha) * opacity).round() as u8;
            ui_draw::UiVertex {
                position: stretch.apply(vertex.position),
                color: u32::from_le_bytes([red, green, blue, faded]),
                ..*vertex
            }
        }));
        out.indices.extend_from_slice(&drawing.indices);
    }

    fn draw_pictures(&mut self) {
        let (params, entity, node) = (self.params, self.entity, self.node);
        let radii = node.border_radius_pixels;
        let fade = fade(self.place.opacity);
        let mut picture = UiRectDraw {
            rect: self
                .place
                .rect(node.position_pixels, node.size_pixels, radii),
            fill_color: pack_color(fade),
            scissor: Some(self.scissor),
            ..UiRectDraw::default()
        };
        params.sweep(entity, &mut picture.rect);
        let shown = UiImageScale::FillsBox(node.size_pixels * self.place.largest_scale());
        if let Some(node) = params.images.get(entity)
            && !node.image.is_empty()
            && let Some(image) = self.pictures.image(&node.image, shown)
        {
            let tint = (node.color).and_then(|color| params.styles.palette.get(&color));
            self.out.add_rect(&UiRectDraw {
                texture: image.texture,
                fill_color: tint.map_or(picture.fill_color, |tint| pack_color(*tint * fade)),
                ..picture
            });
        }
        if let Some(node) = params.textures.get(entity)
            && let Some(image) = self.pictures.textures.get(&node.texture)
            && image.texture != NO_TEXTURE
        {
            picture.texture = image.texture;
            self.out.add_rect(&picture);
        }
        if let Some(node) = params.drawings.get(entity)
            && let Some(drawing) = self.pictures.drawings.get(&node.drawing)
        {
            Self::draw_drawing(self.out, drawing, &picture, self.place.opacity);
        }
        if let Some(node) = params.videos.get(entity)
            && !node.video.is_empty()
            && let Some(frame) = self.pictures.video_frame(UiShownVideo {
                node: entity,
                video: node.video.clone(),
                r#loop: node.r#loop,
                finished_action: node.finished_action,
            })
        {
            picture.texture = frame.brightness_texture;
            let (blue, red) = (frame.chroma_blue_texture, frame.chroma_red_texture);
            self.out.add_video(&picture, blue, red);
        }
    }

    /// Between two places in the text, over every line from the first to the last, `top` pixels from the line's top.
    fn draw_span(
        &mut self,
        marks: &EditMarks,
        style: StringId,
        (from, to): (UiCaretStop, UiCaretStop),
        top: f32,
    ) {
        let origin = self.node.inside_padding().min_pixels;
        for line in from.line..=to.line {
            let left = if line == from.line {
                from.x_pixels
            } else {
                0.0
            };
            let right = if line == to.line {
                to.x_pixels
            } else {
                marks.widest_line
            };
            self.draw_part(&ControlPart {
                style,
                min: origin + Vec2::new(left, line as f32 * marks.line_height + top),
                size: Vec2::new(right - left, marks.line_height - top),
                corner_radius: 0.0,
                border_width: 0.0,
            });
        }
    }

    fn draw_letters(&mut self, text: &TextRuntime, layout: Option<&TextLayout>) {
        let params = self.params;
        let Some(color) = params.text_color(self.entity, text) else {
            return;
        };
        if text.glyphs.is_empty() {
            return;
        }
        let opacity = self.place.opacity;
        let letters = UiTextDraw {
            quads: &text.glyphs,
            offset: self.node.inside_padding().min_pixels,
            color: pack_color(color * fade(opacity)),
            texture: params.text_service.atlas_texture,
            transform: self.place.transform(),
            scissor: Some(self.scissor),
            visible_ratio: layout.map_or(1.0, |layout| layout.visible_ratio),
            grow_pixels: 0.0,
        };
        let style = (text.style).and_then(|style| params.styles.texts.get(&style));
        if let Some(style) = style.filter(|style| style.outline_pixels > 0.0) {
            self.out.add_sdf_text(&UiTextDraw {
                grow_pixels: style.outline_pixels * self.scale() * self.place.uniform_scale(),
                color: pack_color(style.outline_color * fade(color.w * opacity)),
                ..letters
            });
        }
        self.out.add_sdf_text(&letters);
    }

    fn draw_text(&mut self) {
        let params = self.params;
        let Some((text, layout)) = params.texts.get(self.entity) else {
            return;
        };
        let Some(marks) = params.edit_marks(self.entity, text) else {
            self.draw_letters(text, layout);
            return;
        };
        self.draw_span(&marks, marks.style.selection, marks.selection, 0.0);
        self.draw_letters(text, layout);
        let thickness = marks.style.caret_width_pixels * self.scale();
        let underline_top = marks.line_height - thickness;
        self.draw_span(&marks, marks.style.caret, marks.composition, underline_top);
        if marks.caret_shows {
            let (_, caret) = marks.composition;
            let caret_top = caret.line as f32 * marks.line_height;
            let origin = self.node.inside_padding().min_pixels;
            self.draw_part(&ControlPart {
                style: marks.style.caret,
                min: origin + Vec2::new(caret.x_pixels, caret_top),
                size: Vec2::new(thickness, marks.line_height),
                corner_radius: 0.0,
                border_width: 0.0,
            });
        }
    }

    fn draw_node(&mut self) {
        let params = self.params;
        self.draw_panel();
        if let Some(checkbox) = params.checkboxes.get(self.entity) {
            self.draw_checkbox(checkbox);
        }
        if let Some(slider) = params.sliders.get(self.entity) {
            self.draw_slider(slider);
        }
        self.draw_pictures();
        self.draw_text();
    }
}

/// A node that is drawn over the rest of its screen.
struct DeferredNode {
    entity: EntityId,
    parent: DrawPlace,
    z_index: i32,
}

/// Goes through the nodes from the back to the front.
struct Walk<'a, 'w, 'q, 'n> {
    params: &'a DrawParams<'w>,
    tree: &'a NodeTree,
    nodes: Query<'q, &'n mut NodeRuntime>,
    pictures: &'a mut Pictures,
    out: &'a mut UiDrawList,
    /// The dragged node, with how far the pointer took it.
    dragged: Option<(EntityId, Vec2)>,
    deferred: Vec<DeferredNode>,
    next_index: u32,
}

impl<'w> Walk<'_, 'w, '_, '_> {
    /// Whether the node waits until the rest of its screen is drawn. What it is in does not clip it then.
    fn defer(&mut self, entity: EntityId, parent: &DrawPlace) -> bool {
        let mut parent = *parent;
        let z_index = if let Some(global) = self.params.global_z_indexes.get(entity) {
            global.value
        } else if let Some((_, moved)) = self.dragged.filter(|(node, _)| *node == entity) {
            parent.draw_center += moved;
            i32::MAX
        } else {
            return false;
        };
        self.deferred.push(DeferredNode {
            entity,
            parent,
            z_index,
        });
        true
    }

    fn draw(&mut self, entity: EntityId, parent: &DrawPlace, clip: Clip) {
        let Some(stored) = self.nodes.get_mut(entity) else {
            return;
        };
        let place = self.params.place(entity, stored, parent);
        stored.draw_center_pixels = place.draw_center;
        stored.draw_scale = place.scale;
        stored.draw_rotation = place.rotation;
        stored.draw_opacity = place.opacity;
        stored.clip_min_pixels = clip.min;
        stored.clip_max_pixels = clip.max;
        if stored.shown {
            stored.stack_index = self.next_index;
            self.next_index += 1;
        }
        let node = stored.clone();
        if let Some(mut painter) = self.painter(entity, &node, place) {
            painter.draw_node();
        }
        let inside = self.params.nodes.get(entity);
        let inside = inside.map_or(clip, |own| clip.inside(own, &node));
        let tree = self.tree;
        for child in tree.children(entity) {
            if !self.defer(*child, &place) {
                self.draw(*child, &place, inside);
            }
        }
        if let Some(mut painter) = self.painter(entity, &node, place) {
            painter.draw_scroll_bar();
        }
    }

    /// `None` when nothing of the node shows.
    fn painter<'p>(
        &'p mut self,
        entity: EntityId,
        node: &'p NodeRuntime,
        place: DrawPlace,
    ) -> Option<Painter<'p, 'w>> {
        Some(Painter {
            scissor: find_scissor(node).filter(|_| node.is_visible())?,
            params: self.params,
            pictures: self.pictures,
            out: self.out,
            entity,
            node,
            place,
        })
    }

    fn draw_screen(&mut self, roots: &[EntityId]) {
        let display = Clip::whole(*self.params.display);
        for root in roots {
            if !self.defer(*root, &DrawPlace::UNMOVED) {
                self.draw(*root, &DrawPlace::UNMOVED, display);
            }
        }
        while !self.deferred.is_empty() {
            let mut round = std::mem::take(&mut self.deferred);
            round.sort_by_key(|node| node.z_index);
            for node in round {
                self.draw(node.entity, &node.parent, display);
            }
        }
    }
}

/// Sorts the nodes as they cover each other, and returns the screen of each root.
fn sort_for_drawing(params: &DrawParams, tree: &mut NodeTree) -> FxHashMap<EntityId, usize> {
    let z_index = |entity: &EntityId| params.z_indexes.get(*entity).map_or(0, |z| z.value);
    let mut screen_of = FxHashMap::default();
    for (index, layer) in params.screens.layers.iter().enumerate() {
        let roots = layer.roots.iter();
        screen_of.extend(roots.filter_map(|root| Some((params.entities.resolve(root)?, index))));
    }
    let screen = |root: &EntityId| *screen_of.get(root).unwrap_or(&0);
    tree.roots.sort_by_key(|root| (screen(root), z_index(root)));
    for (_, children) in tree.siblings_mut() {
        children.sort_by_key(z_index);
    }
    screen_of
}

pub(crate) fn draw_nodes(
    params: DrawParams,
    nodes: Query<&mut NodeRuntime>,
    mut tree: ResMut<NodeTree>,
    mut pictures: SrvMut<Pictures>,
    mut output: ResMut<UiDrawOutput>,
) {
    let out = &mut output.draw_list;
    out.clear();
    out.display_width = params.display.width_pixels;
    out.display_height = params.display.height_pixels;
    let screen_of = sort_for_drawing(&params, &mut tree);
    let dragged = params.drag.started().and_then(|drag| {
        let moved = params.input.pointer_pixels? - drag.start_pixels;
        Some((params.entities.resolve(&drag.source)?, moved))
    });
    let mut walk = Walk {
        params: &params,
        tree: &tree,
        nodes,
        pictures: &mut pictures,
        out,
        dragged,
        deferred: Vec::new(),
        next_index: 0,
    };
    let screens = tree
        .roots
        .chunk_by(|a, b| screen_of.get(a).unwrap_or(&0) == screen_of.get(b).unwrap_or(&0));
    for roots in screens {
        walk.draw_screen(roots);
    }
}
