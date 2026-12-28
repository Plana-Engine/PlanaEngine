//! Links between entities, which agents write and read by name.

use serde_json::{Value, json};

use crate::yard::{Yard, count};

fn focus_on(target: &Value) -> Value {
    json!({ "Transform": {}, "Camera": {}, "DepthOfField": { "focus_target": target } })
}
fn focus_of(lens: &Value) -> &Value {
    &lens["components"]["DepthOfField"]["focus_target"]
}
fn spawn(yard: &mut Yard, name: &str) -> String {
    let params = json!({ "name": name, "components": { "Transform": {} } });
    yard.make("entity_spawn", params)
}
fn spawn_lens(yard: &mut Yard, target: &Value) -> Value {
    let params = json!({ "name": "Lens", "components": focus_on(target) });
    yard.run("entity_spawn", params)
}
fn read_lens(yard: &mut Yard) -> Value {
    yard.run("world_query", json!({ "name": "Lens" }))["entities"][0].clone()
}

#[test]
fn a_link_is_set_by_name_and_shows_uuid_and_name() {
    let mut yard = Yard::plain();
    let heroine = spawn(&mut yard, "Heroine");
    let shown = json!({ "uuid": heroine, "name": "Heroine" });

    let lens = spawn_lens(&mut yard, &json!("Heroine"));
    assert_eq!(*focus_of(&lens), shown);
    assert_eq!(*focus_of(&read_lens(&mut yard)), shown);

    let uuid = lens["uuid"].as_str().unwrap();
    for (target, answered) in [
        (Value::Null, &Value::Null),
        (json!(heroine), &shown),
        (Value::Null, &Value::Null),
        (shown.clone(), &shown),
    ] {
        let lens = yard.patch(uuid, focus_on(&target));
        assert_eq!(focus_of(&lens), answered);
    }

    yard.run("entity_patch", json!({ "uuid": heroine, "name": "Star" }));
    assert_eq!(focus_of(&read_lens(&mut yard))["name"], "Star");

    let gone = yard.run("entity_despawn", json!({ "uuid": heroine }));
    let broken = json!([{ "uuid": uuid, "name": "Lens", "field": "DepthOfField.focus_target" }]);
    assert_eq!(gone["broken_links"], broken);
    let missing = json!({ "uuid": heroine, "missing": true });
    assert_eq!(*focus_of(&read_lens(&mut yard)), missing);
}

#[test]
fn a_despawn_names_only_the_links_that_it_breaks() {
    let mut yard = Yard::plain();
    let stage = spawn(&mut yard, "Stage");
    let hero = json!({ "name": "Hero", "components": {
        "Transform": {}, "ChildOf": { "parent": "Stage" },
    } });
    let hero = yard.make("entity_spawn", hero);
    let lens = spawn_lens(&mut yard, &json!("Hero"));
    let show = json!({ "name": "Show", "components": {
        "Transform": {}, "SequencePlayer": { "bindings": { "Performer": "Hero", "Set": "Lens" } },
    } });
    let show = yard.make("entity_spawn", show);

    // The child goes with its parent, so its link to it is not a broken one.
    let gone = yard.run("entity_despawn", json!({ "uuid": stage }));
    assert_eq!(gone["despawned_uuids"], json!([stage, hero]));
    let broken = json!([
        { "uuid": lens["uuid"], "name": "Lens", "field": "DepthOfField.focus_target" },
        { "uuid": show, "name": "Show", "field": "SequencePlayer.bindings.Performer" },
    ]);
    assert_eq!(gone["broken_links"], broken);

    let gone = yard.run("entity_despawn", json!({ "uuid": show }));
    assert!(gone.get("broken_links").is_none(), "{gone}");
}

#[test]
fn a_name_that_is_not_the_name_of_one_entity_is_refused_and_changes_nothing() {
    let mut yard = Yard::plain();
    let first = spawn(&mut yard, "Guard");
    let second = spawn(&mut yard, "Guard");
    let lens = spawn_lens(&mut yard, &Value::Null);
    yard.run("entity_spawn", json!({ "name": "" }));
    let mut refusal = |target| {
        let components = focus_on(&target);
        let params = json!({ "uuid": lens["uuid"], "name": "Changed", "components": components });
        yard.refusal("entity_patch", params)
    };
    let shared = refusal(json!("Guard"));
    for part in [
        "DepthOfField.focus_target: 2 entities are named 'Guard'",
        &first,
        &second,
    ] {
        assert!(shared.contains(part), "{shared}");
    }
    let nobody = refusal(json!("Nobody"));
    let told = "DepthOfField.focus_target: 'Nobody' is neither a uuid nor";
    assert!(nobody.contains(told), "{nobody}");
    let nameless = refusal(json!(""));
    assert!(nameless.contains("'' is neither a uuid nor"), "{nameless}");
    let number = refusal(json!(3));
    let told = "DepthOfField.focus_target: expected an entity";
    assert!(number.contains(told), "{number}");
    let changed = yard.run("world_query", json!({ "name": "Changed" }));
    assert_eq!(count(&changed["entities"]), 0);

    let by_uuid = spawn_lens(&mut yard, &json!(second));
    let shown = json!({ "uuid": second, "name": "Guard" });
    assert_eq!(*focus_of(&by_uuid), shown);
}

#[test]
fn maps_of_links_and_requests_name_their_entities() {
    let mut yard = Yard::plain();
    let hero = spawn(&mut yard, "Hero");
    let show = json!({ "name": "Show", "components": {
        "Transform": {}, "SequencePlayer": { "bindings": { "Performer": "Hero" } },
    } });
    let show = yard.run("entity_spawn", show);
    let performer = &show["components"]["SequencePlayer"]["bindings"]["Performer"];
    assert_eq!(*performer, json!({ "uuid": hero, "name": "Hero" }));

    let teleport = |target| json!({ "type": "TeleportRequest", "fields": { "target": target } });
    let sent = yard.run("world_send_request", teleport("Hero"));
    assert_eq!(sent["sent"], true);
    let refused = yard.refusal("world_send_request", teleport("Nobody"));
    assert!(refused.contains("target: 'Nobody' is neither"), "{refused}");
}
