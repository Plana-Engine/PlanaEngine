//! Gives each node its place and size by flexbox.

use plana_core::math::{Vec2, Vec4};
use plana_world::components::{ChildOf, Visibility, VisibilityMode};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::params::{Res, ResMut, SrvMut};
use plana_world::world::{Entities, Service};
use rustc_hash::FxHashMap;
use taffy::prelude::{
    AlignContent, AlignItems, AvailableSpace, Dimension, Display, FlexDirection, FlexWrap,
    LengthPercentage, LengthPercentageAuto, NodeId, Position, Rect, Size, Style, TaffyMaxContent,
    TaffyTree,
};
use taffy::{Layout, TaffyError, compute_leaf_layout};

use crate::UiKey;
use crate::components::{
    DropdownRuntime, GlobalZIndex, InteractionRuntime, MenuRuntime, Node, NodeRuntime, Popup,
    ScrollPosition, TabPage, Tabs, Text, TextLayout, TextRuntime, Tooltip, UiAlignContent,
    UiAlignItems, UiAlignSelf, UiDisplay, UiFlexDirection, UiFlexWrap, UiJustifyContent,
    UiListRuntime, UiOverflow, UiPositionType, UiWorldAnchor,
};
use crate::resources::{
    FileOrder, NodeTree, UiCamera, UiSafeArea, UiScale, UiTime, UiViewport, UiWorldView,
};
use crate::style::UiStyles;
use crate::text::{TextLook, TextService, note_missing_style};
use crate::values::UiLength;

/// The boxes of the last frame, so that only what changed is computed again.
pub(crate) struct LayoutService {
    boxes: TaffyTree<EntityId>,
    nodes: FxHashMap<EntityId, LaidNode>,
}

struct LaidNode {
    id: NodeId,
    /// For a root: the whole safe area around it.
    area: Option<NodeId>,
    seen_frame: u64,
    /// On whole pixels.
    layout: Layout,
}

impl Service for LayoutService {
    const SERVICE_NAME: &'static str = "UiLayout";
    type Key = UiKey;
}

impl LayoutService {
    pub fn new() -> Self {
        let mut boxes = TaffyTree::new();
        // taffy 0.17 does not forget the absolute children of a box that turns into a leaf or hides, and its rounding
        // stops the program once one of them is gone.
        boxes.disable_rounding();
        Self {
            boxes,
            nodes: FxHashMap::default(),
        }
    }

    pub fn node_count(&self) -> usize {
        self.nodes.len()
    }

    fn update_box(&mut self, entity: EntityId, style: Style, frame: u64) -> Result<(), TaffyError> {
        if let Some(node) = self.nodes.get_mut(&entity) {
            node.seen_frame = frame;
            if *self.boxes.style(node.id)? != style {
                self.boxes.set_style(node.id, style)?;
            }
        } else {
            let node = LaidNode {
                id: self.boxes.new_leaf_with_context(style, entity)?,
                area: None,
                seen_frame: frame,
                layout: Layout::new(),
            };
            self.nodes.insert(entity, node);
        }
        Ok(())
    }

    /// Taffy keeps a list of what stands absolutely in a box, and does not clear it while the box is hidden or once it
    /// is empty. It would then look for a box that is gone, so a box that loses a child is made anew.
    fn renew_boxes_that_lost_a_child(&mut self, tree: &NodeTree) -> Result<(), TaffyError> {
        let mut renewed = Vec::new();
        for (entity, node) in &self.nodes {
            let children = tree.children(*entity);
            let is_kept = |id: &NodeId| children.iter().any(|child| self.nodes[child].id == *id);
            if !self.boxes.children(node.id)?.iter().all(is_kept) {
                renewed.push(*entity);
            }
        }
        for entity in renewed {
            if let Some(node) = self.nodes.get_mut(&entity) {
                let style = self.boxes.style(node.id)?.clone();
                self.boxes.remove(node.id)?;
                node.id = self.boxes.new_leaf_with_context(style, entity)?;
            }
        }
        Ok(())
    }

