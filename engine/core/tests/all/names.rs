use plana_core::json::Json;
use plana_core::names::{
    describe_unknown_name, file_name, find_closest_name, is_file_name_character, shorten,
};
use plana_core::reflect::{FieldFilter, FieldValue};
use plana_core::string_id::StringId;

#[test]
fn an_unknown_name_shows_the_known_ones_and_from_a_long_list_the_closest() {
    let few = ["clip", "weight"];
    assert_eq!(
        describe_unknown_name("key", "wieght", &few),
        "unknown key 'wieght' (known: clip, weight)"
    );
    let many = [
        "alpha", "bravo", "charlie", "delta", "echo", "foxtrot", "golf", "hotel", "india",
        "juliet", "kilo", "lima", "mike",
    ];
    assert!(describe_unknown_name("key", "foxtrott", &many).ends_with("; did you mean 'foxtrot'?"));
    assert!(!describe_unknown_name("key", "zzzzzzzz", &many).contains("did you mean"));
}

#[test]
fn the_closest_name_is_the_one_that_is_meant() {
    let keys = ["ArrowUp", "KeyA", "KeyE", "KeyW", "LeftShift"];
    let closest = |name| find_closest_name(name, keys);
    assert_eq!(
        ["w", "E", "Shift", "keya"].map(closest),
        [Some("KeyW"), Some("KeyE"), Some("LeftShift"), Some("KeyA")]
    );
    assert_eq!(["zzzz", ""].map(closest), [None, None]);
}

#[test]
fn names_are_cut_without_breaking_letters_of_other_languages() {
    assert_eq!(
        (shorten("프라나", 9), shorten("프라나", 5)),
        ("프라나".to_owned(), "프 ...".to_owned())
    );
    assert!(
        "slot_1-b".chars().all(is_file_name_character)
            && !"A./ 가".chars().any(is_file_name_character)
    );
}

#[test]
fn an_optional_name_is_an_empty_text_in_files() {
    type Name = Option<StringId>;
    let read = |text: &str| Name::from_json(&Json::from(text), FieldFilter::All).unwrap();
    assert_eq!(read(""), None);
    assert_eq!(read("open"), StringId::named("open"));
    assert_eq!(Name::None.to_json(FieldFilter::All), Json::from(""));
    assert_eq!(Name::schema(), StringId::schema());
}

#[test]
fn the_file_name_is_the_last_part_of_a_path() {
    assert_eq!(file_name("game://models/robot/robot.glb"), "robot.glb");
    assert_eq!(file_name("robot.glb"), "robot.glb");
    assert_eq!(file_name("game://models/"), "");
}
