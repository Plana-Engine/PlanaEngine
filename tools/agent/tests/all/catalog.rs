//! What holds for every command.

use plana_agent::command::CommandKind;
use plana_agent::{EditSource, command::EditorCommand};
use plana_core::error::ErrorCode;
use plana_core::json::Json;
use serde_json::{Value, json};

use crate::yard::{POST, YARD, Yard, agent, to_value};

fn list(yard: &mut Yard) -> Vec<EditorCommand> {
    yard.commands_mut().list().to_vec()
}

#[test]
fn every_command_survives_a_call_without_parameters() {
    let mut yard = Yard::plain();
    let mut names: Vec<_> = list(&mut yard).iter().map(|command| command.name).collect();
    for &name in &names {
        assert!(!name.contains('.'), "{name}");
        if name != "engine_quit" && name != "scene_new" {
            // Many refuse; none may panic.
            _ = yard.invoke(name, &json!({}), &EditSource::Person);
        }
    }
    let count = names.len();
    names.sort_unstable();
    names.dedup();
    assert_eq!(names.len(), count, "two commands have one name");
}

#[test]
fn an_unknown_command_is_answered_with_the_ones_like_it() {
    let mut yard = Yard::plain();
    let mut unknown = |name| {
        let answer = yard
            .commands_mut()
            .invoke(name, &Json::object(), &EditSource::Person);
        let error = answer.unwrap_err();
        assert_eq!(error.code, ErrorCode::NotFound);
        error.message
    };
    let of_group = unknown("sim.advance");
    assert!(of_group.contains("known: sim_step, "), "{of_group}");
    assert!(!of_group.contains("scene_load"), "{of_group}");
    let of_none = unknown("subsystem_inspect");
    assert!(of_none.contains("world_query"), "{of_none}");
    assert!(of_none.contains("engine_state"), "{of_none}");

    let refused = yard.refusal("sim_step", json!([]));
    assert_eq!(refused, "sim_step params must be a JSON object");
}

#[test]
fn each_command_says_whether_it_reads_edits_or_drives() {
    let mut yard = Yard::with_mover();
    let mut edits = Vec::new();
    for command in list(&mut yard) {
        let tag = match command.kind {
            CommandKind::Query => "[query:",
            CommandKind::Edit => "[edit:",
            CommandKind::Control => "[control:",
        };
        assert!(command.description.contains(tag), "{}", command.name);
        if command.kind == CommandKind::Edit {
            edits.push(command.name);
        }
    }
    let known = [
        "entity_spawn",
        "prefab_spawn",
        "prefab_create",
        "prefab_unpack",
        "prefab_create_variant",
        "entity_patch",
        "entity_duplicate",
        "entity_paste",
        "entity_despawn",
        "scene_discard",
    ];
    edits.sort_unstable();
    let mut known = known.to_vec();
    known.sort_unstable();
    assert_eq!(edits, known);

    let line = json!({ "Origin": [0.0, 0.0, 0.0], "Length": 1.0 });
    for (name, params) in [
        ("world_query", json!({})),
        ("engine_state", json!({ "Part": "world" })),
        (
            "world_query",
            json!({ "IncludeResources": true, "Limit": 0 }),
        ),
        (
            "tuning_patch",
            json!({ "Domain": "spring_bone", "Patch": { "ReferenceRateHz": 28.0 } }),
        ),
        ("debug_draw", json!({ "Axes": line })),
        ("sim_step", json!({ "Frames": 5 })),
    ] {
        yard.run(name, params);
        assert!(!yard.has_edits(), "{name}");
    }
    yard.patch(POST, json!({ "Tag": { "Tag": "edited" } }));
    assert!(yard.has_edits());
}

#[test]
fn parameters_that_the_schema_does_not_have_are_refused() {
    let mut yard = Yard::plain();
    for command in list(&mut yard) {
        let schema = to_value(&command.input_schema);
        assert_eq!(schema["additionalProperties"], false, "{}", command.name);
    }
    for (name, params, told) in [
        (
            "world_query",
            json!({ "WithComponent": ["Transform"] }),
            &["'WithComponent'", "WithComponents"][..],
        ),
        (
            "sim_step",
            json!({ "Frames": 1, "Observe": { "Entity": true } }),
            &["Observe", "Entity"],
        ),
        ("sim_step", json!({ "Frames": "1" }), &["Frames"]),
        ("sim_set_speed", json!({ "Speed": 9.0 }), &["Speed"]),
        (
            "tuning_patch",
            json!({ "Domain": "render", "ExposureCompensationEv": 1.0 }),
            &["ExposureCompensationEv"],
        ),
        (
            "tuning_patch",
            json!({ "Domain": "render", "Patch": { "NoSuchField": 1.0 } }),
            &["NoSuchField"],
        ),
    ] {
        let refused = yard.refusal(name, params);
        for part in told {
            assert!(refused.contains(part), "{refused}");
        }
    }
    yard.run("world_query", json!({ "WithComponents": ["Transform"] }));
}

