//! The Outliner: the entities of the scene as a tree.

use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};

use plana_anim::components::SkinnedMesh;
use plana_core::json_object;
use plana_core::reflect::NamedEnum as _;
use plana_core::string_id::StringId;
use plana_core::ui_control::{UiControlValue, UiTextEdit};
use plana_core::uuid::Uuid;
use plana_gameplay::player_spawn::PlayerStart;
use plana_physics::character::CharacterController;
use plana_platform::input::{InputFrame, KeyCode, KeySet};
use plana_ui::resources::UiRequestedAction;
use plana_ui::values::UiLength;
use plana_world::components::{
    AmbientSound, Camera, DirectionalLight, Environment, Mesh, Name, ParticleEffect, PointLight,
    RectLight, SpotLight, Transform, Visibility, VisibilityMode,
};
use plana_world::entity::EntityId;
use plana_world::prefab::authoring::find_instance_of;
use plana_world::world::World;
use plana_world::{Reflect, Resource};

use crate::context::EditorContext;
use crate::names::{UNSAVED_MARK, entity_label, file_name, matches_search};
use crate::panel::{Panel, PanelAction};
use crate::selection::SelectionChange;
use crate::shortcuts::{ChordRepeat, KeyChord};

const LIST: &str = "outliner_rows";
/// The height of engine://editor/ui/entity_row.ui.json.
const ROW_PIXELS: f32 = 22.0;
const INDENT_PIXELS: f32 = 14.0;

/// One row of the Editor's Outliner
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct EditorEntityItem {
    pub text: String,
    #[field(default = StringId::new("editor_body"))]
    pub text_style: StringId,
    #[field(default = StringId::new("row"))]
    pub style: StringId,
    #[field(default = StringId::new("editor_item"))]
    pub button_style: StringId,
    /// The entity's UUID, which a drag of the row carries
    pub dragged: String,
    #[field(default = UiLength::Px(0.0))]
    pub indent: UiLength,
    pub has_children: bool,
    #[field(default = StringId::new("editor.icon.closed"))]
    pub arrow: StringId,
    #[field(default = StringId::new("editor_icon_muted"))]
    pub arrow_style: StringId,
    #[field(default = StringId::new("editor.icon.entity"))]
    pub kind_icon: StringId,
    #[field(default = StringId::new("editor.icon.eye"))]
    pub visibility_icon: StringId,
    #[field(default = StringId::new("editor_icon_muted"))]
    pub visibility_style: StringId,
    /// Hiding the entity does something
    #[field(default = true)]
    pub has_eye: bool,
}

/// What the Outliner page shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct EditorOutliner {
    pub entities: Vec<EditorEntityItem>,
    pub search: String,
    /// The scene and how many entities it lists
    pub count: String,
}

/// What a row of the list stands for.
#[derive(Clone, Copy, Debug)]
struct Row {
    entity: EntityId,
    depth: usize,
    has_children: bool,
    is_open: bool,
    /// The search found it, and not only an entity under it.
    is_match: bool,
}

#[derive(Default)]
pub struct Outliner {
    search: String,
    rows: Vec<Row>,
    /// The listed ones of an effect that is open by itself.
    emitters: Vec<String>,
    /// Those whose children are listed, by UUID so that they stay open when Stop or a load makes the entities again.
    open: BTreeSet<Uuid>,
    /// `Selection::pick_count` of the pick last scrolled to.
    revealed_pick: u64,
    /// What each entity had that the eye hid.
    before_hiding: BTreeMap<Uuid, VisibilityMode>,
    /// `scene_edits().opening` of the scene that is listed.
    listed_opening: Option<u64>,
    is_prefab_root_opened: bool,
    up_key: ChordRepeat,
    down_key: ChordRepeat,
}

/// Every word is in the entity's name or in the name of one of its components.
fn is_found(world: &World, entity: EntityId, search: &str) -> bool {
    let label = entity_label(world, entity);
    search.split(' ').all(|word| {
        matches_search(&label, word)
            || world.pools_of(entity).iter().any(|pool| {
                let info = pool.info();
                // Nearly every entity has these two.
                let tells_little = [Name::NAME, Transform::NAME].contains(&info.name);
                !tells_little && !info.runtime_only && matches_search(info.name, word)
            })
    })
}

