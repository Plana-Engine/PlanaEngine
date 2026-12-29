//! Keeps one row in each list for every item that shows.

use std::borrow::Cow;
use std::collections::{BTreeSet, VecDeque};
use std::rc::Rc;

use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::math::Vec4;
use plana_core::reflect::{FieldFilter, FieldKind, FieldValue as _, Reflect as _};
use plana_world::components::{ChildOf, Visibility, VisibilityMode};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::world::World;
use rustc_hash::{FxHashMap, FxHashSet};

use crate::UiKey;
use crate::bind::{Bindable, GameValues, ItemKind, ShownField, item_shown_by};
use crate::binding::UiBindSource;
use crate::components::{
    Checkbox, Dropdown, InteractionRuntime, MenuRuntime, Node, NodeRuntime, Popup, ScrollPosition,
    Splitter, TabPage, Tabs, TreeToggle, UiAlignItems, UiAlignSelf, UiAnimation, UiBind, UiDisplay,
    UiFlexDirection, UiFlexWrap, UiInteraction, UiJustifyContent, UiList, UiListRow, UiListRuntime,
    UiOverflow, UiPositionType, UiTree, UiTreeRuntime,
};
use crate::links::ancestry;
use crate::resources::{InputFocus, UiScale, UiViewport};
use crate::values::UiLength;

/// By path.
pub(crate) type ListTemplates = FxHashMap<String, ListTemplate>;

#[derive(Clone, PartialEq)]
pub(crate) struct ListTemplate {
    pub entities: Rc<Json>,
    /// Of every row made from it, in reference pixels; `None` when rows can differ or when a row must be there from
    /// the start.
    row_height: Option<f32>,
}

impl ListTemplate {
    pub fn new(template: Json) -> Self {
        Self {
            row_height: find_row_height(&template),
            entities: Rc::new(template),
        }
    }
}

fn find_row_height(template: &Json) -> Option<f32> {
    let entities = template["entities"].elements();
    let mut animations = entities
        .iter()
        .filter_map(|entry| entry["components"].get(UiAnimation::NAME));
    // Its entrance would play again each time the row is scrolled into view.
    if animations.any(|animation| animation["autoplay"].as_bool().unwrap_or(true)) {
        return None;
    }
    let mut entries = entities.iter();
    let root = &entries.find(|entry| !entry["components"].contains(ChildOf::NAME))?["components"];
    let mut bindings = root[UiBind::NAME]["bindings"].elements().iter();
    if bindings.any(|binding| binding.str_or("to", "").starts_with("Node.")) {
        return None;
    }
    let node = Node::from_json(root.get(Node::NAME)?, FieldFilter::All).ok()?;
    let is_plain = node.display == UiDisplay::Flex
        && node.position_type == UiPositionType::Relative
        && node.flex_grow_factor == 0.0
        && node.flex_basis == UiLength::Auto
        && [node.min_height, node.max_height] == [UiLength::Auto; 2]
        && [node.margin.top, node.margin.bottom] == [UiLength::Px(0.0); 2];
    match node.height {
        UiLength::Px(height) if is_plain && height > 0.0 => Some(height),
        _ => None,
    }
}

pub(crate) fn find_list_item_kind(game: Bindable, source: &UiBindSource) -> Result<ItemKind> {
    if source.is_item() {
        bail!("source '{source}' names a list item outside a UiList template");
    }
    let info = game.find(source)?;
    if info.kind != FieldKind::Array {
        bail!("source '{source}' is no array");
    }
    Ok(ItemKind::of_list(info))
}

/// The items of a list; those of the game are read one at a time.
enum Items<'g> {
    Of(Rc<Json>, String),
    InGame(ShownField<'g>, FxHashMap<usize, Rc<Json>>),
}

impl<'g> Items<'g> {
    fn find(
        ui: &World,
        values: &mut GameValues<'g>,
        list: EntityId,
        from: &UiBindSource,
    ) -> Option<Self> {
        if from.is_item() {
            let item = item_shown_by(ui, values, list)?;
            let is_list = item.get(&from.field).is_some_and(Json::is_array);
            return is_list.then(|| Self::Of(item.clone(), from.field.clone()));
        }
        if values.bindable().find(from).ok()?.kind != FieldKind::Array {
            return None;
        }
        Some(Self::InGame(values.find_field(from)?, FxHashMap::default()))
    }
    fn count(&self) -> usize {
        match self {
            Self::Of(item, field) => item[field].elements().len(),
            Self::InGame(field, _) => field.element_count(),
        }
    }
    fn at(&mut self, index: usize) -> Rc<Json> {
        match self {
            Self::Of(item, field) => Rc::new(item[&*field][index].clone()),
            Self::InGame(field, read) => {
                let read = read.entry(index);
                read.or_insert_with(|| Rc::new(field.read_element(index)))
                    .clone()
            }
        }
    }
}

