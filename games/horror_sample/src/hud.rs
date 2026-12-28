//! What the player sees on screen. Each game state has one screen, which the engine opens and closes with the state;
//! the bindings of the HUD (content/ui/hud.ui.json) show the fields of `HorrorHud`. Every text is a key of the string
//! table.

use plana_core::asset_path::UiScreenPath;
use plana_core::math::WorldPosition;
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::interaction::{InteractionAvailability, InteractorRuntime};
use plana_gameplay::player::Players;
use plana_physics::components::Collider;
use plana_world::components::GlobalTransform;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::world::params::ResMut;
use plana_world::{Reflect, Resource};

use crate::flow::HorrorState;
use crate::keys::KeyRing;
use crate::memos::{Memo, MemoLog, memo_text_key};

/// Horror sample HUD: the focused object's prompt, the memo looked at and the keys carried, as string-table keys the
/// screens bind
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct HorrorHud {
    /// False when nothing is focused or a memo shows
    #[field(transient, read_only)]
    pub prompt_shown: bool,
    #[field(transient, read_only)]
    pub prompt_disabled: bool,
    #[field(transient, read_only)]
    pub prompt: String,
    #[field(transient, read_only)]
    pub prompt_position: WorldPosition,
    /// While the player keeps looking at a memo they read
    #[field(transient, read_only)]
    pub memo_shown: bool,
    #[field(transient, read_only)]
    pub memo_text: String,
    #[field(transient, read_only)]
    pub keys: Vec<String>,
}

/// The key of the key's name in the string table.
pub fn key_text_key(key: StringId) -> String {
    format!("item.{key}")
}

fn update_hud(
    entities: &Entities,
    players: Players,
    characters: Query<(&InteractorRuntime, Option<&KeyRing>, Option<&MemoLog>)>,
    memos: Query<&Memo>,
    places: Query<(&GlobalTransform, Option<&Collider>)>,
    mut hud: ResMut<HorrorHud>,
) {
    *hud = HorrorHud::default();
    let character = players
        .iter()
        .find_map(|(_, player)| players.controlled_by(player));
    let Some((focus, ring, log)) = character.and_then(|character| characters.get(character)) else {
        return;
    };
    if let Some(ring) = ring {
        hud.keys = ring.keys.iter().map(|&key| key_text_key(key)).collect();
    }
    let Some(focused) = entities.resolve(&focus.focused) else {
        return;
    };

    if let (Some(memo), Some(log)) = (memos.get(focused), log)
        && log.read.contains(&memo.memo)
    {
        hud.memo_shown = true;
        hud.memo_text = memo_text_key(memo.memo);
        return;
    }

    if let Some(option) = focus.selected() {
        hud.prompt_disabled = option.availability == InteractionAvailability::Disabled;
        hud.prompt = if hud.prompt_disabled {
            option.disabled_reason.clone()
        } else {
            option.prompt.clone()
        };
    }
    hud.prompt_shown = !hud.prompt.is_empty();
    if let Some((place, collider)) = places.get(focused) {
        // The middle of the collider: a door's leaf, not its hinge.
        hud.prompt_position = collider.map_or(place.position, |collider| {
            place.transform_point3(collider.local_offset_m)
        });
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.resource::<HorrorHud>();
    for (state, screen) in [
        (HorrorState::Title, "title"),
        (HorrorState::Playing, "hud"),
        (HorrorState::Caught, "caught"),
        (HorrorState::Escaped, "escaped"),
    ] {
        let screen = UiScreenPath::from_text(format!("game://ui/{screen}.ui.json"));
        types.screen(state, screen);
    }
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, update_hud)
        .only_in(HorrorState::Playing);
}