/// What the entity mainly is.
fn pick_kind_icon(world: &World, entity: EntityId, has_children: bool) -> &'static str {
    if world.has::<Camera>(entity) {
        "editor.icon.entity_camera"
    } else if world.has::<DirectionalLight>(entity) {
        "editor.icon.entity_sun"
    } else if world.has::<PointLight>(entity)
        || world.has::<RectLight>(entity)
        || world.has::<SpotLight>(entity)
    {
        "editor.icon.entity_light"
    } else if world.has::<PlayerStart>(entity) {
        "editor.icon.entity_player_start"
    } else if world.has::<SkinnedMesh>(entity) || world.has::<CharacterController>(entity) {
        "editor.icon.entity_character"
    } else if world.has::<ParticleEffect>(entity) {
        "editor.icon.entity_particles"
    } else if world.has::<AmbientSound>(entity) {
        "editor.icon.entity_sound"
    } else if world.has::<Environment>(entity) {
        "editor.icon.entity_environment"
    } else if world.has::<Mesh>(entity) {
        "editor.icon.entity_mesh"
    } else if has_children {
        "editor.icon.entity_group"
    } else {
        "editor.icon.entity"
    }
}

fn is_hidden_itself(world: &World, entity: EntityId) -> bool {
    let visibility = world.get::<Visibility>(entity);
    visibility.is_some_and(|visibility| visibility.value == VisibilityMode::Hidden)
}

/// A sky and a sound work whether they are hidden or not.
fn can_be_hidden(world: &World, entity: EntityId) -> bool {
    let is_only_sound = world.has::<AmbientSound>(entity) && !world.has::<Mesh>(entity);
    !world.has::<Environment>(entity) && !is_only_sound
}

impl Outliner {
    /// The found entities and those they are attached to, so that each is found where it belongs. An entity's children
    /// come right after it.
    fn list_rows(&self, world: &World, entities: &[EntityId]) -> Vec<Row> {
        let mut matches = HashSet::new();
        let mut listed = HashSet::new();
        for &entity in entities {
            if self.search.is_empty() || is_found(world, entity, &self.search) {
                matches.insert(entity);
                let mut next = Some(entity);
                while let Some(entity) = next.filter(|entity| listed.insert(*entity)) {
                    next = world.parent_of(entity);
                }
            }
        }
        let mut children: HashMap<Option<EntityId>, Vec<EntityId>> = HashMap::new();
        for &entity in entities.iter().filter(|entity| listed.contains(*entity)) {
            let parent = world.parent_of(entity);
            children.entry(parent).or_default().push(entity);
        }

        let mut rows = Vec::with_capacity(listed.len());
        let roots = children.get(&None).into_iter().flatten();
        let mut waiting: Vec<_> = roots.rev().map(|root| (*root, 0)).collect();
        while let Some((entity, depth)) = waiting.pop() {
            let below = children.get(&Some(entity));
            let is_opened = || {
                let uuid = world.entities().uuid(entity);
                uuid.is_some_and(|uuid| self.open.contains(&uuid))
            };
            let is_open = below.is_some() && (!self.search.is_empty() || is_opened());
            if is_open {
                let below = below.into_iter().flatten().rev();
                waiting.extend(below.map(|child| (*child, depth + 1)));
            }
            rows.push(Row {
                entity,
                depth,
                has_children: below.is_some(),
                is_open,
                is_match: matches.contains(&entity),
            });
        }
        rows
    }

    fn show_row(&self, cx: &EditorContext, row: &Row) -> EditorEntityItem {
        let world = cx.world();
        let entity = row.entity;
        let uuid = world.entities().uuid(entity).unwrap_or_default();
        let mut text = entity_label(world, entity);
        if cx.runtime().scene_edits().find(uuid).is_some() {
            text.push_str(UNSAVED_MARK);
        }
        let text_style = if !row.is_match {
            "editor_muted"
        } else if world.is_spawned_at_runtime(entity) {
            "editor_question"
        } else {
            "editor_body"
        };
        let (style, button_style) = if cx.selection.contains(entity) {
            ("editor_selected", "editor_item_selected")
        } else {
            ("row", "editor_item")
        };
        let is_hidden = is_hidden_itself(world, entity);
        let is_hidden_above = !is_hidden && !world.is_shown(entity);
        let when = |is_so, then, otherwise| StringId::new(if is_so { then } else { otherwise });
        EditorEntityItem {
            text,
            text_style: StringId::new(text_style),
            style: StringId::new(style),
            button_style: StringId::new(button_style),
            dragged: uuid.to_string(),
            indent: UiLength::Px(row.depth as f32 * INDENT_PIXELS),
            has_children: row.has_children,
            arrow: when(row.is_open, "editor.icon.open", "editor.icon.closed"),
            // A search lists every match, so its arrows do nothing.
            arrow_style: when(
                self.search.is_empty(),
                "editor_icon_muted",
                "editor_icon_disabled",
            ),
            kind_icon: StringId::new(pick_kind_icon(world, entity, row.has_children)),
            visibility_icon: when(
                is_hidden || is_hidden_above,
                "editor.icon.eye_off",
                "editor.icon.eye",
            ),
            visibility_style: when(is_hidden_above, "editor_icon_disabled", "editor_icon_muted"),
            has_eye: row.has_children || can_be_hidden(world, entity),
        }
    }