#[test]
fn edit_commands_name_the_components_that_may_be_set() {
    let mut yard = Yard::plain();
    for command in list(&mut yard) {
        if command.name == "entity_spawn" || command.name == "entity_patch" {
            let schema = to_value(&command.input_schema);
            let components = &schema["properties"]["Components"]["properties"];
            assert_eq!(components["PointLight"], json!({ "type": "object" }));
            assert_eq!(components["GlobalTransform"], Value::Null);
        }
    }
}

#[test]
fn the_engine_tells_who_ran_a_command_and_counts_them() {
    let mut yard = Yard::plain();
    let other = EditSource::agent("other");
    let turn = yard.commands_mut().begin_undo_group(&agent(), Vec::new());
    yard.run("entity_spawn", json!({ "Name": "ByPerson" }));
    yard.run_as(&other, "entity_spawn", json!({ "Name": "ByOther" }));
    yard.commands_mut().end_undo_group(&agent());
    assert!(!yard.commands().undo_stack().has_step_of(turn));

    let turn = yard.commands_mut().begin_undo_group(&agent(), Vec::new());
    yard.agent_runs("entity_spawn", json!({ "Name": "ByChat" }));
    yard.commands_mut().end_undo_group(&agent());
    assert!(yard.commands().undo_stack().has_step_of(turn));
    yard.agent_runs("edit_undo", json!({}));
    assert!(!yard.has_named("ByChat"));
    assert!(yard.has_named("ByPerson"));
    assert!(yard.has_named("ByOther"));

    // A command that does not exist did not run.
    yard.refusal_as(&other, "no_such_command", json!({}));
    let counts = to_value(&yard.commands().inspect());
    assert_eq!(counts["CommandsRun"], 4);
    assert_eq!(counts["CommandsFailed"], 0);
}

#[test]
fn the_same_commands_make_the_same_world() {
    let run = || {
        let mut yard = Yard::with_mover();
        let lamp = json!({
            "Name": "Lamp", "Uuid": "018f3a10-0000-4000-8000-0000000000d1",
            "Components": {
                "Transform": { "Position": [3.0, 0.0, 0.0] },
                "RigidBody": {
                    "GravityScale": 0.0, "InitialAngularVelocityRadPerSec": [0.0, 1.5, 0.0],
                },
                "Collider": { "Shape": "Sphere", "RadiusM": 0.25 },
            },
        });
        yard.agent_runs("entity_spawn", lamp);
        let walk = json!([{ "MoveAxis": [0.5, 1.0], "Repeat": 20 }]);
        yard.agent_runs("sim_step", json!({ "Frames": 20, "Inputs": walk }));
        let back = json!({ "RigidBody": { "InitialLinearVelocityMps": [0.0, 0.0, -3.0] } });
        yard.agent_runs(
            "entity_patch",
            json!({ "Uuid": "Mover", "Components": back }),
        );
        yard.agent_runs("sim_step", json!({ "Frames": 25 }));
        let turned = json!({ "Uuid": "Post", "LookAt": [1.0, 2.0, 3.0] });
        yard.agent_runs("entity_patch", turned);
        yard.agent_runs("sim_step", json!({ "Frames": 15 }));
        (
            yard.agent_runs("world_query", json!({})),
            yard.runtime().tick(),
        )
    };
    assert_eq!(run(), run());
}

#[test]
fn a_scene_path_leads_to_the_content_folders_only() {
    let mut yard = Yard::plain();
    yard.run(
        "scene_save",
        json!({ "Path": "game://scenes/copy.scene.json" }),
    );
    assert!(yard.file_of("game://scenes/copy.scene.json").exists());
    yard.run(
        "scene_load",
        json!({ "Path": "game://scenes/copy.scene.json" }),
    );

    let outside = yard.folder.path().join("outside.scene.json");
    let outside_text = outside.to_str().unwrap().to_owned();
    for path in [
        outside_text.as_str(),
        "game://scenes/../../outside.scene.json",
        r"C:\Windows\outside.scene.json",
        "//server/share/outside.scene.json",
        "file://outside.scene.json",
    ] {
        yard.refusal("scene_save", json!({ "Path": path }));
    }
    assert!(!outside.exists());
    std::fs::copy(yard.file_of(YARD), &outside).unwrap();
    yard.refusal("scene_load", json!({ "Path": outside_text }));
}
