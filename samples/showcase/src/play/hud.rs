//! What the player sees on screen. Each game state has one screen, which the engine opens and closes with the state;
//! the bindings of the HUD (content/ui/play/hud.ui.json) show ViewModels of the things of the game,
//! such as `KeyRingViewModel`. Every text is a key of the string table.

use plana_core::asset_path::UiScreenPath;
use plana_core::math::WorldPosition;
use plana_gameplay::game::GameTypes;
use plana_gameplay::interaction::{InteractionAvailability, InteractorRuntime};
use plana_gameplay::player::Players;
use plana_physics::components::Collider;
use plana_world::components::GlobalTransform;

use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::Entities;
use plana_world::{Reflect, ViewModel};

use crate::interaction_showcase::memos::MemoInHand;
use crate::play::PlayState;

/// Showcase: what the character can do with the object in focus
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct InteractionPromptViewModel {
    /// False when nothing is focused or a memo shows
    pub shown: bool,
    pub disabled: bool,
    pub text: String,
    pub position: WorldPosition,
}

pub fn find_character(players: &Players) -> Option<EntityId> {
    let mut all = players.iter();
    all.find_map(|(_, player)| players.controlled_by(player))
}

fn view_interaction_prompt(
    entities: &Entities,
    players: Players,
    characters: Query<&InteractorRuntime>,
    memo: MemoInHand,
    places: Query<(&GlobalTransform, Option<&Collider>)>,
) -> InteractionPromptViewModel {
    let focus = find_character(&players).and_then(|character| characters.get(character));
    let option = focus.and_then(InteractorRuntime::selected);
    let (Some(focus), Some(option), None) = (focus, option, memo.find()) else {
        return InteractionPromptViewModel::default();
    };
    let disabled = option.availability == InteractionAvailability::Disabled;
    let text = if disabled {
        option.disabled_reason.clone()
    } else {
        option.prompt.clone()
    };
    let place = entities.resolve(&focus.focused);
    let place = place.and_then(|focused| places.get(focused));
    // The middle of the collider: a door's leaf, not its hinge.
    let position = place.map(|(place, collider)| {
        collider.map_or(place.position, |collider| {
            place.transform_point3(collider.local_offset_m)
        })
    });
    InteractionPromptViewModel {
        shown: !text.is_empty(),
        disabled,
        text,
        position: position.unwrap_or_default(),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.view_model(view_interaction_prompt);
    for (state, screen) in [(PlayState::Playing, "hud"), (PlayState::Caught, "caught")] {
        let screen = UiScreenPath::from_text(format!("game://ui/play/{screen}.ui.json"));
        types.screen(state, screen);
    }
}
