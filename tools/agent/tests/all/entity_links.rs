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

    let gone = yard.run("entity_despawn", json!({ "Uuid": heroine }));
    let broken = json!([{ "Uuid": uuid, "Name": "Lens", "Field": "DepthOfField.FocusTarget" }]);
    assert_eq!(gone["BrokenLinks"], broken);
    let missing = json!({ "Uuid": heroine, "Missing": true });
    assert_eq!(*focus_of(&read_lens(&mut yard)), missing);
}

#[test]
fn a_despawn_names_only_the_links_that_it_breaks() {
    let mut yard = Yard::plain();
    let stage = spawn(&mut yard, "Stage");
    let hero = json!({ "Name": "Hero", "Components": {
        "Transform": {}, "ChildOf": { "Parent": "Stage" },
    } });
    let hero = yard.make("entity_spawn", hero);
    let lens = spawn_lens(&mut yard, &json!("Hero"));
    let show = json!({ "Name": "Show", "Components": {
        "Transform": {}, "SequencePlayer": { "Bindings": { "Performer": "Hero", "Set": "Lens" } },
    } });
    let show = yard.make("entity_spawn", show);

    // The child goes with its parent, so its link to it is not a broken one.
    let gone = yard.run("entity_despawn", json!({ "Uuid": stage }));
    assert_eq!(gone["DespawnedUuids"], json!([stage, hero]));
    let broken = json!([
        { "Uuid": lens["Uuid"], "Name": "Lens", "Field": "DepthOfField.FocusTarget" },
        { "Uuid": show, "Name": "Show", "Field": "SequencePlayer.Bindings.Performer" },
    ]);
    assert_eq!(gone["BrokenLinks"], broken);

    let gone = yard.run("entity_despawn", json!({ "Uuid": show }));
    assert!(gone.get("BrokenLinks").is_none(), "{gone}");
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
