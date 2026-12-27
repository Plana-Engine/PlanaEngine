use std::collections::BTreeMap;

use plana_core::bail;
use plana_core::error::{ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::FieldFilter;
use plana_core::string_id::StringId;
use plana_platform::files::{Files, MemoryFiles};
use plana_world::tuning_file::{
    check_tuning_file, find_unsaved_tuning_fields, load_tuning_file, replace_tuning_from_file,
    replace_tuning_from_file_upgrading, save_tuning_file, tuning_file_json,
};
use plana_world::world::{TuningOwner, World};
use plana_world::{Reflect, Resource};

use crate::{fails, message, parse};

#[derive(Clone, Debug, Reflect, Resource)]
#[resource(tuning = "spring_bone")]
struct SpringParams {
    #[field(default = 60.0, at_least = 1.0)]
    reference_rate_hz: f32,
    #[field(view_option)]
    shows_bones: bool,
}

#[derive(Clone, Debug, Reflect, Resource)]
#[resource(tuning = "input_bindings")]
struct BindingParams {
    #[field(keeps_unnamed_entries, default = default_contexts())]
    contexts: BTreeMap<StringId, BTreeMap<StringId, Vec<String>>>,
}

fn default_contexts() -> BTreeMap<StringId, BTreeMap<StringId, Vec<String>>> {
    let jump = BTreeMap::from([(StringId::new("jump"), vec!["Space".to_owned()])]);
    BTreeMap::from([(StringId::new("Default"), jump)])
}

const NAME: &str = "spring_bone";
const PATH: &str = "engine://tuning/spring_bone.json";

fn springs() -> World {
    let mut world = World::new(1);
    world.register_tuning::<SpringParams>(TuningOwner::Engine);
    world
}
fn rate(world: &World) -> f32 {
    world.resource::<SpringParams>().unwrap().reference_rate_hz
}
fn file(rate_hz: f64) -> Json {
    json_object! { "SchemaVersion": 1, "Values": json_object! { "ReferenceRateHz": rate_hz } }
}

#[test]
fn a_tuning_loads_only_its_file_format_and_patches_only_fields() {
    let mut world = springs();
    replace_tuning_from_file(&mut world, NAME, file(10.0)).unwrap();
    for text in [
        "[]",
        r#"{"SchemaVersion": 2}"#,
        r#"{"Values": {"ReferenceRateHz": 12.0}}"#,
        r#"{"SchemaVersion": 1, "Values": {"ReferenceRateHz": 0.5}}"#,
    ] {
        assert!(
            replace_tuning_from_file(&mut world, NAME, parse(text)).is_err(),
            "{text}"
        );
    }
    let custom = parse(r#"{"SchemaVersion": 1, "Custom": {}}"#);
    assert!(message(replace_tuning_from_file(&mut world, NAME, custom)).contains("Custom"));
    assert!(world.patch_tuning(NAME, &Json::array()).is_err());
    assert!(world.patch_tuning(NAME, &file(12.0)).is_err());
    assert_eq!(rate(&world), 10.0);
    fails(
        world.patch_tuning("nothing", &Json::object()),
        ErrorCode::NotFound,
        "nothing",
    );
}

#[test]
fn the_revision_goes_on_with_every_write() {
    let mut world = springs();
    let mut last = world.tuning_revision::<SpringParams>();
    let mut check = |world: &World, goes_on: bool, expected: f32| {
        let now = world.tuning_revision::<SpringParams>();
        assert_eq!((now > last, rate(world)), (goes_on, expected));
        last = now;
    };
    world
        .patch_tuning(NAME, &json_object! { "ReferenceRateHz": 30.0 })
        .unwrap();
    check(&world, true, 30.0);
    assert!(
        world
            .patch_tuning(NAME, &json_object! { "ReferenceRateHz": 0.5 })
            .is_err()
    );
    check(&world, false, 30.0);
    replace_tuning_from_file(&mut world, NAME, json_object! { "SchemaVersion": 1 }).unwrap();
    check(&world, true, 60.0);
    world
        .patch_tuning(
            NAME,
            &json_object! { "ReferenceRateHz": 50.0, "ShowsBones": true },
        )
        .unwrap();
    check(&world, true, 50.0);
    world.replace_tuning(NAME, &Json::object()).unwrap();
    check(&world, true, 60.0);
    assert!(world.resource::<SpringParams>().unwrap().shows_bones);
}

#[test]
fn a_file_holds_only_changed_values() {
    let mut world = springs();
    let slot = world.find_tuning(NAME).unwrap();
    check_tuning_file(slot, file(10.0)).unwrap();
    assert_eq!(
        message(check_tuning_file(slot, file(60.0))),
        "'ReferenceRateHz' repeats its default; a tuning file holds only changed values"
    );

    let files = MemoryFiles::default();
    world
        .patch_tuning(
            NAME,
            &json_object! { "ReferenceRateHz": 55.0, "ShowsBones": true },
        )
        .unwrap();
    let unsaved =
        |world: &World| find_unsaved_tuning_fields(world, world.find_tuning(NAME).unwrap());
    assert_eq!(
        unsaved(&world).to_compact_text(),
        r#"{"ReferenceRateHz":55.0}"#
    );
    save_tuning_file(&mut world, NAME, &files, PATH).unwrap();
    assert!(unsaved(&world).is_empty());
    let values = files
        .read_json(PATH)
        .unwrap()
        .get("Values")
        .to_compact_text();
    assert_eq!(values, r#"{"ReferenceRateHz":55.0}"#);
    world.replace_tuning(NAME, &Json::object()).unwrap();
    load_tuning_file(&mut world, NAME, &files, PATH).unwrap();
    assert_eq!(rate(&world), 55.0);
    world.clear();
    assert_eq!((rate(&world), world.tunings().len()), (55.0, 1));
}

#[test]
fn a_file_that_could_not_be_read_is_not_overwritten() {
    let mut world = springs();
    let files = MemoryFiles::default();
    files.write(PATH, "{ not json").unwrap();
    assert!(load_tuning_file(&mut world, NAME, &files, PATH).is_err());
    fails(
        save_tuning_file(&mut world, NAME, &files, PATH),
        ErrorCode::Refused,
        "nothing was written",
    );
    assert_eq!(files.read(PATH).unwrap(), b"{ not json");
}

#[test]
fn an_old_file_is_upgraded_before_it_applies() {
    fn wrap_actions(root: &mut Json) -> Result<()> {
        let actions = root.get("Actions").clone();
        if !actions.is_object() {
            bail!("actions: missing");
        }
        root.set(
            "Values",
            json_object! { "Contexts": json_object! { "Default": actions } },
        );
        root.remove("Actions");
        Ok(())
    }
    let mut world = World::new(1);
    world.register_tuning::<BindingParams>(TuningOwner::Game);
    let old = parse(r#"{"SchemaVersion": 1, "Actions": {"Flashlight": ["KeyF"]}}"#);
    replace_tuning_from_file_upgrading(&mut world, "input_bindings", old, &[wrap_actions]).unwrap();
    let values = world
        .tuning_to_json("input_bindings", FieldFilter::Saved)
        .to_compact_text();
    assert_eq!(
        values,
        r#"{"Contexts":{"Default":{"Flashlight":["KeyF"]}}}"#
    );
}

#[test]
fn a_file_of_named_entries_holds_only_those_that_differ() {
    const BINDINGS: &str = "input_bindings";
    let mut world = World::new(1);
    world.register_tuning::<BindingParams>(TuningOwner::Engine);
    let contexts = parse(r#"{"Contexts": {"Driving": {"brake": ["Space"]}}}"#);
    world.patch_tuning(BINDINGS, &contexts).unwrap();
    let written = tuning_file_json(&world, BINDINGS);
    let names = written.get("Values").get("Contexts").members();
    assert_eq!(names.keys().collect::<Vec<_>>(), ["Driving"]);

    let before = world.tuning_to_json(BINDINGS, FieldFilter::InFile);
    replace_tuning_from_file(&mut world, BINDINGS, written).unwrap();
    assert_eq!(world.tuning_to_json(BINDINGS, FieldFilter::InFile), before);
}