    fn remove_unseen(&mut self, frame: u64) -> Result<(), TaffyError> {
        let unseen = self
            .nodes
            .extract_if(|_, node| node.seen_frame != frame)
            .flat_map(|(_, node)| [Some(node.id), node.area]);
        for id in unseen.flatten() {
            self.boxes.remove(id)?;
        }
        Ok(())
    }

    fn link(&mut self, parent: NodeId, children: &[NodeId]) -> Result<(), TaffyError> {
        if self.boxes.children(parent)? != children {
            self.boxes.set_children(parent, children)?;
        }
        Ok(())
    }

    fn link_children(&mut self, tree: &NodeTree) -> Result<(), TaffyError> {
        let links: Vec<(NodeId, Vec<NodeId>)> = self
            .nodes
            .iter()
            .map(|(entity, node)| {
                let children = tree.children(*entity).iter();
                (
                    node.id,
                    children.map(|child| self.nodes[child].id).collect(),
                )
            })
            .collect();
        for (parent, children) in &links {
            self.link(*parent, children)?;
        }
        Ok(())
    }

    /// Puts the edges on whole pixels, so that boxes side by side stay so. `parent_edge` is not rounded yet.
    fn round_boxes(
        &mut self,
        tree: &NodeTree,
        entity: EntityId,
        parent_edge: Vec2,
    ) -> Result<(), TaffyError> {
        let Some(node) = self.nodes.get_mut(&entity) else {
            return Ok(());
        };
        let mut layout = *self.boxes.layout(node.id)?;
        let start = parent_edge + Vec2::new(layout.location.x, layout.location.y);
        let end = start + Vec2::new(layout.size.width, layout.size.height);
        layout.location.x = to_pixel(start.x) - to_pixel(parent_edge.x);
        layout.location.y = to_pixel(start.y) - to_pixel(parent_edge.y);
        layout.size.width = to_pixel(end.x) - to_pixel(start.x);
        layout.size.height = to_pixel(end.y) - to_pixel(start.y);
        for inset in [&mut layout.border, &mut layout.padding] {
            inset.left = to_pixel(start.x + inset.left) - to_pixel(start.x);
            inset.top = to_pixel(start.y + inset.top) - to_pixel(start.y);
            inset.right = to_pixel(end.x) - to_pixel(end.x - inset.right);
            inset.bottom = to_pixel(end.y) - to_pixel(end.y - inset.bottom);
        }
        node.layout = layout;
        for child in tree.children(entity) {
            self.round_boxes(tree, *child, start)?;
        }
        Ok(())
    }

    fn compute(
        &mut self,
        root: EntityId,
        area_pixels: Vec2,
        texts: &mut TextService,
    ) -> Result<(), TaffyError> {
        let Some(node) = self.nodes.get_mut(&root) else {
            return Ok(());
        };
        let style = Style {
            size: Size {
                width: Dimension::length(area_pixels.x),
                height: Dimension::length(area_pixels.y),
            },
            ..Style::default()
        };
        let area = match node.area {
            Some(area) => area,
            None => *node.area.insert(self.boxes.new_leaf(style.clone())?),
        };
        let id = node.id;
        if *self.boxes.style(area)? != style {
            self.boxes.set_style(area, style)?;
        }
        self.link(area, &[id])?;
        self.boxes.compute_layout_with_measure(
            area,
            Size::MAX_CONTENT,
            |inputs, _, entity, style| {
                compute_leaf_layout(
                    inputs,
                    style,
                    |_, _| 0.0,
                    |known, available| {
                        let most_width = known.width.or(match available.width {
                            AvailableSpace::Definite(width) => Some(width),
                            AvailableSpace::MinContent => Some(0.0),
                            AvailableSpace::MaxContent => None,
                        });
                        let text =
                            entity.map_or(Vec2::ZERO, |entity| texts.measure(*entity, most_width));
                        Size {
                            width: known.width.unwrap_or(text.x),
                            height: known.height.unwrap_or(text.y),
                        }
                    },
                )
            },
        )
    }
}

/// The display pixels that a length is.
struct Scaled(f32);

