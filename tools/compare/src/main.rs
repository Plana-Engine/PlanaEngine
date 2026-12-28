//! Runs the same operations as the C++ engine in `cpp/oracle.cpp` and writes what came out, one line per operation:
//! `plana_compare types <module> <out>` and
//! `plana_compare run <module> <game content> <operations> <out> <engine content>`; more in `modules.rs`.

mod game_components;
mod modules;
mod ported;

use std::collections::{BTreeMap, HashMap};
use std::fs::File;
use std::io::{BufRead, BufReader, BufWriter, Write};
use std::num::NonZeroU32;
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::path::Path;
use std::rc::Rc;

use plana_core::asset_path::PrefabPath;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::files::{Files, MemoryFiles};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::logging as log;
use plana_core::math::{Vec3, WorldPosition};
use plana_core::reflect::{FieldDecider, FieldFilter, FieldInfo, Reflect, TypeInfo};
use plana_core::uuid::Uuid;
use plana_platform::file_system::{Access, FileSystem};
use plana_world::components::{Camera, ChildOf, DepthOfField, Projection, Transform, Visibility};
use plana_world::entity::EntityId;
use plana_world::prefab::authoring::{self, PrefabFileChange};
use plana_world::prefab::variant::{check_variants, make_prefab_file, read_whole_prefab};
use plana_world::prefab::{PendingSpawn, PrefabTemplate, SpawnOptions};
use plana_world::scene::{self, edits::SceneEditSet};
use plana_world::world::{Snapshot, World};

struct Driver {
    files: Rc<dyn Files>,
    world: World,
    snapshots: HashMap<String, Snapshot>,
    edits: SceneEditSet,
    kept: SceneEditSet,
    clip: Json,
    module: &'static str,
}

fn fail(error: Error) -> Json {
    let code = match error.code {
        ErrorCode::NotFound => "NotFound",
        ErrorCode::InvalidData => "InvalidData",
        ErrorCode::Unsupported => "Unsupported",
        ErrorCode::IoFailed => "IoFailed",
        ErrorCode::Refused => "Refused",
        ErrorCode::Cancelled => "Cancelled",
        ErrorCode::DeviceLost => "DeviceLost",
        ErrorCode::Internal => "Internal",
    };
    json_object! { "code": code, "error": error.message }
}
fn done(result: Result<()>) -> Json {
    value(result.map(|()| "ok"))
}
fn value(result: Result<impl Into<Json>>) -> Json {
    result.map_or_else(fail, Into::into)
}
/// The text that C++ returns: empty when no rule is broken.
fn rule_errors(checked: Result<()>) -> Json {
    checked
        .err()
        .map_or_else(String::new, |error| error.message)
        .into()
}
fn filter(op: &Json) -> FieldFilter {
    match op.str_or("filter", "") {
        "Saved" => FieldFilter::Saved,
        "Editable" => FieldFilter::Editable,
        "InFile" => FieldFilter::InFile,
        _ => FieldFilter::All,
    }
}
fn texts(list: &Json) -> Vec<String> {
    list.elements()
        .iter()
        .filter_map(Json::as_str)
        .map(str::to_owned)
        .collect()
}
fn path(op: &Json) -> PrefabPath {
    PrefabPath::from_text(op.str_or("path", ""))
}
fn uuids(list: impl IntoIterator<Item = Uuid>) -> Json {
    Json::Array(
        list.into_iter()
            .map(|uuid| Json::from(uuid.to_string()))
            .collect(),
    )
}
fn list(uuid: Option<Uuid>) -> String {
    uuid.unwrap_or(Uuid::NIL).to_string()
}
fn patched<T: Reflect>(fields: &Json) -> T {
    let mut value = T::default();
    let _ = value.patch(fields, FieldFilter::All);
    value
}

/// "world" has only the types of that module, "ported" those of every module that is ported, a game also its own.
fn register(world: &mut World, module: &str, files: &Rc<dyn Files>) {
    if module != "world" {
        ported::register(world, files, module);
    }
    game_components::register(world, module);
}