    /// Another scene was opened: no search, and only the root of a prefab is open.
    fn follow_scene(&mut self, cx: &mut EditorContext) {
        let opening = Some(cx.runtime().scene_edits().opening);
        if self.listed_opening != opening {
            self.listed_opening = opening;
            self.search.clear();
            self.before_hiding.clear();
            self.is_prefab_root_opened = false;
        }
        let root = cx.runtime().find_open_prefab_root();
        if let Some(root) = root.filter(|_| !self.is_prefab_root_opened) {
            self.is_prefab_root_opened = true;
            self.open.extend(cx.world().entities().uuid(root));
            if !cx.has_selected() {
                cx.selection.set(root);
            }
        }
    }

    fn open_ancestors_of_new_selection(&mut self, cx: &EditorContext) {
        if cx.selection.pick_count() == self.revealed_pick {
            return;
        }
        let world = cx.world();
        let mut above = cx
            .selection
            .active()
            .and_then(|entity| world.parent_of(entity));
        while let Some(entity) = above {
            self.open.extend(world.entities().uuid(entity));
            above = world.parent_of(entity);
        }
    }
    fn scroll_to_new_selection(&mut self, cx: &mut EditorContext) {
        let pick = cx.selection.pick_count();
        if std::mem::replace(&mut self.revealed_pick, pick) == pick {
            return;
        }
        let active = cx.selection.active();
        if let Some(place) = self.rows.iter().position(|row| Some(row.entity) == active) {
            let top = place as f32 * ROW_PIXELS;
            cx.shell.scroll_into_view(LIST, top, top + ROW_PIXELS);
        }
    }

    fn show_emitters(&mut self, cx: &mut EditorContext) {
        let Some(effect) = cx.effect.as_ref() else {
            return;
        };
        let names = effect.emitter_names();
        let found = names.filter(|name| matches_search(name, &self.search));
        self.emitters = found.map(str::to_owned).collect();
        let rows = self.emitters.iter().map(|name| {
            let is_selected = effect.selected_emitter.as_ref() == Some(name);
            let is_hidden = effect.hidden_emitters.contains(name);
            EditorEntityItem {
                text: name.clone(),
                style: StringId::new(if is_selected {
                    "editor_selected"
                } else {
                    "row"
                }),
                visibility_icon: StringId::new(if is_hidden {
                    "editor.icon.eye_off"
                } else {
                    "editor.icon.eye"
                }),
                ..EditorEntityItem::default()
            }
        });
        let values = [
            ("effect", file_name(&effect.path).into()),
            ("count", effect.emitter_names().count().into()),
        ];
        *cx.shell.view() = EditorOutliner {
            entities: rows.collect(),
            search: self.search.clone(),
            count: cx.shell.text_with("editor.outliner.emitters", values),
        };
    }
    fn find_emitter(&self, asked: &UiRequestedAction) -> Option<String> {
        self.emitters.get(asked.item()?).cloned()
    }

    fn find_row(&self, asked: &UiRequestedAction) -> Option<Row> {
        self.rows.get(asked.item()?).copied()
    }
    /// The row of the entity, or of the nearest one above it that is listed.
    fn find_nearest_row(&self, world: &World, entity: Option<EntityId>) -> Option<usize> {
        let mut next = entity.filter(|entity| world.entities().is_alive(*entity));
        while let Some(entity) = next {
            let place = self.rows.iter().position(|row| row.entity == entity);
            if place.is_some() {
                return place;
            }
            next = world.parent_of(entity);
        }
        None
    }

    fn toggle_children(&mut self, world: &World, row: Row) {
        // There is nothing to close until the search is cleared.
        if !self.search.is_empty() {
            return;
        }
        if let Some(uuid) = world.entities().uuid(row.entity)
            && !self.open.remove(&uuid)
        {
            self.open.insert(uuid);
        }
    }

    pub(crate) fn select_all(&self, cx: &mut EditorContext) {
        let found = self.rows.iter().filter(|row| row.is_match);
        cx.selection
            .set_range(found.map(|row| row.entity).collect());
    }

