use plana_world::components::RenderExtractKey;
use plana_world::world::Request;
use plana_world::{NamedEnum, Reflect, Resource};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum GraphicsQuality {
    Low,
    Medium,
    #[default]
    High,
}

/// The player's graphics quality (save://settings.json); change it with GraphicsSettingsRequest
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(key = RenderExtractKey)]
pub struct GraphicsSettings {
    /// Low and Medium cap the costly render tuning values; High keeps them
    #[field(transient, read_only)]
    pub quality: GraphicsQuality,
}

/// Sets the player's graphics quality; the runtime keeps it in save://settings.json
#[derive(Clone, Debug, Reflect)]
pub struct GraphicsSettingsRequest {
    /// Low, Medium or High
    pub quality: GraphicsQuality,
}
impl Request for GraphicsSettingsRequest {}