impl Scaled {
    /// `None` for `auto`.
    fn length(&self, length: UiLength) -> Option<LengthPercentage> {
        match length {
            UiLength::Auto => None,
            UiLength::Px(pixels) => Some(LengthPercentage::length(pixels * self.0)),
            UiLength::Percent(share) => Some(LengthPercentage::percent(share / 100.0)),
        }
    }
    fn or_zero(&self, length: UiLength) -> LengthPercentage {
        self.length(length)
            .unwrap_or_else(|| LengthPercentage::length(0.0))
    }
    fn or_auto(&self, length: UiLength) -> LengthPercentageAuto {
        self.length(length)
            .map_or_else(LengthPercentageAuto::auto, Into::into)
    }
    fn size(&self, length: UiLength) -> Dimension {
        self.length(length).map_or_else(Dimension::auto, Into::into)
    }

    fn style(&self, node: &Node, scroll_bar_pixels: f32) -> Style {
        let border = LengthPercentage::length(node.border_pixels * self.0);
        let (margin, padding) = (&node.margin, &node.padding);
        Style {
            display: match node.display {
                UiDisplay::Flex => Display::Flex,
                UiDisplay::None => Display::None,
            },
            position: match node.position_type {
                UiPositionType::Relative => Position::Relative,
                UiPositionType::Absolute => Position::Absolute,
            },
            inset: Rect {
                left: self.or_auto(node.left),
                right: self.or_auto(node.right),
                top: self.or_auto(node.top),
                bottom: self.or_auto(node.bottom),
            },
            size: Size {
                width: self.size(node.width),
                height: self.size(node.height),
            },
            // A node shrinks below its content unless its file says otherwise.
            min_size: Size {
                width: self.or_zero(node.min_width).into(),
                height: self.or_zero(node.min_height).into(),
            },
            max_size: Size {
                width: self.or_auto(node.max_width),
                height: self.or_auto(node.max_height),
            },
            margin: Rect {
                left: self.or_auto(margin.left),
                right: self.or_auto(margin.right),
                top: self.or_auto(margin.top),
                bottom: self.or_auto(margin.bottom),
            },
            padding: Rect {
                left: self.or_zero(padding.left),
                right: self.or_zero(padding.right),
                top: self.or_zero(padding.top),
                bottom: self.or_zero(padding.bottom),
            },
            // The scroll bar has its room there, because a border also holds absolute children (a virtual list's rows)
            // back; padding does not.
            border: Rect {
                right: LengthPercentage::length(node.border_pixels * self.0 + scroll_bar_pixels),
                left: border,
                top: border,
                bottom: border,
            },
            gap: Size {
                width: self.or_zero(node.column_gap),
                height: self.or_zero(node.row_gap),
            },
            flex_direction: match node.flex_direction {
                UiFlexDirection::Row => FlexDirection::Row,
                UiFlexDirection::Column => FlexDirection::Column,
                UiFlexDirection::RowReverse => FlexDirection::RowReverse,
                UiFlexDirection::ColumnReverse => FlexDirection::ColumnReverse,
            },
            flex_wrap: match node.flex_wrap {
                UiFlexWrap::NoWrap => FlexWrap::NoWrap,
                UiFlexWrap::Wrap => FlexWrap::Wrap,
                UiFlexWrap::WrapReverse => FlexWrap::WrapReverse,
            },
            flex_grow: node.flex_grow_factor,
            flex_shrink: node.flex_shrink_factor,
            flex_basis: self.size(node.flex_basis),
            align_items: match node.align_items {
                UiAlignItems::Stretch => AlignItems::STRETCH,
                UiAlignItems::FlexStart => AlignItems::FLEX_START,
                UiAlignItems::FlexEnd => AlignItems::FLEX_END,
                UiAlignItems::Center => AlignItems::CENTER,
                UiAlignItems::Baseline => AlignItems::BASELINE,
            },
            align_self: match node.align_self {
                UiAlignSelf::Auto => None,
                UiAlignSelf::Stretch => Some(AlignItems::STRETCH),
                UiAlignSelf::FlexStart => Some(AlignItems::FLEX_START),
                UiAlignSelf::FlexEnd => Some(AlignItems::FLEX_END),
                UiAlignSelf::Center => Some(AlignItems::CENTER),
                UiAlignSelf::Baseline => Some(AlignItems::BASELINE),
            },
            align_content: match node.align_content {
                UiAlignContent::FlexStart => AlignContent::FLEX_START,
                UiAlignContent::FlexEnd => AlignContent::FLEX_END,
                UiAlignContent::Center => AlignContent::CENTER,
                UiAlignContent::Stretch => AlignContent::STRETCH,
                UiAlignContent::SpaceBetween => AlignContent::SPACE_BETWEEN,
                UiAlignContent::SpaceAround => AlignContent::SPACE_AROUND,
                UiAlignContent::SpaceEvenly => AlignContent::SPACE_EVENLY,
            },
            justify_content: match node.justify_content {
                UiJustifyContent::FlexStart => AlignContent::FLEX_START,
                UiJustifyContent::FlexEnd => AlignContent::FLEX_END,
                UiJustifyContent::Center => AlignContent::CENTER,
                UiJustifyContent::SpaceBetween => AlignContent::SPACE_BETWEEN,
                UiJustifyContent::SpaceAround => AlignContent::SPACE_AROUND,
                UiJustifyContent::SpaceEvenly => AlignContent::SPACE_EVENLY,
            },
            ..Style::default()
        }
    }
}

