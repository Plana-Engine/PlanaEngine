//! The tests of `plana_particles` as one program, which links faster than one for each file.

mod effect;
mod files;
mod patch;
mod simulation;

use plana_core::json::Json;

fn json(text: &str) -> Json {
    Json::parse(text.as_bytes()).unwrap_or_else(|error| panic!("{}: {text}", error.message))
}

/// One emitter "burst" with those members, as JSON text, over the usual ones.
fn one_emitter(members: &str) -> Json {
    let given = json(members);
    let mut emitter = json(r#"{"Name": "burst", "Render": {"Type": "Sprite"}}"#);
    for (key, value) in given.members() {
        emitter.set(key, value.clone());
    }
    let mut effect = json(r#"{"SchemaVersion": 1}"#);
    effect.set("Emitters", vec![emitter]);
    effect
}
