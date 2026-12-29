use plana_core::error::Result;
use plana_core::string_id::StringId;
use plana_gameplay::ui::{UiActionMessage, add_ui_action_name};
use plana_world::components::RUNTIME_WRITE;
use plana_world::input::actions::InputBindingsParams;
use plana_world::input::player_keys::{ControlSettings, ControlSettingsRequest};
use plana_world::player_settings::{SoundSettings, SoundSettingsRequest};
use plana_world::scheduler::Scheduler;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::world::World;
use plana_world::world::params::{Messages, Res, ResMut, Taker};

/// The engine's own UI action: every key is the game's again.
const RESET_CONTROLS_ACTION: &str = "controls.reset";

/// After the types of `plana_gameplay`.
pub fn register_player_settings(world: &mut World) -> Result<()> {
    world.set_resource(SoundSettings::default());
    world.register_request::<SoundSettingsRequest>();
    world.set_resource(ControlSettings::default());
    world.register_request::<ControlSettingsRequest>();
    add_ui_action_name(world, RESET_CONTROLS_ACTION)
}

fn take_sound_settings(
    mut settings: ResMut<SoundSettings>,
    mut requests: Taker<SoundSettingsRequest>,
) {
    fn set<T>(setting: &mut T, asked: Option<T>) {
        if let Some(asked) = asked {
            *setting = asked;
        }
    }
    for request in requests.take() {
        set(&mut settings.master_volume, request.master_volume);
        set(&mut settings.music_volume, request.music_volume);
        set(&mut settings.effects_volume, request.effects_volume);
        set(&mut settings.ambience_volume, request.ambience_volume);
        set(&mut settings.ui_volume, request.ui_volume);
        set(&mut settings.headphones, request.headphones);
    }
}

fn take_control_settings(
    game: Res<InputBindingsParams>,
    mut settings: ResMut<ControlSettings>,
    mut requests: Taker<ControlSettingsRequest>,
    actions: Messages<UiActionMessage>,
) {
    for request in requests.take() {
        settings.choose(&game, &request);
    }
    let reset = StringId::new(RESET_CONTROLS_ACTION);
    if actions.iter().any(|message| message.action == reset) {
        settings.chosen.clear();
    }
}

/// A player changes the settings in the pause menu, so this runs while the game is paused.
pub fn add_player_settings_systems(systems: &mut Scheduler) {
    systems
        .add_with(
            &RUNTIME_WRITE,
            SystemStage::StateTransition,
            take_sound_settings,
        )
        .in_pause(WhilePaused::RunsInAnyPause);
    systems
        .add_with(
            &RUNTIME_WRITE,
            SystemStage::StateTransition,
            take_control_settings,
        )
        .in_pause(WhilePaused::RunsInAnyPause);
}
