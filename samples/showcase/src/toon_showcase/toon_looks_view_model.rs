//! The ViewModel of the toon level: which light, view, mood, pose and character are chosen, what the buttons do, and the values that
//! are shown. The Model is `toon_looks`.

use plana_anim::components::SkinnedMesh;
use plana_anim::runtime::CharacterModels;
use plana_core::angle::Degrees;
use plana_core::asset_path::MeshPath;
use plana_core::names::file_name;
use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_world::components::Mesh;
use plana_world::query::{Query, With};
use plana_world::system::SystemStage;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Reflect, Resource, ViewModel};

use crate::choice_item::{ChoiceItem, choice_items};
use crate::toon_showcase::toon_looks::ToonLooks;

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
    /// Of the slider, added to the side of the light
    #[field(transient, read_only)]
    pub light_turn: Degrees,
    /// `None` for the one that stands in the scene
    #[field(transient, read_only)]
    pub character: Option<MeshPath>,
}

/// What the player does with the looks.
#[derive(Clone, Debug, UiActions)]
pub enum ToonLooksAction {
    ChooseLight(UiRowPlace),
    ChooseView(UiRowPlace),
    ChooseMood(UiRowPlace),
    ChoosePose(UiRowPlace),
    ChooseCharacter(UiRowPlace),
    /// In degrees
    TurnLight(f32),
}

fn choose_toon_looks(
    actions: Actions<ToonLooksAction>,
    levels: Query<&ToonLooks>,
    models: Res<CharacterModels>,
    mut choice: ResMut<ToonChoice>,
) {
    let Some(looks) = levels.first() else {
        return;
    };
    let is_in = |row: UiRowPlace, count: usize| (row.item as usize) < count;
    for action in actions.iter() {
        match action {
            ToonLooksAction::ChooseLight(row) if is_in(row, looks.lights.len()) => {
                choice.light = row.item;
                choice.light_turn = Degrees(0.0);
            }
            ToonLooksAction::ChooseView(row) if is_in(row, looks.views.len()) => {
                choice.view = row.item;
            }
            ToonLooksAction::ChooseMood(row) if is_in(row, looks.moods.len()) => {
                choice.mood = row.item;
            }
            ToonLooksAction::ChoosePose(row) if is_in(row, looks.poses.len()) => {
                choice.pose = row.item;
            }
            ToonLooksAction::TurnLight(turn) => choice.light_turn = Degrees(turn),
            ToonLooksAction::ChooseCharacter(row) if is_in(row, models.models.len()) => {
                choice.character = Some(models.models[row.item as usize].mesh.clone());
            }
            _ => {}
        }
    }
}

/// Toon showcase: a character to pick
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct ToonCharacterItem {
    pub name: String,
    pub selected: bool,
}

/// Toon showcase: what the player can choose, and what is chosen
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct ToonLooksViewModel {
    /// -180 to 180
    pub light_turn: Degrees,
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

fn toon_looks_view_model(
    levels: Query<&ToonLooks>,
    choice: Res<ToonChoice>,
    models: Res<CharacterModels>,
    characters: Query<&Mesh, With<SkinnedMesh>>,
) -> ToonLooksViewModel {
    let Some(looks) = levels.first() else {
        return ToonLooksViewModel::default();
    };
    let lights = looks
        .lights
        .iter()
        .map(|light| format!("toon_light.{}", light.name));
    let views = looks
        .views
        .iter()
        .map(|view| format!("toon_view.{}", view.name));
    let moods = looks
        .moods
        .iter()
        .map(|mood| format!("toon_mood.{}", mood.name));
    let poses = looks
        .poses
        .iter()
        .map(|pose| format!("toon_pose.{}", pose.name));
    let on_stage = characters.first();
    let on_stage = on_stage.and_then(|mesh| mesh.mesh_asset_path.as_ref());
    let characters = models.models.iter().map(|model| ToonCharacterItem {
        name: model_name(&model.mesh).into(),
        selected: Some(&model.mesh) == on_stage,
    });
    ToonLooksViewModel {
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
    types.ui_actions::<ToonLooksAction>();
    types.view_model(toon_looks_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, choose_toon_looks);
}