/// The rows of a list that need not all be there: the place of each is known without the others.
#[derive(Clone, Copy)]
struct EvenRows {
    /// From the top of one row to the top of the next, in reference pixels.
    step: f32,
    gap: f32,
}

impl EvenRows {
    /// `None` when every item needs its row.
    fn find(ui: &World, list: EntityId, templates: &[&ListTemplate]) -> Option<Self> {
        let node = ui.get::<Node>(list)?;
        let scrolls_down = node.overflow_y == UiOverflow::Scroll
            && node.flex_direction == UiFlexDirection::Column
            && node.flex_wrap == UiFlexWrap::NoWrap
            && node.justify_content == UiJustifyContent::FlexStart
            && ui.has::<ScrollPosition>(list);
        let UiLength::Px(gap) = node.row_gap else {
            return None;
        };
        let height = templates[0].row_height?;
        let are_even = templates.iter().all(|it| it.row_height == Some(height));
        let finds_place = scrolls_down && are_even && !is_in_dropdown(ui, list);
        (finds_place && !takes_width_from_content(ui, list)).then_some(Self {
            step: height + gap,
            gap,
        })
    }

    /// The items in view, by place.
    fn find_in_view(self, ui: &World, list: EntityId, count: usize) -> std::ops::Range<usize> {
        /// For the focus to move onto.
        const EXTRA_ROWS: usize = 1;
        let factor = ui.resource::<UiScale>().map_or(1.0, |scale| scale.factor);
        let factor = if factor > 0.0 { factor } else { 1.0 };
        let height_of = |count: usize| (count as f32 * self.step - self.gap).max(0.0);
        let placed = ui.get::<NodeRuntime>(list);
        let padding = placed.map_or(Vec4::ZERO, |placed| placed.padding_pixels) / factor;
        let box_height = placed.map_or(0.0, |it| it.inside_border().size_pixels.y) / factor;
        let old_count = ui
            .get::<UiListRuntime>(list)
            .map_or(0, |list| list.shown_item_count as usize);
        // A list that its rows did not fill can become higher with more of them.
        let around = padding.y + padding.w;
        // Boxes stand on whole pixels.
        let was_full = height_of(old_count) + around > box_height + 1.0;
        let view = if box_height > 0.0 && (was_full || count <= old_count) {
            box_height
        } else {
            let display = ui.resource::<UiViewport>();
            display.map_or(0.0, |display| display.height_pixels as f32) / factor
        };
        let reach = (height_of(count) + around - view).max(0.0);
        let scroll = ui.get::<ScrollPosition>(list);
        let scrolled = scroll.map_or(0.0, |scroll| scroll.offset_pixels.y.clamp(0.0, reach));
        let top = scrolled - padding.y;
        let first = (top / self.step).floor() as usize;
        let end = ((top + view) / self.step).ceil() as usize;
        first.saturating_sub(EXTRA_ROWS).min(count)..(end + EXTRA_ROWS).min(count)
    }

    /// Leaves room for the rows that are not made.
    fn place(self, ui: &mut World, rows: &[(EntityId, usize)], count: usize) {
        let mut next = 0;
        for (at, (row, place)) in rows.iter().enumerate() {
            let left_out = |count: usize| UiLength::Px(count as f32 * self.step);
            let is_last = at + 1 == rows.len();
            if let Some(node) = ui.get_mut::<Node>(*row) {
                node.flex_shrink_factor = 0.0;
                node.margin.top = left_out(place - next);
                node.margin.bottom = left_out(if is_last { count - place - 1 } else { 0 });
            }
            next = place + 1;
        }
    }
}

/// A dropdown knows its options by their order.
fn is_in_dropdown(ui: &World, list: EntityId) -> bool {
    ancestry(ui, list).any(|at| ui.has::<Dropdown>(at))
}

