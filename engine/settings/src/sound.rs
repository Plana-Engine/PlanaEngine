use plana_world::components::RuntimeKey;
use plana_world::world::Request;
use plana_world::{NamedEnum, Reflect, Resource};

/// Whether sounds are placed all around the head, for headphones, or between the left and right speaker.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum HeadphoneSound {
    /// On when the computer says that its sound goes to headphones. It often calls headphones speakers.
    #[default]
    Automatic,
    On,
    Off,
}

/// The player's sound settings, volumes 0 silent to 1 as authored (save://settings.json); change them with
/// SoundSettingsRequest
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(key = RuntimeKey)]
pub struct SoundSettings {
    /// Everything
    #[field(default = 1.0, range(0.0, 1.0), transient, read_only)]
    pub master_volume: f32,
    /// Music
    #[field(default = 1.0, range(0.0, 1.0), transient, read_only)]
    pub music_volume: f32,
    /// Sound effects
    #[field(default = 1.0, range(0.0, 1.0), transient, read_only)]
    pub effects_volume: f32,
    /// Sounds of places
    #[field(default = 1.0, range(0.0, 1.0), transient, read_only)]
    pub ambience_volume: f32,
    /// Menu sounds
    #[field(default = 1.0, range(0.0, 1.0), transient, read_only)]
    pub ui_volume: f32,
    /// On places sounds all around the head, Off between the left and right speaker; Automatic does what fits the
    /// sound device
    #[field(transient, read_only)]
    pub headphones: HeadphoneSound,
}

/// Sets the player's sound settings it names, volumes 0 silent to 1 as authored, and keeps the others; the runtime
/// keeps them in save://settings.json
#[derive(Clone, Debug, Reflect)]
pub struct SoundSettingsRequest {
    /// Everything
    #[field(range(0.0, 1.0))]
    pub master_volume: Option<f32>,
    /// Music
    #[field(range(0.0, 1.0))]
    pub music_volume: Option<f32>,
    /// Sound effects
    #[field(range(0.0, 1.0))]
    pub effects_volume: Option<f32>,
    /// Sounds of places
    #[field(range(0.0, 1.0))]
    pub ambience_volume: Option<f32>,
    /// Menu sounds
    #[field(range(0.0, 1.0))]
    pub ui_volume: Option<f32>,
    /// On places sounds all around the head, Off between the left and right speaker; Automatic does what fits the
    /// sound device
    pub headphones: Option<HeadphoneSound>,
}
impl Request for SoundSettingsRequest {}
