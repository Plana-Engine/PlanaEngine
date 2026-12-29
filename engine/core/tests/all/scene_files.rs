use plana_core::files::{Files, MemoryFiles};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::scene_files::{
    divide_old_scene, entity_folder_of, list_files_of, read_scene, scene_of_entity_file,
    write_scene, write_scene_changes,
};

const YARD: &str = "game://scenes/yard.scene.json";
const FOLDER: &str = "game://scenes/yard.scene/";
const UUID: &str = "11111111-2222-4333-8444-555555555555";

fn entity(name: &str) -> Json {
    json_object! { "name": name, "components": Json::object() }
}

fn child(name: &str, parent: &str) -> Json {
    let child_of = json_object! { "parent": parent };
    json_object! { "name": name, "components": json_object! { "ChildOf": child_of } }
}

fn with_uuid(name: &str, uuid: &str) -> Json {
    let mut entity = entity(name);
    entity.set("uuid", uuid);
    entity
}

fn scene(entities: Vec<Json>) -> Json {
    json_object! {
        "schema_version": 5, "scene_name": "yard", "required_game_module": "farm",
        "entities": Json::Array(entities),
    }
}

fn written(entities: Vec<Json>) -> MemoryFiles {
    let files = MemoryFiles::default();
    write_scene(&files, YARD, &scene(entities)).unwrap();
    files
}

fn entity_files(files: &MemoryFiles) -> Vec<String> {
    let files = files.list(FOLDER, "").into_iter();
    files.map(|path| path.replace(FOLDER, "")).collect()
}

fn names(scene: &Json) -> Vec<&str> {
    let entities = scene["entities"].elements().iter();
    entities.map(|entity| entity.str_or("name", "")).collect()
}

fn set_entities(files: &MemoryFiles, file: &str, entities: Vec<Json>) {
    let file = format!("{FOLDER}{file}");
    let entities = json_object! { "entities": Json::Array(entities) };
    files.write(&file, &entities.to_canonical_text()).unwrap();
}

fn problem_of(files: &MemoryFiles) -> String {
    read_scene(files, YARD).unwrap_err().message
}

#[test]
fn an_entity_without_a_parent_shares_a_file_with_what_is_below_it() {
    let files = written(vec![
        child("Wheel", "Axle"),
        entity("Well"),
        child("Axle", "Cart"),
        entity("Cart"),
    ]);
    assert_eq!(
        entity_files(&files),
        ["Cart.entity.json", "Well.entity.json"]
    );
    let header = files.read_json(YARD).unwrap();
    assert!(!header.contains("entities"));
    assert_eq!(header.str_or("required_game_module", ""), "farm");
    let read = read_scene(&files, YARD).unwrap();
    assert_eq!(names(&read), ["Cart", "Wheel", "Axle", "Well"]);
    assert_eq!(read.str_or("scene_name", ""), "yard");
}

#[test]
fn a_parent_can_be_named_by_its_uuid() {
    let files = written(vec![with_uuid("Cart", UUID), child("Axle", UUID)]);
    assert_eq!(entity_files(&files), ["Cart.entity.json"]);
}

#[test]
fn an_entity_below_a_part_of_a_prefab_has_its_own_file() {
    let files = written(vec![entity("Knight"), child("Sword", "Hand")]);
    assert_eq!(
        entity_files(&files),
        ["Knight.entity.json", "Sword.entity.json"]
    );
    read_scene(&files, YARD).unwrap();
}

#[test]
fn entities_below_each_other_are_still_written() {
    let files = written(vec![child("Hen", "Egg"), child("Egg", "Hen")]);
    assert_eq!(names(&read_scene(&files, YARD).unwrap()), ["Egg", "Hen"]);
}

