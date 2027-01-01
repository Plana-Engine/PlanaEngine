//! Reading the world, sending requests and drawing debug lines.

use plana_physics::components::CollisionMessage;
use plana_world::components::ParticleBurstRequest;
use serde_json::json;

use crate::yard::{MOVER, Yard, count};

#[test]
fn a_query_answers_only_what_was_asked() {
    let mut yard = Yard::with_mover();
    let query = json!({ "name": "Mover", "show_components": ["Transform"] });
    let answer = yard.run("world_query", query);
    assert_eq!(count(&answer["entities"]), 1);
    let components = &answer["entities"][0]["components"];
    assert_eq!(count(components), 1);
    assert!(components["Transform"]["position"].is_array());
    assert!(answer.get("schemas").is_none());

    let state = yard.run("engine_state", json!({}));
    assert!(state["rewind"]["length_sec"].is_number());
    assert!(state.get("systems").is_none());

    let values = json!({ "include_resources": true, "schemas": ["SequencePlayer"], "limit": 0 });
    let values = yard.run("world_query", values);
    assert!(values["resources"]["spring_bone"].is_object());
    assert!(values["schemas"]["SequencePlayer"].is_object());
}

#[test]
fn a_schema_query_lists_entities_only_when_asked() {
    let mut yard = Yard::with_mover();
    let answer = yard.run("world_query", json!({"schemas":["Transform"]}));
    assert!(answer["schemas"]["Transform"].is_object());
    assert_eq!(count(&answer["entities"]), 0);
    assert_eq!(
        answer,
        yard.run("world_query", json!({"schemas":["Transform"],"limit":0}))
    );
    for both in [
        json!({"schemas":["Transform"],"name":"Mover"}),
        json!({"schemas":["Transform"],"limit":1}),
        json!({"schemas":["Transform"],"show_components":["Transform"]}),
    ] {
        let answer = yard.run("world_query", both);
        assert!(answer["schemas"]["Transform"].is_object());
        assert_ne!(count(&answer["entities"]), 0);
    }
}

#[test]
fn a_query_refuses_unknown_types_in_every_list() {
    let mut yard = Yard::plain();
    for list in ["with_components", "without_components", "show_components"] {
        let refused = yard.refusal("world_query", json!({ list: ["NoSuchComponent"] }));
        assert_eq!(
            refused,
            format!("{list}: unknown component type 'NoSuchComponent'")
        );
    }
    let refused = yard.refusal("world_query", json!({ "schemas": ["NoSuchType"] }));
    assert!(refused.contains("NoSuchType"), "{refused}");
}

#[test]
fn entities_are_found_by_tag() {
    let mut yard = Yard::plain();
    let tagged = json!({ "name": "Crate", "components": { "Tag": { "tag": "crate" } } });
    yard.run("entity_spawn", tagged);
    for (tag, found) in [("crate", 1), ("other", 0)] {
        let query = json!({ "tag": tag, "show_components": [] });
        let answer = yard.run("world_query", query);
        assert_eq!(count(&answer["entities"]), found);
        if found == 1 {
            assert_eq!(answer["entities"][0]["tag"], "crate");
        }
    }
}

#[test]
fn a_request_is_sent_by_the_name_of_its_type() {
    let mut yard = Yard::with_mover();
    let burst = json!({ "type": "ParticleBurstRequest", "fields": { "effect": MOVER } });
    assert_eq!(yard.run("world_send_request", burst)["sent"], true);
    let mover = yard.entity(MOVER);
    let world = &mut yard.runtime_mut().world;
    let sent = world.take_requests::<ParticleBurstRequest>();
    assert_eq!(sent.len(), 1);
    assert_eq!(world.entities().resolve(&sent[0].effect), Some(mover));

    let refused = yard.refusal("world_send_request", json!({ "type": "Jump" }));
    assert!(refused.contains("AnimationMontageRequest"), "{refused}");
    let wrong_field = json!({ "type": "ParticleBurstRequest", "fields": { "entity": MOVER } });
    yard.refusal("world_send_request", wrong_field);
    let world = &mut yard.runtime_mut().world;
    assert!(world.take_requests::<ParticleBurstRequest>().is_empty());

    let schemas = json!({ "schemas": ["AnimationMontageRequest"] });
    let answer = yard.run("world_query", schemas);
    assert!(answer["schemas"]["AnimationMontageRequest"].is_object());
}

#[test]
fn the_messages_of_the_last_tick_can_be_read() {
    let mut yard = Yard::with_mover();
    yard.step(1);
    let mover = yard.entity(MOVER);
    let world = &mut yard.runtime_mut().world;
    let entity_a = world.entities().make_ref(mover);
    world.write_message(CollisionMessage {
        entity_a,
        relative_speed_mps: 3.0,
        ..CollisionMessage::default()
    });
    let read = yard.run("world_read_messages", json!({ "type": "CollisionMessage" }));
    let messages = read["messages"].as_array().unwrap();
    assert!(messages.iter().any(|message| {
        message["entity_a"]["uuid"] == MOVER && message["relative_speed_mps"] == 3.0
    }));

    let refused = yard.refusal("world_read_messages", json!({ "type": "Hit" }));
    assert!(refused.contains("AnimationNotifyMessage"), "{refused}");
    let schemas = json!({ "schemas": ["CollisionMessage"] });
    let answer = yard.run("world_query", schemas);
    assert!(answer["schemas"]["CollisionMessage"].is_object());
}

#[test]
fn debug_shapes_are_drawn_when_they_are_whole() {
    let mut yard = Yard::plain();
    let start = [0.0, 0.0, 0.0];
    let refused = yard.refusal("debug_draw", json!({ "line": { "start": start } }));
    assert!(refused.contains("line"), "{refused}");
    assert!(
        refused.contains("missing required field 'end'"),
        "{refused}"
    );
    let endless = json!({ "box": { "color": [1.0, 1.0, 1.0, 1.0e300] } });
    let refused = yard.refusal("debug_draw", endless);
    assert!(refused.contains("color: expected finite"), "{refused}");
    let refused = yard.refusal("debug_draw", json!({ "sphere": { "length": 2.0 } }));
    assert!(refused.contains("length"), "{refused}");

    let line = json!({ "start": start, "end": [1.0, 2.0, 3.0], "color": [1.0, 0.0, 0.0, 1.0] });
    yard.run("debug_draw", json!({ "line": line }));
    let cube = json!({ "center": [1.0, 0.0, 0.0], "half_extents": [0.2, 0.2, 0.2] });
    yard.run("debug_draw", json!({ "box": cube }));
    yard.run("debug_draw", json!({ "box": {} }));
}
