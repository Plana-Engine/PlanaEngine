use plana_core::names::{
    describe_unknown_name, find_closest_name, is_file_name_character, shorten,
};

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
        ["W", "E", "Shift", "keya"].map(closest),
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
