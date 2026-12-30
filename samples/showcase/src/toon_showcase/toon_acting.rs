//! The character of the toon level: the chosen one stands there, in the chosen mood and pose.

use plana_anim::components::{AnimationGraphPlayer, Expression, SkinnedMesh, SpringBone};
use plana_anim::runtime::CharacterModels;
use plana_core::math::{FloatExt, smoothing_blend};
use plana_gameplay::game::GameSystems;
use plana_world::components::{Mesh, Transform};
use plana_world::entity::EntityId;
use plana_world::prefab::SpawnOptions;
use plana_world::query::{Query, With};
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::Commands;
use plana_world::world::params::Res;

use crate::toon_showcase::toon_looks::ToonLooks;
use crate::toon_showcase::toon_looks_view_model::ToonChoice;
use crate::toon_showcase::toon_stage::film_toon_stage;

pub(super) fn cast_toon_character(
    commands: Commands,
    choice: Res<ToonChoice>,
    models: Res<CharacterModels>,
    levels: Query<&ToonLooks>,
    characters: Query<(EntityId, &Mesh, &Transform), With<SkinnedMesh>>,
) {
    let (Some(looks), Some((character, mesh, place))) = (levels.first(), characters.first()) else {
        return;
    };
    let mut models = models.models.iter();
    let chosen = models.find(|model| Some(&model.mesh) == choice.character.as_ref());
    let Some(model) = chosen
        .filter(|model| Some(&model.mesh) != mesh.mesh_asset_path.as_ref())
        .cloned()
    else {
        return;
    };
    commands.despawn(character);
    let options = SpawnOptions::at(place.position)
        .with_rotation(place.rotation)
        .edit_root::<Mesh>(move |mesh| mesh.mesh_asset_path = Some(model.mesh))
        .edit_root::<SkinnedMesh>(move |skin| {
            skin.skeleton_asset_path = Some(model.skeleton);
            skin.avatar_asset_path = Some(model.avatar);
        });
    commands.spawn_prefab(&looks.character, options);
}

fn express_toon_character(
    choice: Res<ToonChoice>,
    time: Res<FixedTime>,
    levels: Query<&ToonLooks>,
    mut characters: Query<(
        &mut Expression,
        &mut AnimationGraphPlayer,
        Option<&mut SpringBone>,
    )>,
) {
    let (Some(looks), Some((face, player, springs))) = (levels.first(), characters.first_mut())
    else {
        return;
    };
    let mood = looks.moods.get(choice.mood as usize);
    let pose = looks.poses.get(choice.pose as usize);
    let (Some(mood), Some(pose)) = (mood, pose) else {
        return;
    };
    let blend = smoothing_blend(looks.follow_per_sec, time.delta_sec);
    let follow = |value: &mut f32, goal| *value = (*value).lerp(goal, blend);
    player.custom_state_name = Some(pose.name);
    if let Some(springs) = springs {
        follow(&mut springs.headwind_strength, pose.headwind_strength);
    }
    follow(&mut face.pupil_scale, mood.pupil_scale);
    follow(
        &mut face.eye_catchlight_strength,
        mood.eye_catchlight_strength,
    );
    follow(&mut face.eye_tremble_strength, mood.eye_tremble_strength);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, cast_toon_character);
    systems
        .add(SystemStage::Gameplay, express_toon_character)
        .after(film_toon_stage);
}
