//! Links between entities, which agents write and read by name.

use serde_json::{Value, json};

use crate::yard::{Yard, count};

fn focus_on(target: &Value) -> Value {
    json!({ "Transform": {}, "Camera": {}, "DepthOfField": { "FocusTarget": target } })
}
fn focus_of(lens: &Value) -> &Value {
    &lens["Components"]["DepthOfField"]["FocusTarget"]
}
fn spawn(yard: &mut Yard, name: &str) -> String {
    let params = json!({ "Name": name, "Components": { "Transform": {} } });
    yard.make("entity_spawn", params)
}
fn spawn_lens(yard: &mut Yard, target: &Value) -> Value {
    let params = json!({ "Name": "Lens", "Components": focus_on(target) });
    yard.run("entity_spawn", params)
}
fn read_lens(yard: &mut Yard) -> Value {
    yard.run("world_query", json!({ "Name": "Lens" }))["Entities"][0].clone()
}

#[test]
fn a_link_is_set_by_name_and_shows_uuid_and_name() {
    let mut yard = Yard::plain();
    let heroine = spawn(&mut yard, "Heroine");
    let shown = json!({ "Uuid": heroine, "Name": "Heroine" });

    let lens = spawn_lens(&mut yard, &json!("Heroine"));
    assert_eq!(*focus_of(&lens), shown);
    assert_eq!(*focus_of(&read_lens(&mut yard)), shown);

    let uuid = lens["Uuid"].as_str().unwrap();
    for (target, answered) in [
        (Value::Null, &Value::Null),
        (json!(heroine), &shown),
        (Value::Null, &Value::Null),
        (shown.clone(), &shown),
    ] {
        let lens = yard.patch(uuid, focus_on(&target));
        assert_eq!(focus_of(&lens), answered);
    }

    yard.run("entity_patch", json!({ "Uuid": heroine, "Name": "Star" }));
    assert_eq!(focus_of(&read_lens(&mut yard))["Name"], "Star");

    yard.run("entity_despawn", json!({ "Uuid": heroine }));
    let missing = json!({ "Uuid": heroine, "Missing": true });
    assert_eq!(*focus_of(&read_lens(&mut yard)), missing);
}

#[test]
fn a_name_that_is_not_the_name_of_one_entity_is_refused_and_changes_nothing() {
    let mut yard = Yard::plain();
    let first = spawn(&mut yard, "Guard");
    let second = spawn(&mut yard, "Guard");
    let lens = spawn_lens(&mut yard, &Value::Null);
    yard.run("entity_spawn", json!({ "Name": "" }));
    let mut refusal = |target| {
        let components = focus_on(&target);
        let params = json!({ "Uuid": lens["Uuid"], "Name": "Changed", "Components": components });
        yard.refusal("entity_patch", params)
    };
    let shared = refusal(json!("Guard"));
    for part in [
        "DepthOfField.FocusTarget: 2 entities are named 'Guard'",
        &first,
        &second,
    ] {
        assert!(shared.contains(part), "{shared}");
    }
    let nobody = refusal(json!("Nobody"));
    let told = "DepthOfField.FocusTarget: 'Nobody' is neither a uuid nor";
    assert!(nobody.contains(told), "{nobody}");
    let nameless = refusal(json!(""));
    assert!(nameless.contains("'' is neither a uuid nor"), "{nameless}");
    let number = refusal(json!(3));
    let told = "DepthOfField.FocusTarget: expected an entity";
    assert!(number.contains(told), "{number}");
    let changed = yard.run("world_query", json!({ "Name": "Changed" }));
    assert_eq!(count(&changed["Entities"]), 0);

    let by_uuid = spawn_lens(&mut yard, &json!(second));
    let shown = json!({ "Uuid": second, "Name": "Guard" });
    assert_eq!(*focus_of(&by_uuid), shown);
}

#[test]
fn maps_of_links_and_requests_name_their_entities() {
    let mut yard = Yard::plain();
    let hero = spawn(&mut yard, "Hero");
    let show = json!({ "Name": "Show", "Components": {
        "Transform": {}, "SequencePlayer": { "Bindings": { "Performer": "Hero" } },
    } });
    let show = yard.run("entity_spawn", show);
    let performer = &show["Components"]["SequencePlayer"]["Bindings"]["Performer"];
    assert_eq!(*performer, json!({ "Uuid": hero, "Name": "Hero" }));

    let teleport = |target| json!({ "Type": "TeleportRequest", "Fields": { "Target": target } });
    let sent = yard.run("world_send_request", teleport("Hero"));
    assert_eq!(sent["Sent"], true);
    let refused = yard.refusal("world_send_request", teleport("Nobody"));
    assert!(refused.contains("Target: 'Nobody' is neither"), "{refused}");
}