/// Whether the widest row can decide how wide the list is.
fn takes_width_from_content(ui: &World, list: EntityId) -> bool {
    for at in ancestry(ui, list) {
        let Some(node) = ui.get::<Node>(at) else {
            return false;
        };
        let parent = ui.parent_of(at);
        let parent_node = parent.and_then(|parent| ui.get::<Node>(parent));
        let (direction, align_items) = parent_node.map_or_else(Default::default, |parent| {
            (parent.flex_direction, parent.align_items)
        });
        let is_absolute = node.position_type == UiPositionType::Absolute;
        let is_beside_others = matches!(
            direction,
            UiFlexDirection::Row | UiFlexDirection::RowReverse
        );
        let mut width = node.width;
        let fills_parent = if is_absolute {
            node.left != UiLength::Auto && node.right != UiLength::Auto
        } else if is_beside_others {
            if node.flex_basis != UiLength::Auto {
                width = node.flex_basis;
            }
            node.flex_grow_factor > 0.0 && is_alone(ui, at, parent)
        } else {
            match node.align_self {
                UiAlignSelf::Auto => align_items == UiAlignItems::Stretch,
                own => own == UiAlignSelf::Stretch,
            }
        };
        match width {
            UiLength::Px(_) => return false,
            UiLength::Auto if !fills_parent => return true,
            _ => {}
        }
    }
    false
}

/// Whether nothing shares the width of the parent with the node.
fn is_alone(ui: &World, node: EntityId, parent: Option<EntityId>) -> bool {
    let nodes = ui.query::<(EntityId, &Node)>();
    let mut others = nodes.iter().filter(|(other, it)| {
        *other != node
            && it.position_type != UiPositionType::Absolute
            && it.display != UiDisplay::None
    });
    parent.is_none() || !others.any(|(other, _)| ui.parent_of(other) == parent)
}

struct Tree {
    indent_reference_pixels: f32,
    /// By row key, sorted.
    expanded: Vec<String>,
    /// Of each item.
    is_expanded: Vec<bool>,
    depths: Vec<u32>,
    shown_items: Vec<usize>,
}

impl Tree {
    fn read(ui: &World, list: EntityId, rows: &[UiListRow], items: &mut Items) -> Option<Self> {
        let settings = ui.get::<UiTree>(list)?;
        let expanded = read_expanded(ui, list, rows);
        let mut has_item = vec![false; expanded.len()];
        let mut is_expanded = Vec::with_capacity(items.count());
        let mut depths = Vec::with_capacity(items.count());
        for index in 0..items.count() {
            let item = items.at(index);
            depths.push(item["depth"].as_f64().unwrap_or(0.0).max(0.0) as u32);
            let place = expanded.binary_search_by(|key| (**key).cmp(&row_key(&item, index)));
            if let Ok(place) = place {
                has_item[place] = true;
            }
            is_expanded.push(place.is_ok());
        }
        let with_item = expanded.into_iter().zip(has_item);
        Some(Self {
            indent_reference_pixels: settings.indent_pixels,
            shown_items: find_shown_items(&depths, &is_expanded),
            expanded: with_item
                .filter_map(|(key, has)| has.then_some(key))
                .collect(),
            is_expanded,
            depths,
        })
    }

    fn has_children(&self, item: u32) -> bool {
        let item = item as usize;
        self.depths
            .get(item + 1)
            .is_some_and(|next| *next > self.depths[item])
    }

    /// Shows in the toggles of the rows what is expanded.
    fn write(self, ui: &mut World, list: EntityId, rows: &[UiListRow]) {
        let toggles = find_toggles(ui, rows);
        let toggles: Vec<_> = toggles
            .iter()
            .map(|(toggle, row)| (*toggle, row.item))
            .collect();
        for (toggle, item) in toggles {
            if let Some(checkbox) = ui.get_mut::<Checkbox>(toggle) {
                checkbox.checked = self.is_expanded[item as usize];
            }
            let value = if self.has_children(item) {
                VisibilityMode::Inherited
            } else {
                VisibilityMode::Hidden
            };
            ui.insert(toggle, Visibility { value });
        }
        let expanded = self.expanded;
        ui.insert_with(&UiKey(()), list, UiTreeRuntime { expanded });
    }
}

/// The toggles in the rows, with the rows that they expand.
fn find_toggles<'r>(ui: &World, rows: &'r [UiListRow]) -> Vec<(EntityId, &'r UiListRow)> {
    let row_of: FxHashMap<EntityId, &UiListRow> = rows
        .iter()
        .filter_map(|row| Some((ui.entities().resolve(&row.entity)?, row)))
        .collect();
    let toggles = ui.query::<(EntityId, &TreeToggle)>();
    toggles
        .iter()
        .filter_map(|(toggle, _)| {
            let row = ancestry(ui, toggle).find_map(|at| row_of.get(&at))?;
            Some((toggle, *row))
        })
        .collect()
}

