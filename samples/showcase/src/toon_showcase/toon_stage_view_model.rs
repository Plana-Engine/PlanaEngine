//! The ViewModel of the toon stage: which light, view, mood and pose are chosen, what the buttons do, and the values that
//! are shown. The Model is `toon_stage`.

use plana_anim::components::SkinnedMesh;
use plana_anim::runtime::CharacterModels;
use plana_core::asset_path::MeshPath;
use plana_core::names::file_name;
use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, OpenScreenRequest, UiActions};
use plana_world::components::{Mesh, Transform};
use plana_world::entity::EntityId;
use plana_world::prefab::SpawnOptions;
use plana_world::query::{Query, With};
use plana_world::system::SystemStage;
use plana_world::world::Commands;
use plana_world::world::params::{Res, ResMut, Sender};
use plana_world::{Reflect, Resource, ViewModel};

use crate::choice_item::{ChoiceItem, choice_items};
use crate::toon_showcase::toon_stage::ToonStage;

/// Toon showcase: the chosen light, view, mood and pose, each by its place in the list
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct ToonChoice {
    #[field(transient, read_only)]
    pub light: u32,
    #[field(transient, read_only)]
    pub view: u32,
    #[field(transient, read_only)]
    pub mood: u32,
    #[field(transient, read_only)]
    pub pose: u32,
    /// Degrees the slider adds to the side of the light, -180 to 180
    #[field(transient, read_only)]
    pub light_turn: f32,
}

/// What the player does with the stage.
#[derive(Clone, Debug, UiActions)]
pub enum ToonStageAction {
    ChooseLight(UiRowPlace),
    ChooseView(UiRowPlace),
    ChooseMood(UiRowPlace),
    ChoosePose(UiRowPlace),
    ChooseCharacter(UiRowPlace),
    TurnLight(f32),
}

fn choose_toon_stage(
    actions: Actions<ToonStageAction>,
    stages: Query<&ToonStage>,
    mut choice: ResMut<ToonChoice>,
    mut screens: Sender<OpenScreenRequest>,
) {
    let Some(stage) = stages.first() else {
        return;
    };
    if !stage.placed {
        screens.send(OpenScreenRequest {
            path: stage.screen.clone(),
        });
    }
    let is_in = |row: UiRowPlace, count: usize| (row.item as usize) < count;
    for action in actions.iter() {
        match action {
            ToonStageAction::ChooseLight(row) if is_in(row, stage.lights.len()) => {
                choice.light = row.item;
                choice.light_turn = 0.0;
            }
            ToonStageAction::ChooseView(row) if is_in(row, stage.views.len()) => {
                choice.view = row.item;
            }
            ToonStageAction::ChooseMood(row) if is_in(row, stage.moods.len()) => {
                choice.mood = row.item;
            }
            ToonStageAction::ChoosePose(row) if is_in(row, stage.poses.len()) => {
                choice.pose = row.item;
            }
            ToonStageAction::TurnLight(turn) => choice.light_turn = turn,
            // `cast_toon_stage` puts the character on the stage.
            _ => {}
        }
    }
}

pub(super) fn cast_toon_stage(
    commands: Commands,
    actions: Actions<ToonStageAction>,
    models: Res<CharacterModels>,
    stages: Query<&ToonStage>,
    characters: Query<(EntityId, &Mesh, &Transform), With<SkinnedMesh>>,
) {
    let (Some(stage), Some((character, mesh, place))) = (stages.first(), characters.first()) else {
        return;
    };
    let on_stage = &mesh.mesh_asset_path;
    let asked = actions.iter().find_map(|action| match action {
        ToonStageAction::ChooseCharacter(row) => {
            let model = models.models.get(row.item as usize)?;
            (Some(&model.mesh) != on_stage.as_ref()).then(|| model.clone())
        }
        _ => None,
    });
    let Some(model) = asked else {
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
    commands.spawn_prefab(&stage.character, options);
}

/// Toon showcase: a character to pick
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct ToonCharacterItem {
    pub name: String,
    pub selected: bool,
}

/// Toon showcase: what the player can choose for the stage
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct ToonStageViewModel {
    /// -180 to 180
    pub light_turn: f32,
    pub lights: Vec<ChoiceItem>,
    pub views: Vec<ChoiceItem>,
    pub moods: Vec<ChoiceItem>,
    pub poses: Vec<ChoiceItem>,
    pub characters: Vec<ToonCharacterItem>,
}

/// "game://models/toon_2a7/toon_2a7.vrm" is shown as "toon_2a7".
fn model_name(mesh: &MeshPath) -> &str {
    let file = file_name(mesh.as_str());
    file.rsplit_once('.').map_or(file, |(name, _)| name)
}

fn toon_stage_view_model(
    stages: Query<&ToonStage>,
    choice: Res<ToonChoice>,
    models: Res<CharacterModels>,
    characters: Query<&Mesh, With<SkinnedMesh>>,
) -> ToonStageViewModel {
    let Some(stage) = stages.first() else {
        return ToonStageViewModel::default();
    };
    let lights = stage
        .lights
        .iter()
        .map(|light| format!("toon_light.{}", light.name));
    let views = stage
        .views
        .iter()
        .map(|view| format!("toon_view.{}", view.name));
    let moods = stage
        .moods
        .iter()
        .map(|mood| format!("toon_mood.{}", mood.name));
    let poses = stage
        .poses
        .iter()
        .map(|pose| format!("toon_pose.{}", pose.name));
    let on_stage = characters.first();
    let on_stage = on_stage.and_then(|mesh| mesh.mesh_asset_path.as_ref());
    let characters = models.models.iter().map(|model| ToonCharacterItem {
        name: model_name(&model.mesh).into(),
        selected: Some(&model.mesh) == on_stage,
    });
    ToonStageViewModel {
        light_turn: choice.light_turn,
        lights: choice_items(lights, choice.light),
        views: choice_items(views, choice.view),
        moods: choice_items(moods, choice.mood),
        poses: choice_items(poses, choice.pose),
        characters: characters.collect(),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.resource::<ToonChoice>();
    types.ui_actions::<ToonStageAction>();
    types.view_model(toon_stage_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, choose_toon_stage);
    systems
        .add(SystemStage::Gameplay, cast_toon_stage)
        .after(choose_toon_stage);
}
