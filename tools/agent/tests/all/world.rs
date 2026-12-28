//! Reading the world, sending requests and drawing debug lines.

use plana_physics::components::CollisionMessage;
use plana_world::components::ParticleBurstRequest;
use serde_json::json;

use crate::yard::{MOVER, Yard, count};

#[test]
fn a_query_answers_only_what_was_asked() {
    let mut yard = Yard::with_mover();
    let query = json!({ "Name": "Mover", "ShowComponents": ["Transform"] });
    let answer = yard.run("world_query", query);
    assert_eq!(count(&answer["Entities"]), 1);
    let components = &answer["Entities"][0]["Components"];
    assert_eq!(count(components), 1);
    assert!(components["Transform"]["Position"].is_array());
    assert!(answer.get("Schemas").is_none());

    let state = yard.run("engine_state", json!({}));
    assert!(state["Rewind"]["LengthSec"].is_number());
    assert!(state.get("Systems").is_none());

    let values = json!({ "IncludeResources": true, "Schemas": ["SequencePlayer"], "Limit": 0 });
    let values = yard.run("world_query", values);
    assert!(values["Resources"]["spring_bone"].is_object());
    assert!(values["Schemas"]["SequencePlayer"].is_object());
}

#[test]
fn a_query_refuses_unknown_types_in_every_list() {
    let mut yard = Yard::plain();
    for list in ["WithComponents", "WithoutComponents", "ShowComponents"] {
        let refused = yard.refusal("world_query", json!({ list: ["NoSuchComponent"] }));
        assert_eq!(
            refused,
            format!("{list}: unknown component type 'NoSuchComponent'")
        );
    }
    let refused = yard.refusal("world_query", json!({ "Schemas": ["NoSuchType"] }));
    assert!(refused.contains("NoSuchType"), "{refused}");
}

#[test]
fn entities_are_found_by_tag() {
    let mut yard = Yard::plain();
    let tagged = json!({ "Name": "Crate", "Components": { "Tag": { "Tag": "crate" } } });
    yard.run("entity_spawn", tagged);
    for (tag, found) in [("crate", 1), ("other", 0)] {
        let query = json!({ "Tag": tag, "ShowComponents": [] });
        let answer = yard.run("world_query", query);
        assert_eq!(count(&answer["Entities"]), found);
        if found == 1 {
            assert_eq!(answer["Entities"][0]["Tag"], "crate");
        }
    }
}

#[test]
fn a_request_is_sent_by_the_name_of_its_type() {
    let mut yard = Yard::with_mover();
    let burst = json!({ "Type": "ParticleBurstRequest", "Fields": { "Effect": MOVER } });
    assert_eq!(yard.run("world_send_request", burst)["Sent"], true);
    let mover = yard.entity(MOVER);
    let world = &mut yard.runtime_mut().world;
    let sent = world.take_requests::<ParticleBurstRequest>();
    assert_eq!(sent.len(), 1);
    assert_eq!(world.entities().resolve(&sent[0].effect), Some(mover));

    let refused = yard.refusal("world_send_request", json!({ "Type": "Jump" }));
    assert!(refused.contains("AnimationMontageRequest"), "{refused}");
    let wrong_field = json!({ "Type": "ParticleBurstRequest", "Fields": { "Entity": MOVER } });
    yard.refusal("world_send_request", wrong_field);
    let world = &mut yard.runtime_mut().world;
    assert!(world.take_requests::<ParticleBurstRequest>().is_empty());

    let schemas = json!({ "Schemas": ["AnimationMontageRequest"] });
    let answer = yard.run("world_query", schemas);
    assert!(answer["Schemas"]["AnimationMontageRequest"].is_object());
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
    let read = yard.run("world_read_messages", json!({ "Type": "CollisionMessage" }));
    let messages = read["Messages"].as_array().unwrap();
    assert!(messages.iter().any(|message| {
        message["EntityA"]["Uuid"] == MOVER && message["RelativeSpeedMps"] == 3.0
    }));

    let refused = yard.refusal("world_read_messages", json!({ "Type": "Hit" }));
    assert!(refused.contains("AnimationNotifyMessage"), "{refused}");
    let schemas = json!({ "Schemas": ["CollisionMessage"] });
    let answer = yard.run("world_query", schemas);
    assert!(answer["Schemas"]["CollisionMessage"].is_object());
}

#[test]
fn debug_shapes_are_drawn_when_they_are_whole() {
    let mut yard = Yard::plain();
    let start = [0.0, 0.0, 0.0];
    let refused = yard.refusal("debug_draw", json!({ "Line": { "Start": start } }));
    assert!(refused.contains("Line"), "{refused}");
    assert!(
        refused.contains("missing required field 'End'"),
        "{refused}"
    );
    let endless = json!({ "Box": { "Color": [1.0, 1.0, 1.0, 1.0e300] } });
    let refused = yard.refusal("debug_draw", endless);
    assert!(refused.contains("Color: expected finite"), "{refused}");
    let refused = yard.refusal("debug_draw", json!({ "Sphere": { "Length": 2.0 } }));
    assert!(refused.contains("Length"), "{refused}");

    let line = json!({ "Start": start, "End": [1.0, 2.0, 3.0], "Color": [1.0, 0.0, 0.0, 1.0] });
    yard.run("debug_draw", json!({ "Line": line }));
    let cube = json!({ "Center": [1.0, 0.0, 0.0], "HalfExtents": [0.2, 0.2, 0.2] });
    yard.run("debug_draw", json!({ "Box": cube }));
    yard.run("debug_draw", json!({ "Box": {} }));
}