fn read_expanded(ui: &World, list: EntityId, rows: &[UiListRow]) -> Vec<String> {
    let state = ui.get::<UiTreeRuntime>(list);
    let mut expanded = state.map_or_else(Vec::new, |state| state.expanded.clone());
    for (toggle, row) in find_toggles(ui, rows) {
        let checked = ui.get::<Checkbox>(toggle).is_some_and(|it| it.checked);
        match (checked, expanded.binary_search(&row.key)) {
            (true, Err(place)) => expanded.insert(place, row.key.clone()),
            (false, Ok(place)) => {
                expanded.remove(place);
            }
            _ => {}
        }
    }
    expanded
}

fn find_shown_items(depths: &[u32], is_expanded: &[bool]) -> Vec<usize> {
    let mut hidden_below = u32::MAX;
    let mut shown = Vec::new();
    for (item, depth) in depths.iter().enumerate() {
        if *depth <= hidden_below {
            hidden_below = if is_expanded[item] { u32::MAX } else { *depth };
            shown.push(item);
        }
    }
    shown
}

fn hides_its_subtree(ui: &World, entity: EntityId) -> bool {
    if ui
        .get::<Node>(entity)
        .is_some_and(|node| node.display == UiDisplay::None)
    {
        return true;
    }
    let Some(parent) = ui.parent_of(entity) else {
        return false;
    };
    let page = ui.get::<TabPage>(entity);
    let is_other_page = page.is_some_and(|page| {
        ui.get::<Tabs>(parent)
            .is_some_and(|tabs| tabs.selected != page.name)
    });
    let is_closed_menu =
        ui.has::<Popup>(entity) && ui.get::<MenuRuntime>(parent).is_some_and(|menu| !menu.open);
    is_other_page || is_closed_menu
}

fn despawn_rows(ui: &mut World, list: EntityId) {
    let Some(rows) = ui.get::<UiListRuntime>(list) else {
        return;
    };
    if rows.rows.is_empty() {
        return;
    }
    let emptied = UiListRuntime {
        warned_of_equal_keys: rows.warned_of_equal_keys,
        ..UiListRuntime::default()
    };
    let rows: Vec<_> = rows
        .rows
        .iter()
        .filter_map(|row| ui.entities().resolve(&row.entity))
        .collect();
    for row in rows {
        ui.despawn(row);
    }
    ui.insert_with(&UiKey(()), list, emptied);
}

/// So that they are made anew from the templates of now.
pub(crate) fn despawn_rows_of(ui: &mut World, templates: &[String]) {
    let is_of = |list: &UiList| {
        let mut paths = std::iter::once(&list.template).chain(&list.item_templates);
        paths.any(|path| templates.contains(path))
    };
    let lists: Vec<_> = (ui.query::<(EntityId, &UiList)>().iter())
        .filter(|(_, list)| is_of(list))
        .map(|(entity, _)| entity)
        .collect();
    for list in lists {
        despawn_rows(ui, list);
    }
}

struct WantedRow {
    key: String,
    item: usize,
    template: usize,
    /// Among the items that show.
    place: usize,
}

fn pick_template(list: &UiList, item: &Json) -> usize {
    let named = item["template"].as_str();
    let place = named.and_then(|named| list.item_templates.iter().position(|path| path == named));
    place.map_or(0, |place| place + 1)
}

/// What a row is kept by: its item's own key, or else the item's place.
fn row_key(item: &Json, index: usize) -> Cow<'_, str> {
    let key = item["key"].as_str().filter(|key| !key.is_empty());
    key.map_or_else(|| index.to_string().into(), Cow::Borrowed)
}

/// The rows that have the focus or are held, such as one that is being typed in or dragged.
fn find_rows_in_use(ui: &World, rows: &[UiListRow]) -> Vec<(usize, String)> {
    let focus = ui.resource::<InputFocus>();
    let focused = focus.and_then(|focus| ui.entities().resolve(&focus.focused?));
    let controls = ui.query::<(EntityId, &InteractionRuntime)>();
    let held = controls
        .iter()
        .filter(|(_, state)| state.value == UiInteraction::Pressed)
        .map(|(entity, _)| entity);
    let in_use: FxHashSet<_> = (held.chain(focused))
        .flat_map(|control| ancestry(ui, control))
        .collect();
    rows.iter()
        .filter(|row| {
            let entity = ui.entities().resolve(&row.entity);
            entity.is_some_and(|entity| in_use.contains(&entity))
        })
        .map(|row| (row.item as usize, row.key.clone()))
        .collect()
}