/// For an operation that names an entity while there is none.
const GONE: EntityId = EntityId {
    index: u32::MAX,
    generation: NonZeroU32::MIN,
};

impl Driver {
    fn new(module: &'static str, files: Rc<dyn Files>) -> Self {
        let mut world = World::new(1);
        register(&mut world, module, &files);
        world.prefabs.files = Some(files.clone());
        Self {
            files,
            world,
            snapshots: HashMap::new(),
            edits: SceneEditSet::default(),
            kept: SceneEditSet::default(),
            clip: Json::Null,
            module,
        }
    }

    fn at(&self, number: &Json) -> EntityId {
        let all = self.world.entities().all();
        number
            .as_usize()
            .filter(|_| !all.is_empty())
            .map_or(GONE, |number| all[number % all.len()])
    }
    fn alive(&self, number: &Json) -> Option<EntityId> {
        Some(self.at(number)).filter(|&entity| self.world.entities().is_alive(entity))
    }
    fn many(&self, numbers: &Json) -> Vec<EntityId> {
        numbers
            .elements()
            .iter()
            .filter_map(|number| self.alive(number))
            .collect()
    }
    fn uuid(&self, entity: EntityId) -> Uuid {
        self.world.entities().uuid(entity).unwrap_or(Uuid::NIL)
    }
    fn uuids(&self, entities: &[EntityId]) -> Json {
        uuids(entities.iter().map(|&entity| self.uuid(entity)))
    }

    /// Puts the UUID of the entity in place of every "@number".
    fn fill(&self, json: &mut Json) {
        match json {
            Json::Object(members) => members.values_mut().for_each(|member| self.fill(member)),
            Json::Array(elements) => elements.iter_mut().for_each(|element| self.fill(element)),
            _ => {
                let number = json
                    .as_str()
                    .and_then(|text| text.strip_prefix('@'))
                    .filter(|number| !number.is_empty());
                if let Some(number) = number.map(|number| number.parse::<u32>().unwrap_or(0)) {
                    *json = self.uuid(self.at(&Json::from(number))).to_string().into();
                }
            }
        }
    }

    fn dump(&self, filter: FieldFilter) -> Json {
        let entry = |entity: EntityId| {
            let pools: Vec<_> = self
                .world
                .pools_of(entity)
                .iter()
                .map(|pool| pool.info().name)
                .collect();
            json_object! {
                "index": entity.index, "generation": entity.generation.get(),
                "data": self.world.entity_to_json(entity, filter), "pools": pools,
            }
        };
        Json::Array(self.world.entities().all().into_iter().map(entry).collect())
    }

    fn spawn_options(&self, op: &Json) -> SpawnOptions {
        let mut options = SpawnOptions::at(WorldPosition::new(
            op["x"].as_f64().unwrap_or(0.0),
            0.0,
            0.0,
        ));
        options.name = op.str_or("name", "").to_owned();
        options.scale = op["scale"].as_f32().map(Vec3::splat);
        if op.contains("parent") {
            options.parent = self.world.entities().find_ref(self.at(&op["parent"]));
        }
        options
    }