    fn select_row(&self, cx: &mut EditorContext, place: usize, keys: KeySet) {
        let picked = self.rows[place].entity;
        if keys.contains(KeyCode::MouseRight) && cx.selection.contains(picked) {
            return; // the menu is for everything that is selected
        }
        let anchor = cx.selection.anchor();
        match (SelectionChange::of_keys(keys), anchor) {
            (SelectionChange::Toggle, _) => cx.selection.toggle(picked),
            (SelectionChange::Extend, Some(anchor)) => {
                let anchor = self.find_nearest_row(cx.world(), Some(anchor));
                let anchor = anchor.unwrap_or(place);
                let between = &self.rows[anchor.min(place)..=anchor.max(place)];
                let between = between.iter().filter(|row| row.is_match);
                let mut range: Vec<_> = between
                    .map(|row| row.entity)
                    .filter(|entity| *entity != picked)
                    .collect();
                range.push(picked);
                cx.selection.set_range(range);
            }
            _ => cx.selection.set(picked),
        }
    }

    /// The arrow keys, Home and End go from row to row as in a list of files. Left and Right also close and open one.
    pub(crate) fn walk_rows(&mut self, cx: &mut EditorContext, input: &InputFrame, delta_sec: f64) {
        let is_down = |key| input.is_key_down(key);
        let has_shift = is_down(KeyCode::LeftShift) || is_down(KeyCode::RightShift);
        let chord = |key| KeyChord {
            shift: has_shift,
            ..KeyChord::new(key)
        };
        let goes_up = self.up_key.fires(input, chord(KeyCode::Up), delta_sec);
        let goes_down = self.down_key.fires(input, chord(KeyCode::Down), delta_sec);
        let first_match = |rows: &[Row]| rows.iter().position(|row| row.is_match);
        let last_match = |rows: &[Row]| rows.iter().rposition(|row| row.is_match);

        let now = self.find_nearest_row(cx.world(), cx.selection.active());
        let row = now.map(|place| self.rows[place]);
        let mut next = None;
        if chord(KeyCode::Home).was_pressed(input) {
            next = first_match(&self.rows);
        } else if chord(KeyCode::End).was_pressed(input) {
            next = last_match(&self.rows);
        } else if let Some((place, row)) = now.zip(row) {
            let after = |rows: &[Row]| first_match(&rows[place + 1..]).map(|step| place + 1 + step);
            if goes_up {
                next = last_match(&self.rows[..place]);
            } else if goes_down {
                next = after(&self.rows);
            } else if KeyChord::new(KeyCode::Right).was_pressed(input) {
                if row.is_open {
                    next = after(&self.rows);
                } else if row.has_children {
                    self.toggle_children(cx.world(), row);
                }
            } else if KeyChord::new(KeyCode::Left).was_pressed(input) {
                let active = cx.selection.active();
                let parent = active.and_then(|entity| cx.world().parent_of(entity));
                if row.is_open && self.search.is_empty() {
                    self.toggle_children(cx.world(), row);
                } else if let Some(parent) = parent {
                    cx.selection.set(parent);
                }
            }
        } else if goes_up || goes_down {
            next = first_match(&self.rows);
        }
        if let Some(place) = next {
            self.select_row(cx, place, input.keys.down);
        }
    }

    /// The eye of the entity, or of every selected one when it is among them.
    pub(crate) fn toggle_visibility(&mut self, cx: &mut EditorContext, entity: EntityId) {
        let world = cx.world();
        if !world.entities().is_alive(entity) {
            return;
        }
        let shows = is_hidden_itself(world, entity);
        if !shows && !world.is_shown(entity) {
            let name = [("name", entity_label(world, entity).into())];
            cx.say_with("editor.status.hidden_by_parent", name);
            return;
        }
        if !cx.selection.contains(entity) {
            self.set_shown(cx, entity, shows);
            return;
        }
        let selected = cx.selection.all().to_vec();
        cx.as_one_step(|cx| {
            for entity in selected {
                let world = cx.world();
                let is_alive = world.entities().is_alive(entity);
                if is_alive && is_hidden_itself(world, entity) == shows {
                    self.set_shown(cx, entity, shows);
                }
            }
        });
    }

