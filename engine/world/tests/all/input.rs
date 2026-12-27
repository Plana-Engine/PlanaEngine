use std::path::PathBuf;

use plana_core::reflect::FieldFilter;
use plana_platform::file_system::{Access, FileSystem};
use plana_platform::input_actions::InputBindingsParams;
use plana_platform::input_prompts::InputPromptParams;
use plana_world::tuning_file::{load_tuning_file, tuning_file_json};
use plana_world::world::{TuningOwner, World};

#[test]
fn the_bindings_file_of_a_game_replaces_the_defaults_and_is_written_the_same() {
    let games = PathBuf::from(concat!(env!("CARGO_MANIFEST_DIR"), "/../../games"));
    for game in [
        "first_person_sample",
        "horror_sample",
        "showcase",
        "template_3d",
        "third_person_sample",
    ] {
        let mut files = FileSystem::default();
        files.mount_folder(
            "game",
            &games.join(game).join("content"),
            0,
            Access::ReadOnly,
        );
        let mut world = World::new(1);
        world.register_tuning::<InputBindingsParams>(TuningOwner::Game);
        world.register_tuning::<InputPromptParams>(TuningOwner::Game);
        let path = "game://tuning/input_bindings.json";
        load_tuning_file(&mut world, "input_bindings", &files, path).unwrap();
        let defaults = InputBindingsParams::default();
        let bindings = world.resource::<InputBindingsParams>().unwrap();
        assert_ne!(bindings.contexts, defaults.contexts, "{game}");

        let before = world.tuning_to_json("input_bindings", FieldFilter::InFile);
        let written = tuning_file_json(&world, "input_bindings");
        world
            .replace_tuning("input_bindings", written.get("Values"))
            .unwrap();
        assert_eq!(
            world.tuning_to_json("input_bindings", FieldFilter::InFile),
            before,
            "{game}"
        );
    }
}