/// Despawns the other rows, and returns those that still show the same item by the same template, by item. Of several
/// rows with the same key, each goes on with the item at its place, or else with the next one.
fn keep_wanted_rows(
    ui: &mut World,
    old: &[UiListRow],
    wanted: &[WantedRow],
) -> FxHashMap<usize, EntityId> {
    let mut wanted_by_key: FxHashMap<&str, VecDeque<&WantedRow>> = FxHashMap::default();
    for row in wanted {
        wanted_by_key.entry(&row.key).or_default().push_back(row);
    }
    let mut kept = FxHashMap::default();
    let mut moved = Vec::new();
    for row in old {
        let same_key = wanted_by_key.entry(&row.key).or_default();
        match same_key.iter().position(|it| it.item == row.item as usize) {
            Some(place) => {
                let same = same_key.remove(place);
                keep_row(ui, row, same, &mut kept);
            }
            None => moved.push(row),
        }
    }
    for row in moved {
        let same = wanted_by_key
            .get_mut(&*row.key)
            .and_then(VecDeque::pop_front);
        keep_row(ui, row, same, &mut kept);
    }
    kept
}

fn keep_row(
    ui: &mut World,
    row: &UiListRow,
    wanted: Option<&WantedRow>,
    kept: &mut FxHashMap<usize, EntityId>,
) {
    let Some(entity) = ui.entities().resolve(&row.entity) else {
        return;
    };
    match wanted.filter(|wanted| wanted.template == row.template as usize) {
        Some(wanted) => {
            kept.insert(wanted.item, entity);
        }
        None => ui.despawn(entity),
    }
}

/// Two items with one key cannot be told apart once they move.
fn warn_of_equal_keys(ui: &World, list: EntityId, from: &UiBindSource, rows: &[WantedRow]) -> bool {
    if ui
        .get::<UiListRuntime>(list)
        .is_some_and(|rows| rows.warned_of_equal_keys)
    {
        return true;
    }
    let mut keys = FxHashSet::default();
    let Some(second) = rows.iter().find(|row| !keys.insert(&*row.key)) else {
        return false;
    };
    log::warn!(
        "UI list '{from}': several items have the key '{}'; give each its own, so that what is typed or expanded in a \
         row stays with its item",
        second.key
    );
    true
}

/// The template of the list, then its item templates; `None` when one did not load.
fn find_templates<'t>(
    templates: &'t ListTemplates,
    list: &UiList,
) -> Option<Vec<&'t ListTemplate>> {
    std::iter::once(&list.template)
        .chain(&list.item_templates)
        .map(|path| templates.get(path))
        .collect()
}