/// A root fills the safe area where its file gives it no size.
fn fill_area(style: Style, node: &Node) -> Style {
    Style {
        position: Position::Relative,
        flex_grow: if node.width == UiLength::Auto {
            1.0
        } else {
            0.0
        },
        flex_shrink: 0.0,
        align_self: Some(AlignItems::STRETCH),
        ..style
    }
}

fn is_shown_by(own: Option<&Visibility>, parent_shown: bool) -> bool {
    match own.map(|own| own.value) {
        None | Some(VisibilityMode::Inherited) => parent_shown,
        Some(VisibilityMode::Visible) => true,
        Some(VisibilityMode::Hidden) => false,
    }
}

/// Where a point of the world is on the display; `None` out of view.
fn project_anchor(anchor: &UiWorldAnchor, camera: &UiCamera, display_pixels: Vec2) -> Option<Vec2> {
    let offset = anchor.position.offset_from(camera.position).as_vec3();
    if anchor.max_distance_m > 0.0 && offset.length() > anchor.max_distance_m {
        return None;
    }
    let clip = camera.relative_view_projection * offset.extend(1.0);
    if clip.w <= 0.0 || clip.z < 0.0 {
        return None;
    }
    let share = Vec2::new(1.0 + clip.x / clip.w, 1.0 - clip.y / clip.w) * 0.5;
    Some(share * display_pixels)
}

/// What a node hands to its children.
#[derive(Clone, Copy)]
struct Frame {
    position_pixels: Vec2,
    clip_min_pixels: Vec2,
    clip_max_pixels: Vec2,
    shown: bool,
    displayed: bool,
}

#[derive(plana_world::SystemParam)]
pub(crate) struct LayoutParams<'w> {
    entities: &'w Entities,
    nodes: Query<'w, (EntityId, &'static Node)>,
    visibility: Query<'w, &'static Visibility>,
    scrolls: Query<'w, &'static ScrollPosition>,
    lists: Query<'w, &'static UiListRuntime>,
    anchors: Query<'w, &'static UiWorldAnchor>,
    tooltips: Query<'w, &'static Tooltip>,
    popups: Query<'w, &'static Popup>,
    global_z: Query<'w, &'static GlobalZIndex>,
    parents: Query<'w, &'static ChildOf>,
    pages: Query<'w, &'static TabPage>,
    tabs: Query<'w, &'static Tabs>,
    texts: Query<'w, (EntityId, &'static TextRuntime, Option<&'static TextLayout>)>,
    text_nodes: Query<'w, &'static Text>,
    pointed: Query<'w, &'static InteractionRuntime>,
    dropdowns: Query<'w, &'static DropdownRuntime>,
    menus: Query<'w, &'static MenuRuntime>,
    styles: Res<'w, UiStyles>,
    scale: Res<'w, UiScale>,
    safe_area: Res<'w, UiSafeArea>,
    display: Res<'w, UiViewport>,
    view: Res<'w, UiWorldView>,
    time: Res<'w, UiTime>,
    file_order: Res<'w, FileOrder>,
}