#[test]
fn file_names_are_ones_that_windows_allows() {
    let long = "나무".repeat(40);
    let files = written(vec![
        entity("Door: left/right?"),
        entity("con"),
        entity("COM1.old"),
        entity("command"),
        with_uuid(&long, UUID),
        with_uuid("", "11111111-2222-4333-8444-222222222222"),
    ]);
    let mut expected = vec![
        "Door_ left_right_.entity.json".to_owned(),
        "_COM1.old.entity.json".to_owned(),
        "_con.entity.json".to_owned(),
        "command.entity.json".to_owned(),
        format!("{}~55555555.entity.json", "나무".repeat(30)),
        "~22222222.entity.json".to_owned(),
    ];
    expected.sort();
    assert_eq!(entity_files(&files), expected);
    read_scene(&files, YARD).unwrap();
}

#[test]
fn entities_whose_names_differ_only_in_case_have_their_uuid_in_the_file_name() {
    let files = written(vec![with_uuid("Crate", UUID), entity("crate")]);
    let names = entity_files(&files);
    assert_eq!(names[0], "Crate~55555555.entity.json");
    assert!(names[1].starts_with("crate~"), "{names:?}");
    read_scene(&files, YARD).unwrap();

    write_scene(&files, YARD, &scene(vec![entity("crate")])).unwrap();
    assert_eq!(entity_files(&files), ["crate.entity.json"]);
}

#[test]
fn a_renamed_entity_moves_to_another_file() {
    let files = written(vec![with_uuid("Crate", UUID), entity("Well")]);
    let mut renamed = read_scene(&files, YARD).unwrap();
    renamed.get_mut("entities").unwrap()[0].set("name", "Box");
    write_scene(&files, YARD, &renamed).unwrap();
    assert_eq!(
        entity_files(&files),
        ["Box.entity.json", "Well.entity.json"]
    );
    let read = read_scene(&files, YARD).unwrap();
    assert_eq!(read["entities"][0].str_or("uuid", ""), UUID);
}

#[test]
fn only_files_that_differ_are_written() {
    let files = written(vec![entity("Crate"), entity("Well")]);
    let untouched = "a file that is not written again";
    files
        .write("game://scenes/yard.scene/notes.txt", untouched)
        .unwrap();
    let refusing = OnlyWrites {
        files: &files,
        allowed: "game://scenes/yard.scene/Crate.entity.json",
    };
    let mut changed = read_scene(&files, YARD).unwrap();
    changed.get_mut("entities").unwrap()[0].set("prefab", "game://prefabs/crate.prefab.json");
    write_scene(&refusing, YARD, &changed).unwrap();
    assert_eq!(read_scene(&files, YARD).unwrap(), changed);
    assert!(entity_files(&files).contains(&"notes.txt".to_owned()));
}

#[test]
fn a_file_in_other_words_stays_while_its_entities_do_not_change() {
    let files = written(vec![entity("Crate"), entity("Well")]);
    let in_files = read_scene(&files, YARD).unwrap();
    let well = format!("{FOLDER}Well.entity.json");
    let in_other_words = r#"{"entities": [{"name": "Well", "components": {}}]}"#;
    files.write(&well, in_other_words).unwrap();
    let mut changed = in_files.clone();
    changed.get_mut("entities").unwrap()[0].set("prefab", "game://prefabs/crate.prefab.json");
    write_scene_changes(&files, YARD, Some(&in_files), &changed).unwrap();
    assert_eq!(files.read(&well).unwrap(), in_other_words.as_bytes());
    assert_eq!(read_scene(&files, YARD).unwrap(), changed);
}

struct OnlyWrites<'a> {
    files: &'a MemoryFiles,
    allowed: &'a str,
}

impl Files for OnlyWrites<'_> {
    fn read(&self, path: &str) -> plana_core::error::Result<Vec<u8>> {
        self.files.read(path)
    }
    fn write(&self, path: &str, text: &str) -> plana_core::error::Result<()> {
        assert_eq!(path, self.allowed);
        self.files.write(path, text)
    }
    fn list(&self, folder: &str, suffix: &str) -> Vec<String> {
        self.files.list(folder, suffix)
    }
}