    #[expect(clippy::too_many_lines)]
    fn run(&mut self, mut op: Json) -> Json {
        self.fill(&mut op);
        let entity = self.at(&op["e"]);
        let alive = self.alive(&op["e"]);
        let files = self.files.clone();
        let world = &mut self.world;
        let ok = Json::from("ok");
        match op.str_or("op", "") {
            "spawn" => {
                let made = world.spawn(op.str_or("name", ""));
                self.uuid(made).to_string().into()
            }
            "spawn_uuid" => {
                let uuid = Uuid::parse(op.str_or("uuid", "")).unwrap_or(Uuid::NIL);
                world.spawn_with_uuid(op.str_or("name", ""), uuid).is_some().into()
            }
            "despawn" => {
                if world.entities().is_alive(entity) {
                    world.despawn(entity);
                }
                ok
            }
            "patch" => done(world.patch_components_json(entity, &op["components"], filter(&op))),
            "check" => done(world.check_components_json(alive, &op["components"], filter(&op))),
            "remove" => done(world.remove_components_by_name(entity, &texts(&op["names"]))),
            "restore_engine" => done(world.restore_engine_state_json(entity, &op["components"])),
            "sync" => {
                world.sync_transforms();
                ok
            }
            "clear" => {
                world.clear();
                ok
            }
            "cmd_despawn" => {
                world.commands().despawn(entity);
                ok
            }
            "cmd_insert" => {
                let (commands, fields) = (world.commands(), &op["value"]);
                match op.str_or("type", "") {
                    "Transform" => commands.insert(entity, patched::<Transform>(fields)),
                    "ChildOf" => commands.insert(entity, patched::<ChildOf>(fields)),
                    "Camera" => commands.insert(entity, patched::<Camera>(fields)),
                    "Projection" => commands.insert(entity, patched::<Projection>(fields)),
                    "Visibility" => commands.insert(entity, patched::<Visibility>(fields)),
                    "DepthOfField" => commands.insert(entity, patched::<DepthOfField>(fields)),
                    _ => {}
                }
                ok
            }
            "cmd_remove" => {
                let commands = world.commands();
                match op.str_or("type", "") {
                    "Transform" => commands.remove::<Transform, _>(entity),
                    "ChildOf" => commands.remove::<ChildOf, _>(entity),
                    "Camera" => commands.remove::<Camera, _>(entity),
                    "Projection" => commands.remove::<Projection, _>(entity),
                    "Visibility" => commands.remove::<Visibility, _>(entity),
                    "DepthOfField" => commands.remove::<DepthOfField, _>(entity),
                    _ => {}
                }
                ok
            }
            "cmd_spawn" => {
                let options = self.spawn_options(&op);
                self.world.commands().spawn_prefab(&path(&op), options).id.to_string().into()
            }
            "spawn_now" => {
                let options = self.spawn_options(&op);
                let root = Uuid::from_name(op.str_or("root", ""));
                done(self.world.spawn_prefab_now(PendingSpawn { prefab: path(&op), root, options }))
            }
            "apply" => {
                world.apply_commands();
                ok
            }
            "load_scene" => done(scene::load_scene(world, &op["scene"])),
            "load_scene_with_edits" => {
                let kept = &self.kept;
                let after = |world: &mut World| authoring::apply_instance_edits(world, kept);
                done(scene::load_scene_with(world, &op["scene"], &after))
            }
            "load_scene_file" => done(scene::load_scene_file(world, &*files, op.str_or("path", ""))),
            "hot_reload" => done(scene::hot_reload_scene(world, &op["scene"], op.get("previous"))),
            "scene" => scene::scene_to_json(world),
            "file_form" => {
                let mut document = op["scene"].clone();
                scene::to_file_form(world, &mut document, op.str_or("prefix", ""));
                document
            }
            "resolve_names" => {
                let mut document = op["scene"].clone();
                value(scene::resolve_file_names(world, &mut document, op.str_or("prefix", "")).map(|()| document))
            }
            "dump" => self.dump(filter(&op)),
            "inspect" => world.inspect(),
            "snapshot" => {
                let slot = op.str_or("slot", "").to_owned();
                value(world.capture_snapshot().map(|snapshot| {
                    self.snapshots.insert(slot, snapshot);
                    ok
                }))
            }
            "restore" => match self.snapshots.get(op.str_or("slot", "")) {
                Some(snapshot) => done(world.restore_snapshot(snapshot)),
                None => "none".into(),
            },
            "write_file" => {
                let text = op.get("text").and_then(Json::as_str).map(str::to_owned);
                let text = text.unwrap_or_else(|| op["json"].to_canonical_text());
                done(files.write(op.str_or("path", ""), &text))
            }
            "prefab_reload" => done(world.reload_prefab(&path(&op), &op["json"]).map(|_| ())),
            "read_prefab" => value(PrefabTemplate::read_file(world, &*files, &path(&op)).map(|template| {
                let entities: Vec<_> = template
                    .entities
                    .iter()
                    .map(|entity| {
                        json_object! {
                            "uuid": entity.uuid.to_string(), "parent": list(entity.parent), "name": &entity.name,
                            "components": entity.components.clone(),
                        }
                    })
                    .collect();
                let bases: Vec<_> = template.bases.iter().map(|base| base.as_str().to_owned()).collect();
                json_object! { "entities": entities, "bases": bases, "module": template.required_game_module.as_deref().unwrap_or_default() }
            })),
            "make_prefab_file" => {
                let make = || -> Result<Json> {
                    let file = files.read_json(op.str_or("path", ""))?;
                    let whole = read_whole_prefab(world, &*files, &path(&op), &file)?;
                    let made = make_prefab_file(world, &*files, &path(&op), whole.clone())?;
                    Ok(json_object! { "whole": whole, "file": made })
                };
                value(make())
            }
            "check_variants" => done(check_variants(world, &*files, &path(&op), &op["json"])),
            "members" => uuids(world.prefab_instance_members(entity)),
            "descendants" => {
                let roots = self.many(&op["roots"]);
                self.uuids(&self.world.with_descendants(&roots))
            }
            "unique_name" => world.make_unique_name(op.str_or("name", "")).into(),
            "check_parent" => {
                let parent = Uuid::parse(op.str_or("parent", ""));
                done(parent.map_or(Ok(()), |parent| world.check_parent(entity, parent)))
            }
            "rules" => rule_errors(world.check_all_rules()),
            "recheck" => rule_errors(world.recheck_rules()),
            "rule_errors" => rule_errors(world.check_rules_after(alive, &op["components"], &texts(&op["names"]))),
            "build_prefab" => value(authoring::build_prefab_from_entities(world, entity)),
            "copy" => value(authoring::copy_entities(&self.world, &self.many(&op["roots"])).inspect(|copied| {
                self.clip = copied.clone();
            })),
            "set_clip" => {
                self.clip = op["clip"].clone();
                ok
            }
            name @ ("paste" | "duplicate") => {
                let made = if name == "paste" {
                    authoring::paste_entities(&mut self.world, &self.clip, alive)
                } else {
                    let roots = self.many(&op["roots"]);
                    authoring::duplicate_entities(&mut self.world, &roots)
                };
                value(made.map(|made| json_object! { "roots": self.uuids(&made.roots), "all": self.uuids(&made.all) }))
            }
            "instance_of" => authoring::find_instance_of(world, entity).map_or(Json::Null, |found| {
                json_object! {
                    "root": self.uuid(found.root).to_string(), "prefab": found.prefab.as_str(),
                    "local": list(found.local_uuid), "count": found.live_instance_count,
                }
            }),
            "part_stays" => done(authoring::check_part_stays_in_instance(
                world,
                entity,
                &op["components"],
                &texts(&op["names"]),
            )),
            "parts_can_go" => done(authoring::check_parts_can_go(&self.world, &self.many(&op["roots"]))),
            "moved_links" => {
                let pair = |pair: &Json| (self.uuid(self.at(&pair[0])), self.uuid(self.at(&pair[1])));
                let moved: BTreeMap<_, _> = op["moved"].elements().iter().map(pair).collect();
                let entry = |(entity, components)| {
                    json_object! { "e": self.uuid(entity).to_string(), "components": components }
                };
                Json::Array(authoring::find_moved_links(&self.world, &moved).into_iter().map(entry).collect())
            }
            "rec_spawn" => {
                if world.entities().is_alive(entity) {
                    self.edits.record_spawn(world, entity, None);
                }
                ok
            }
            "rec_fields" => {
                if world.entities().is_alive(entity) {
                    let names = texts(&op["names"]);
                    let names: Vec<_> = names.iter().map(String::as_str).collect();
                    self.edits.record_fields(world, entity, op.str_or("component", ""), &names);
                }
                ok
            }
            "rec_name" => {
                if world.entities().is_alive(entity) {
                    self.edits.record_name(world, entity);
                }
                ok
            }
            "rec_removed" => {
                if world.entities().is_alive(entity) {
                    self.edits.record_component_removed(world, entity, op.str_or("component", ""));
                }
                ok
            }
            "rec_destroyed" => {
                if world.entities().is_alive(entity) {
                    let gone = world.with_descendants(&[entity]);
                    authoring::record_despawned_with(&mut self.edits, world, entity, &gone);
                    world.despawn(entity);
                }
                ok
            }
            "edits_discard" => {
                self.edits.discard_entity_edits(self.uuid(entity));
                ok
            }
            "edits_forget" => {
                let mut saved = World::new(1);
                register(&mut saved, self.module, &files);
                saved.prefabs.files = Some(files);
                let loaded = scene::load_scene(&mut saved, &op["scene"]);
                if loaded.is_ok() {
                    self.edits.forget_unchanged(&saved, self.uuid(entity));
                }
                done(loaded)
            }
            "edits" => self.edits.to_json(),
            "edits_inspect" => self.edits.inspect(),
            "edits_from" => done(SceneEditSet::from_json(&op["json"]).map(|edits| self.edits = edits)),
            "edits_apply" => {
                let mut document = op.get("scene").cloned().unwrap_or_else(|| scene::scene_to_json(world));
                let skipped = self.edits.apply_to(&mut document);
                json_object! { "scene": document, "skipped": uuids(skipped) }
            }
            "edits_put" => {
                let put = authoring::put_edits_into_scene(world, &*files, op["scene"].clone(), self.edits.clone());
                self.kept = put.instance_edits;
                json_object! { "scene": put.scene, "skipped": uuids(put.skipped), "instance": self.kept.to_json() }
            }
            "take_instance" => {
                self.kept = authoring::take_instance_edits(world, &*files, &mut self.edits);
                json_object! { "taken": self.kept.to_json(), "left": self.edits.to_json() }
            }
            "apply_instance" => done(authoring::apply_instance_edits(world, &self.kept)),
            "patch_backs" => {
                let taken = authoring::take_prefab_file_changes(world, &*files, &mut self.edits);
                let entry = |back: PrefabFileChange| {
                    json_object! {
                        "prefab": back.prefab.as_str(), "file": back.new_file, "count": back.instance_count,
                        "overruled": back.overruled_count,
                    }
                };
                value(taken.map(|backs| {
                    json_object! {
                        "files": Json::Array(backs.into_iter().map(entry).collect()), "left": self.edits.to_json(),
                    }
                }))
            }
            "request" => done(world.send_request_json(op.str_or("type", ""), &op["fields"])),
            "waiting" => world.waiting_requests_to_json(),
            "end_tick" => Json::Array(
                world
                    .end_request_tick()
                    .into_iter()
                    .map(|(name, count)| json_object! { "type": name, "count": count })
                    .collect(),
            ),
            _ => "unknown op".into(),
        }
    }
}