impl LayoutParams<'_> {
    fn parent_of(&self, entity: EntityId) -> Option<EntityId> {
        self.entities.resolve(&self.parents.get(entity)?.parent)
    }

    fn parent_node(&self, entity: EntityId) -> Option<EntityId> {
        self.parent_of(entity)
            .filter(|parent| self.nodes.contains(*parent))
    }

    fn is_unselected_page(&self, entity: EntityId) -> bool {
        let Some(page) = self.pages.get(entity) else {
            return false;
        };
        let tabs = self.parent_of(entity).and_then(|tabs| self.tabs.get(tabs));
        tabs.is_some_and(|tabs| tabs.selected != page.name)
    }

    fn display_of(&self, entity: EntityId, node: &Node) -> UiDisplay {
        if self.is_unselected_page(entity) {
            UiDisplay::None
        } else {
            node.display
        }
    }

    /// Kept free whether the bar shows or not, so rows do not change width when it comes and goes.
    fn scroll_bar_pixels(&self, entity: EntityId, node: &Node) -> f32 {
        let bar = (node.overflow_y == UiOverflow::Scroll)
            .then(|| self.scrolls.get(entity))
            .flatten()
            .and_then(|scroll| self.styles.scroll_bars.get(&scroll.bar?));
        bar.map_or(0.0, |bar| bar.width_pixels * self.scale.factor)
    }

    fn collect_tree(&self, tree: &mut NodeTree) {
        tree.clear();
        for (entity, _) in &self.nodes {
            match self.parent_node(entity) {
                // A text has no children to lay out.
                Some(parent) if self.text_nodes.contains(parent) => {}
                Some(parent) => tree.add_child(parent, entity),
                None => tree.roots.push(entity),
            }
        }
        // Entities come in id order, and a new one takes the lowest free id. So children follow the order of their
        // list's items, or of their file.
        let in_file = |entity: &EntityId| *self.file_order.0.get(entity).unwrap_or(&usize::MAX);
        tree.roots.sort_by_key(in_file);
        for (parent, children) in tree.siblings_mut() {
            match self.lists.get(parent) {
                Some(list) if !list.rows.is_empty() => {
                    let places: FxHashMap<EntityId, usize> = list
                        .rows
                        .iter()
                        .enumerate()
                        .filter_map(|(place, row)| {
                            Some((self.entities.resolve(&row.entity)?, place))
                        })
                        .collect();
                    children.sort_by_key(|row| *places.get(row).unwrap_or(&usize::MAX));
                }
                _ => children.sort_by_key(in_file),
            }
        }
    }

    fn update_texts(&self, service: &mut TextService) -> Vec<EntityId> {
        let frame = self.time.frame;
        let mut changed = Vec::new();
        for (entity, text, layout) in &self.texts {
            let style = text.style.and_then(|style| self.styles.texts.get(&style));
            let Some(style) = style else {
                note_missing_style(service, text.style);
                continue;
            };
            let line_break = layout.map_or_else(Default::default, |layout| layout.line_break);
            let look = TextLook::new(style, line_break, self.scale.factor);
            if service.show(entity, &text.string, look, frame) {
                changed.push(entity);
            }
        }
        changed.extend(service.forget_unseen(frame));
        changed
    }

    /// Whether what holds the node up, such as a menu, is open.
    fn is_opened(&self, entity: EntityId) -> bool {
        let parent = self.parent_of(entity);
        if let Some(tooltip) = self.tooltips.get(entity) {
            let pointed = parent.and_then(|button| self.pointed.get(button));
            return pointed.is_some_and(|pointed| {
                pointed.pointed_sec > 0.0 && pointed.pointed_sec >= tooltip.delay_sec
            });
        }
        !self.popups.contains(entity)
            || parent.is_some_and(|owner| {
                self.dropdowns
                    .get(owner)
                    .is_some_and(|dropdown| dropdown.open)
                    || self.menus.get(owner).is_some_and(|menu| menu.open)
            })
    }

    fn display_pixels(&self) -> Vec2 {
        Vec2::new(
            self.display.width_pixels as f32,
            self.display.height_pixels as f32,
        )
    }
}