#[test]
fn an_entity_in_two_files_is_an_error() {
    let files = written(vec![
        entity("Cart"),
        child("Wheel", "Cart"),
        entity("Wagon"),
    ]);
    set_entities(
        &files,
        "Wagon.entity.json",
        vec![entity("Wagon"), child("Wheel", "Wagon")],
    );
    let problem = problem_of(&files);
    for part in ["Cart.entity.json", "Wagon.entity.json", "'Wheel'"] {
        assert!(problem.contains(part), "{problem}");
    }
}

#[test]
fn an_entity_in_the_file_of_another_is_an_error_that_names_its_file() {
    let files = written(vec![entity("Crate"), entity("Well")]);
    set_entities(
        &files,
        "Crate.entity.json",
        vec![entity("Crate"), entity("Barrel")],
    );
    let problem = problem_of(&files);
    assert!(problem.contains("Barrel.entity.json"), "{problem}");

    // Two people each made a crate, and one gave the file a name of their own.
    set_entities(&files, "Crate.entity.json", vec![entity("Crate")]);
    set_entities(
        &files,
        "Crate 2.entity.json",
        vec![with_uuid("Crate", UUID)],
    );
    let problem = problem_of(&files);
    assert!(problem.contains("Crate~55555555.entity.json"), "{problem}");
}

#[test]
fn an_entity_file_holds_nothing_but_entities() {
    let files = written(vec![entity("Crate")]);
    let path = format!("{FOLDER}Crate.entity.json");
    for text in [
        "{}",
        "[]",
        r#"{"entities": {}}"#,
        r#"{"entities": [], "schema_version": 5}"#,
    ] {
        files.write(&path, text).unwrap();
        let problem = problem_of(&files);
        assert!(problem.contains(&path), "{problem}");
    }
}

#[test]
fn a_scene_that_holds_its_entities_itself_is_divided_once() {
    let files = MemoryFiles::default();
    let old = scene(vec![entity("Well"), child("Bucket", "Well")]);
    files.write(YARD, &old.to_canonical_text()).unwrap();
    assert!(problem_of(&files).contains(FOLDER));
    assert!(divide_old_scene(&files, YARD).unwrap());
    assert_eq!(read_scene(&files, YARD).unwrap(), old);
    assert_eq!(
        list_files_of(&files, YARD),
        [YARD.to_owned(), format!("{FOLDER}Well.entity.json")]
    );
    assert!(!divide_old_scene(&files, YARD).unwrap());
}

#[test]
fn a_scene_without_entities_is_only_its_header() {
    let files = written(Vec::new());
    assert_eq!(list_files_of(&files, YARD), [YARD]);
    assert_eq!(read_scene(&files, YARD).unwrap(), scene(Vec::new()));
}

#[test]
fn an_entity_file_belongs_to_the_scene_of_its_folder() {
    assert_eq!(entity_folder_of(YARD).unwrap(), FOLDER);
    assert_eq!(entity_folder_of("game://prefabs/a.prefab.json"), None);
    let file = format!("{FOLDER}Crate.entity.json");
    assert_eq!(scene_of_entity_file(&file).unwrap(), YARD);
    assert_eq!(scene_of_entity_file(YARD), None);
    assert_eq!(scene_of_entity_file("game://yard/Crate.entity.json"), None);
    let files = MemoryFiles::default();
    let prefab = "game://prefabs/a.prefab.json";
    assert_eq!(list_files_of(&files, prefab), [prefab]);
    assert!(write_scene(&files, prefab, &scene(Vec::new())).is_err());
}

#[test]
fn names_of_the_file_follow_the_entities_when_one_of_two_goes() {
    let two = vec![with_uuid("Crate", UUID), entity("Crate")];
    let files = written(two);
    assert_eq!(entity_files(&files).len(), 2);
    write_scene(&files, YARD, &scene(vec![with_uuid("Crate", UUID)])).unwrap();
    assert_eq!(entity_files(&files), ["Crate.entity.json"]);
}
