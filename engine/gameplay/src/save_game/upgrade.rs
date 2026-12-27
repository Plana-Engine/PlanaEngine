//! What the saves of older versions said in another way.

use plana_core::json::Json;
use plana_core::json_object;

/// 1 -> 2: `KinematicMoverRuntime` held each pose in two fields and had `HasRest` and `Moving`.
pub(super) fn group_mover_poses(root: &mut Json) {
    let Some(entities) = root.find_mut("Entities") else {
        return;
    };
    for index in 0..entities.elements().len() {
        let mover = entities
            .at_mut(index)
            .find_mut("Components")
            .and_then(|components| components.find_mut("KinematicMoverRuntime"));
        if let Some(mover) = mover {
            *mover = group_poses(mover);
        }
    }
}

fn group_poses(old: &Json) -> Json {
    let is_set = |key: &str| old.get(key).as_bool() == Some(true);
    let pose = |name: &str| {
        json_object! {
            "Position": old.get(&format!("{name}Position")).clone(),
            "Rotation": old.get(&format!("{name}Rotation")).clone(),
        }
    };
    let stand =
        is_set("HasRest").then(|| json_object! { "Rest": pose("Rest"), "Left": pose("Left") });
    let under_way = is_set("Moving").then(|| {
        json_object! {
            "From": pose("From"),
            "To": pose("To"),
            "ProgressFraction": old.get("MoveProgressFraction").clone(),
        }
    });
    json_object! { "Stand": stand, "UnderWay": under_way }
}