/// Halves go up on both sides of 0, unlike with `f32::round`: a box around a point keeps its size.
fn to_pixel(place: f32) -> f32 {
    (place + 0.5).floor()
}

fn far_edges(layout: &Layout) -> Vec2 {
    Vec2::new(
        layout.location.x + layout.size.width + layout.margin.right,
        layout.location.y + layout.size.height + layout.margin.bottom,
    )
}

/// Reads where the boxes went and writes it to the nodes.
struct Placer<'a, 'p, 'w, 'n> {
    params: &'a LayoutParams<'p>,
    service: &'a LayoutService,
    tree: &'a NodeTree,
    placed: Query<'w, &'n mut NodeRuntime>,
    display_pixels: Vec2,
}

impl Placer<'_, '_, '_, '_> {
    fn layout_of(&self, entity: EntityId) -> Option<&Layout> {
        self.service.nodes.get(&entity).map(|node| &node.layout)
    }

    fn content_size(&self, entity: EntityId, layout: &Layout) -> Vec2 {
        let children = self.tree.children(entity).iter();
        let mut size = children
            .filter(|child| {
                let node = self.params.nodes.get(**child);
                node.is_some_and(|(_, node)| {
                    self.params.display_of(**child, node) != UiDisplay::None
                })
            })
            .filter_map(|child| self.layout_of(*child))
            .map(far_edges)
            .fold(Vec2::ZERO, Vec2::max);
        size.x += layout.padding.right - layout.border.left;
        size.y += layout.padding.bottom - layout.border.top;
        if let Some(rows) = self.params.lists.get(entity)
            && rows.row_height_reference_pixels > 0.0
        {
            let row_height = rows.row_height_reference_pixels * self.params.scale.factor;
            let all_rows = rows.shown_item_count as f32 * row_height;
            size.y = layout.padding.top + all_rows + layout.padding.bottom;
        }
        size
    }

    /// `None` when it is anchored to a point of the world out of view.
    fn position(&self, entity: EntityId, laid_out: Vec2, size: Vec2) -> Option<Vec2> {
        let mut position = laid_out;
        if let Some(anchor) = self.params.anchors.get(entity) {
            let camera = self.params.view.0.as_ref()?;
            position = project_anchor(anchor, camera, self.display_pixels)? - size * 0.5;
        }
        if self.params.tooltips.contains(entity) || self.params.popups.contains(entity) {
            position = position.min(self.display_pixels - size).max(Vec2::ZERO);
        }
        Some(position)
    }

    fn scroll_offset(&self, entity: EntityId, node: &Node, placed: &NodeRuntime) -> Vec2 {
        let Some(scroll) = self.params.scrolls.get(entity) else {
            return Vec2::ZERO;
        };
        let wanted = scroll.offset_pixels * self.params.scale.factor;
        let offset = wanted.clamp(Vec2::ZERO, placed.scroll_reach_pixels());
        let along = |overflow, offset| {
            if overflow == UiOverflow::Scroll {
                offset
            } else {
                0.0
            }
        };
        Vec2::new(
            along(node.overflow_x, offset.x),
            along(node.overflow_y, offset.y),
        )
    }