fn sync_list(ui: &mut World, templates: &ListTemplates, values: &mut GameValues, list: EntityId) {
    if ancestry(ui, list).any(|at| hides_its_subtree(ui, at)) {
        despawn_rows(ui, list);
        return;
    }
    let Some(source) = ui.get::<UiList>(list).cloned() else {
        return;
    };
    let (Some(templates), Some(mut items)) = (
        find_templates(templates, &source),
        Items::find(ui, values, list, &source.from),
    ) else {
        return;
    };
    let even_rows = EvenRows::find(ui, list, &templates);
    let has_left_out_rows = |rows: &UiListRuntime| rows.rows.len() < rows.shown_item_count as usize;
    if even_rows.is_none() && ui.get(list).is_some_and(has_left_out_rows) {
        // Their margins stand for the rows that were left out.
        despawn_rows(ui, list);
    }
    let old = ui.get::<UiListRuntime>(list);
    let old = old.map_or_else(Vec::new, |list| list.rows.clone());
    let tree = Tree::read(ui, list, &old, &mut items);
    let shown_count = tree
        .as_ref()
        .map_or_else(|| items.count(), |tree| tree.shown_items.len());
    let in_view = even_rows.map_or(0..shown_count, |rows| {
        rows.find_in_view(ui, list, shown_count)
    });

    let mut wanted_row = |place: usize| {
        let item = tree.as_ref().map_or(place, |tree| tree.shown_items[place]);
        let value = items.at(item);
        WantedRow {
            key: row_key(&value, item).into_owned(),
            item,
            template: pick_template(&source, &value),
            place,
        }
    };
    let mut places: BTreeSet<_> = in_view.collect();
    if even_rows.is_some() {
        // What is in use stays when it is scrolled out of view, with where the focus can go from there: the rows beside
        // it and both ends.
        for (item, key) in find_rows_in_use(ui, &old) {
            let place = match &tree {
                Some(tree) => tree.shown_items.binary_search(&item).ok(),
                None => Some(item),
            };
            let place = place.filter(|place| *place < shown_count);
            let same = place.filter(|place| wanted_row(*place).key == key);
            let place = same.or_else(|| (0..shown_count).find(|it| wanted_row(*it).key == key));
            if let Some(place) = place {
                let last = shown_count - 1;
                places.extend([
                    0,
                    place.saturating_sub(1),
                    place,
                    (place + 1).min(last),
                    last,
                ]);
            }
        }
    }
    let wanted: Vec<_> = places.into_iter().map(&mut wanted_row).collect();
    let kept = keep_wanted_rows(ui, &old, &wanted);

    let mut made = UiListRuntime {
        shown_item_count: shown_count as u32,
        warned_of_equal_keys: warn_of_equal_keys(ui, list, &source.from, &wanted),
        rows: Vec::with_capacity(wanted.len()),
    };
    let mut placed = Vec::with_capacity(wanted.len());
    for row in wanted {
        let spawned = kept.get(&row.item).copied();
        let entity =
            spawned.unwrap_or_else(|| spawn_template(ui, &templates[row.template].entities, list));
        if let Some(tree) = &tree
            && let Some(node) = ui.get_mut::<Node>(entity)
        {
            let depth = tree.depths[row.item] as f32;
            node.margin.left = UiLength::Px(depth * tree.indent_reference_pixels);
        }
        placed.push((entity, row.place));
        values.row_items.insert(entity, items.at(row.item));
        made.rows.push(UiListRow {
            entity: ui.entities().make_ref(entity),
            item: row.item as u32,
            template: row.template as u32,
            key: row.key,
        });
    }
    if let Some(rows) = even_rows {
        rows.place(ui, &placed, shown_count);
    }
    if let Some(tree) = tree {
        tree.write(ui, list, &made.rows);
    }
    ui.insert_with(&UiKey(()), list, made);
}

/// Lists in rows come after the lists whose rows they are in.
pub(crate) fn sync_lists(ui: &mut World, templates: &ListTemplates, values: &mut GameValues) {
    for of_row_item in [false, true] {
        let lists: Vec<_> = ui
            .query::<(EntityId, &UiList)>()
            .iter()
            .filter(|(_, list)| list.from.is_item() == of_row_item)
            .map(|(entity, _)| entity)
            .collect();
        for list in lists {
            sync_list(ui, templates, values, list);
        }
    }
}

/// Returns the root of the new entities.
pub(crate) fn spawn_template(ui: &mut World, template: &Json, parent: EntityId) -> EntityId {
    let entries = template["entities"].elements();
    let spawned: Vec<_> = entries
        .iter()
        .map(|entry| ui.spawn(entry.str_or("name", "")))
        .collect();
    let by_uuid: FxHashMap<&str, EntityId> = entries
        .iter()
        .zip(&spawned)
        .map(|(entry, entity)| (entry.str_or("uuid", ""), *entity))
        .collect();
    let mut root = parent;
    for (entry, entity) in entries.iter().zip(&spawned) {
        let mut components = entry["components"].clone();
        let own_parent = components.get(ChildOf::NAME).map(|link| {
            let uuid = link.str_or("parent", "");
            by_uuid.get(uuid).copied().unwrap_or(parent)
        });
        if own_parent.is_none() {
            root = *entity;
        }
        components.remove(ChildOf::NAME);
        if let Err(error) = ui.patch_components_json(*entity, &components, FieldFilter::All) {
            log::error!("UI list row: {error}");
        }
        let parent = ui.entities().find_ref(own_parent.unwrap_or(parent));
        ui.insert(*entity, ChildOf { parent });
        relink_splitter(ui, *entity, &by_uuid);
    }
    root
}

/// A splitter in a template names a node of the template; here it must name the node of this row.
fn relink_splitter(ui: &mut World, entity: EntityId, spawned: &FxHashMap<&str, EntityId>) {
    let target = |splitter: &Splitter| spawned.get(splitter.target.id.to_string().as_str());
    let found = ui.get::<Splitter>(entity).and_then(target).copied();
    if let Some(target) = found {
        let target: EntityRef = ui.entities().make_ref(target);
        if let Some(splitter) = ui.get_mut::<Splitter>(entity) {
            splitter.target = target;
        }
    }
}
