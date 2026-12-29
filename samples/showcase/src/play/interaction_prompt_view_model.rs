//! What the HUD shows of the thing that the player can use.

use plana_core::math::WorldPosition;
use plana_gameplay::game::GameTypes;
use plana_gameplay::interaction::{InteractionAvailability, InteractorRuntime};
use plana_gameplay::player::Players;
use plana_physics::components::Collider;
use plana_world::components::GlobalTransform;
use plana_world::query::Query;
use plana_world::world::Entities;
use plana_world::{Reflect, ViewModel};

use crate::interaction_showcase::memos::MemoInHand;
use crate::play::hud::find_character;

/// Showcase: what the character can do with the object in focus
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct InteractionPromptViewModel {
    /// False when nothing is focused or a memo shows
    pub shown: bool,
    pub disabled: bool,
    pub text: String,
    pub position: WorldPosition,
}

fn interaction_prompt_view_model(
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
    types.view_model(interaction_prompt_view_model);
}