    fn place(&mut self, entity: EntityId, parent: Frame) {
        let Some((_, node)) = self.params.nodes.get(entity) else {
            return;
        };
        let Some(layout) = self.layout_of(entity) else {
            return;
        };
        let size_pixels = Vec2::new(layout.size.width, layout.size.height);
        let laid_out = parent.position_pixels + Vec2::new(layout.location.x, layout.location.y);
        let position = self.position(entity, laid_out, size_pixels);
        let leaves_clip = self.params.global_z.contains(entity);
        let displayed = parent.displayed && self.params.display_of(entity, node) == UiDisplay::Flex;
        let shown = displayed
            && position.is_some()
            && self.params.is_opened(entity)
            && is_shown_by(self.params.visibility.get(entity), parent.shown);
        let mut frame = Frame {
            shown,
            displayed,
            ..parent
        };
        if leaves_clip {
            frame.clip_min_pixels = Vec2::ZERO;
            frame.clip_max_pixels = self.display_pixels;
        }
        let before = self.placed.get(entity).cloned().unwrap_or_default();
        let mut placed = NodeRuntime {
            position_pixels: position.unwrap_or(laid_out),
            size_pixels,
            border_pixels: layout.border.left,
            padding_pixels: Vec4::new(
                layout.padding.left,
                layout.padding.top,
                layout.padding.right,
                layout.padding.bottom,
            ),
            border_radius_pixels: node.border_radius_pixels * self.params.scale.factor,
            shown,
            clip_min_pixels: frame.clip_min_pixels,
            clip_max_pixels: frame.clip_max_pixels,
            content_size_pixels: self.content_size(entity, layout),
            ..before
        };
        placed.scroll_offset_pixels = self.scroll_offset(entity, node, &placed);
        frame.position_pixels = placed.position_pixels - placed.scroll_offset_pixels;
        let view = placed.inside_border();
        if node.overflow_x != UiOverflow::Visible {
            frame.clip_min_pixels.x = frame.clip_min_pixels.x.max(view.min_pixels.x);
            frame.clip_max_pixels.x = frame.clip_max_pixels.x.min(view.max_pixels().x);
        }
        if node.overflow_y != UiOverflow::Visible {
            frame.clip_min_pixels.y = frame.clip_min_pixels.y.max(view.min_pixels.y);
            frame.clip_max_pixels.y = frame.clip_max_pixels.y.min(view.max_pixels().y);
        }
        if let Some(stored) = self.placed.get_mut(entity) {
            *stored = placed;
        }
        let tree = self.tree;
        for child in tree.children(entity) {
            self.place(*child, frame);
        }
    }
}

fn compute_boxes(
    params: &LayoutParams,
    service: &mut LayoutService,
    tree: &NodeTree,
    texts: &mut TextService,
    area_pixels: Vec2,
) -> Result<(), TaffyError> {
    let frame = params.time.frame;
    let scaled = Scaled(params.scale.factor);
    for (entity, node) in &params.nodes {
        let node = Node {
            display: params.display_of(entity, node),
            ..*node
        };
        let mut style = scaled.style(&node, params.scroll_bar_pixels(entity, &node));
        if params.parent_node(entity).is_none() {
            style = fill_area(style, &node);
        }
        if params.tooltips.contains(entity) && node.width == UiLength::Auto {
            // As wide as its text, however narrow its button is.
            style.size.width = Dimension::max_content();
        }
        service.update_box(entity, style, frame)?;
    }
    service.renew_boxes_that_lost_a_child(tree)?;
    service.remove_unseen(frame)?;
    service.link_children(tree)?;
    for changed in params.update_texts(texts) {
        if let Some(node) = service.nodes.get(&changed) {
            service.boxes.mark_dirty(node.id)?;
        }
    }
    for root in &tree.roots {
        service.compute(*root, area_pixels, texts)?;
        service.round_boxes(tree, *root, Vec2::ZERO)?;
    }
    Ok(())
}

pub(crate) fn lay_out(
    params: LayoutParams,
    placed: Query<&mut NodeRuntime>,
    mut service: SrvMut<LayoutService>,
    mut texts: SrvMut<TextService>,
    mut tree: ResMut<NodeTree>,
) {
    params.collect_tree(&mut tree);
    let area = *params.safe_area;
    let display_pixels = params.display_pixels();
    let origin = Vec2::new(area.left_pixels, area.top_pixels);
    let ends = Vec2::new(area.right_pixels, area.bottom_pixels);
    let area_pixels = (display_pixels - origin - ends).max(Vec2::ZERO);
    compute_boxes(&params, &mut service, &tree, &mut texts, area_pixels)
        .expect("the boxes are the ones that the service made");
    let mut placer = Placer {
        params: &params,
        service: &service,
        tree: &tree,
        placed,
        display_pixels,
    };
    let frame = Frame {
        position_pixels: origin,
        clip_min_pixels: Vec2::ZERO,
        clip_max_pixels: display_pixels,
        shown: true,
        displayed: true,
    };
    for root in &tree.roots {
        placer.place(*root, frame);
    }
}
