use plana_world::components::{RENDER_EXTRACT_WRITE, RUNTIME_WRITE};
use plana_world::player_settings::{
    GraphicsSettings, GraphicsSettingsRequest, SoundSettings, SoundSettingsRequest,
};
use plana_world::scheduler::Scheduler;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::world::World;
use plana_world::world::params::{ResMut, Taker};

pub fn register_player_settings(world: &mut World) {
    world.set_resource(GraphicsSettings::default());
    world.set_resource(SoundSettings::default());
    world.register_request::<GraphicsSettingsRequest>();
    world.register_request::<SoundSettingsRequest>();
}

fn take_graphics_settings(
    mut settings: ResMut<GraphicsSettings>,
    mut requests: Taker<GraphicsSettingsRequest>,
) {
    if let Some(request) = requests.take_last() {
        settings.quality = request.quality;
    }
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

/// A player changes the settings in the pause menu, so both run while the game is paused.
pub fn add_player_settings_systems(systems: &mut Scheduler) {
    systems
        .add_with(
            &RENDER_EXTRACT_WRITE,
            SystemStage::StateTransition,
            take_graphics_settings,
        )
        .in_pause(WhilePaused::RunsInAnyPause);
    systems
        .add_with(
            &RUNTIME_WRITE,
            SystemStage::StateTransition,
            take_sound_settings,
        )
        .in_pause(WhilePaused::RunsInAnyPause);
}