fn field_to_json(field: &FieldInfo, elements: &mut BTreeMap<String, Json>) -> Json {
    let flags = [
        field.flags.transient,
        field.flags.read_only,
        field.flags.required,
        field.flags.linear_color,
        field.flags.advanced,
        field.flags.view_option,
    ];
    let bits: u32 = flags
        .iter()
        .enumerate()
        .map(|(bit, &set)| u32::from(set) << bit)
        .sum();
    let mut json = json_object! {
        "key": field.key, "description": field.description, "kind": format!("{:?}", field.kind),
        "element_kind": format!("{:?}", field.element_kind), "flags": bits,
        "enum": Json::Array(field.enum_names.iter().map(|&name| name.into()).collect()), "step": field.step,
        "min": field.minimum, "max": field.maximum,
        "slider_min": field.slider.map_or(Json::Null, |slider| slider.0.into()),
        "slider_max": field.slider.map_or(Json::Null, |slider| slider.1.into()),
        "when_set": field.value_when_set.clone().unwrap_or(Json::Null), "schema": field.json_schema(),
    };
    if let Some(rule) = field.replication {
        let by_owner = rule.decided_by == FieldDecider::Owner;
        json.set(
            "replicated",
            json_object! { "by_owner": by_owner, "precision": rule.precision },
        );
    }
    if let Some(element) = (field.element_type)() {
        json.set("element_type", element.name);
        let described = type_to_json(element, elements);
        elements.insert(element.name.to_owned(), described);
    }
    json
}
fn type_to_json(info: &TypeInfo, elements: &mut BTreeMap<String, Json>) -> Json {
    let names =
        |names: &[&'static str]| Json::Array(names.iter().map(|&name| name.into()).collect());
    json_object! {
        "name": info.name, "description": info.description, "runtime_only": info.runtime_only,
        "root_only": info.root_only, "fixed_at_spawn": info.fixed_at_spawn, "saved_in_game": info.saved_in_game,
        "requires": names(info.required_components), "conflicts": names(info.conflicting_components),
        "fields": Json::Array(info.fields.iter().map(|field| field_to_json(field, elements)).collect()),
    }
}
fn write_types(module: &str, out: &str) {
    let mut world = World::new(1);
    let files: Rc<dyn Files> = Rc::new(MemoryFiles::default());
    register(&mut world, module, &files);
    let mut elements = BTreeMap::new();
    let mut types = Json::array();
    for info in world.component_types() {
        let mut json = type_to_json(info, &mut elements);
        if let Some(pool) = world.pool_by_name(info.name) {
            json.set("default", pool.default_json());
        }
        types.push(json);
    }
    let mut requests = Json::array();
    for info in world.request_types() {
        requests.push(type_to_json(info, &mut elements));
    }
    let mut tunings = Json::array();
    for slot in world.tunings() {
        let mut json = type_to_json(slot.info, &mut elements);
        json.set("tuning", slot.name);
        json.set("default", slot.defaults.clone());
        tunings.push(json);
    }
    let text =
        json_object! {
        "types": types, "elements": Json::Object(elements), "requests": requests, "tunings": tunings,
    }
    .to_canonical_text();
    std::fs::write(out, text).expect("the file can be written");
}

fn main() {
    let arguments: Vec<&'static str> = std::env::args()
        .skip(1)
        .map(|argument| &*argument.leak())
        .collect();
    let (module, game, operations, out, engine) = match arguments[..] {
        ["types", module, out] => return write_types(module, out),
        ["modules", game, commands, out] => return modules::run(game, commands, out),
        ["run", module, game, operations, out, engine] => (module, game, operations, out, engine),
        _ => panic!("see the top of this file for the arguments"),
    };
    std::panic::set_hook(Box::new(|_| {}));
    let mut out = BufWriter::new(File::create(out).expect("the output can be written"));
    let lines = BufReader::new(File::open(operations).expect("the operations can be read")).lines();
    for (case, line) in lines.enumerate() {
        let mut folders = FileSystem::default();
        folders.mount_folder("game", Path::new(game), 0, Access::ReadWrite);
        folders.mount_folder("engine", Path::new(engine), 0, Access::ReadWrite);
        Uuid::repeat_random();
        let mut driver = Driver::new(module, Rc::new(folders));
        let operations =
            Json::parse(line.expect("the line is text").as_bytes()).expect("the line is JSON");
        for (number, op) in operations.elements().iter().enumerate() {
            let (result, _) =
                log::capture(|| catch_unwind(AssertUnwindSafe(|| driver.run(op.clone()))));
            let text = match &result {
                Ok(json) => json.to_compact_text(),
                Err(panic) => {
                    let text = panic.downcast_ref::<String>().map(String::as_str);
                    let text = text
                        .or(panic.downcast_ref::<&str>().copied())
                        .unwrap_or("?");
                    format!("PANIC {}", text.replace('\n', " "))
                }
            };
            writeln!(out, "{case} {number} {text}").expect("the output can be written");
            if result.is_err() {
                break;
            }
        }
    }
}