    fn set_shown(&mut self, cx: &mut EditorContext, entity: EntityId, shown: bool) {
        let world = cx.world();
        let uuid = world.entities().uuid(entity).unwrap_or_default();
        let value = if shown {
            self.before_hiding.get(&uuid).copied().unwrap_or_default()
        } else {
            let now = world.get::<Visibility>(entity);
            let now = now.map_or(VisibilityMode::default(), |visibility| visibility.value);
            self.before_hiding.insert(uuid, now);
            VisibilityMode::Hidden
        };
        let mut params = json_object! { "Uuid": uuid.to_string() };
        params
            .entry("Components")
            .set(Visibility::NAME, json_object! { "Value": value.name() });
        if let Err(error) = cx.invoke("entity_patch", &params) {
            let reason = [("reason", error.message.into())];
            cx.show_error(cx.text_with("editor.status.visibility_failed", reason));
            return;
        }
        let world = cx.world();
        let instance = find_instance_of(world, entity);
        if let Some(shared) = instance.filter(|instance| instance.live_instance_count > 1) {
            let values = [
                ("prefab", file_name(shared.prefab.as_str()).into()),
                ("count", shared.live_instance_count.into()),
            ];
            cx.say_with("editor.status.visibility_instances", values);
        } else if !shown {
            let name = [("name", entity_label(world, entity).into())];
            cx.say_with("editor.status.hidden", name);
        }
    }

    fn type_search(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        self.search.clone_from(&asked.text);
        // The selected row may be listed again.
        self.revealed_pick = 0;
        let first = self.rows.iter().find(|row| row.is_match);
        if asked.value == UiControlValue::TextEdit(UiTextEdit::Submitted)
            && !self.search.is_empty()
            && let Some(first) = first
        {
            cx.selection.set(first.entity);
        }
    }
}

impl Panel for Outliner {
    const SCREEN: &'static str = "engine://editor/ui/panels/outliner.ui.json";
    const PARENT: &'static str = "outliner";
    type View = EditorOutliner;
    const ACTIONS: &'static [(&'static str, PanelAction<Self>)] = &[
        ("editor.outliner_search", Self::type_search),
        ("editor.deselect", |_, cx, _| cx.select_none()),
        ("editor.select_entity", |outliner, cx, asked| {
            if cx.effect.is_some() {
                let clicked = outliner.find_emitter(asked);
                let is_selected = clicked.as_deref() == cx.selected_emitter();
                cx.select_emitter(clicked.filter(|_| !is_selected));
                return;
            }
            if let Some(place) = asked.item().filter(|place| *place < outliner.rows.len()) {
                outliner.select_row(cx, place, cx.desk.keys_at_press);
            }
        }),
        ("editor.toggle_children", |outliner, cx, asked| {
            if let Some(row) = outliner.find_row(asked) {
                outliner.toggle_children(cx.world(), row);
            }
        }),
        ("editor.toggle_visibility", |outliner, cx, asked| {
            if cx.effect.is_some() {
                if let Some(emitter) = outliner.find_emitter(asked) {
                    cx.toggle_emitter(&emitter);
                }
            } else if let Some(row) = outliner.find_row(asked) {
                outliner.toggle_visibility(cx, row.entity);
            }
        }),
        ("editor.attach_entity", |outliner, cx, asked| {
            let parent = outliner.find_row(asked);
            let parent = parent.and_then(|row| cx.world().entities().uuid(row.entity));
            cx.attach_entities(&asked.text, parent);
        }),
    ];

    fn update(&mut self, cx: &mut EditorContext) {
        self.follow_scene(cx);
        self.emitters.clear();
        if cx.effect.is_some() {
            self.rows.clear();
            self.show_emitters(cx);
            return;
        }
        self.open_ancestors_of_new_selection(cx);
        let world = cx.world();
        let mut entities = world.entities().all();
        // What the game made is not part of the scene that is edited.
        if !cx.runtime().has_play_started() {
            entities.retain(|entity| !world.is_spawned_at_runtime(*entity));
        }
        self.rows = self.list_rows(world, &entities);

        let runtime = cx.runtime();
        let mut scene = runtime.scene_path().map_or_else(
            || cx.text("editor.outliner.no_scene"),
            |path| file_name(path).to_owned(),
        );
        if !runtime.scene_edits().is_empty() {
            scene.push_str(UNSAVED_MARK);
        }
        let found = self.rows.iter().filter(|row| row.is_match).count();
        let text = if self.search.is_empty() {
            "editor.outliner.entities"
        } else {
            "editor.outliner.found_entities"
        };
        let values = [
            ("scene", scene.into()),
            ("count", entities.len().into()),
            ("found", found.into()),
        ];
        let count = cx.text_with(text, values);
        let rows = self.rows.iter().map(|row| self.show_row(cx, row));
        *cx.shell.view() = EditorOutliner {
            entities: rows.collect(),
            search: self.search.clone(),
            count,
        };
        self.scroll_to_new_selection(cx);
    }
}
