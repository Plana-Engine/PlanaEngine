//! What the saves of older versions said in another way.

use plana_core::json::Json;
use plana_core::json_object;

/// 1 -> 2: `KinematicMoverRuntime` held each pose in two fields and had `HasRest` and `Moving`.
pub(super) fn group_mover_poses(root: &mut Json) {
    for_each_components(root, |components| {
        if let Some(mover) = components.get_mut("KinematicMoverRuntime") {
            *mover = group_poses(mover);
        }
    });
}

/// 2 -> 3: `CharacterMovement` was called `CharacterController`.
pub(super) fn rename_character_controller(root: &mut Json) {
    for_each_components(root, |components| {
        if let Some(fields) = components.get("CharacterController").cloned() {
            components.remove("CharacterController");
            components.set("CharacterMovement", fields);
        }
    });
}

fn for_each_components(root: &mut Json, mut change: impl FnMut(&mut Json)) {
    if let Some(Json::Array(entities)) = root.get_mut("Entities") {
        entities
            .iter_mut()
            .filter_map(|entity| entity.get_mut("Components"))
            .for_each(&mut change);
    }
}

fn group_poses(old: &Json) -> Json {
    let is_set = |key: &str| old[key].as_bool() == Some(true);
    let pose = |name: &str| {
        json_object! {
            "Position": old[&format!("{name}Position")].clone(),
            "Rotation": old[&format!("{name}Rotation")].clone(),
        }
    };
    let stand =
        is_set("HasRest").then(|| json_object! { "Rest": pose("Rest"), "Left": pose("Left") });
    let under_way = is_set("Moving").then(|| {
        json_object! {
            "From": pose("From"),
            "To": pose("To"),
            "ProgressFraction": old["MoveProgressFraction"].clone(),
        }
    });
    json_object! { "Stand": stand, "UnderWay": under_way }
}
