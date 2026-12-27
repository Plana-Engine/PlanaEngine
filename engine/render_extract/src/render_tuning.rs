use plana_render::settings::{
    AdvancedSettings, AntiAliasingMode, GiSettings, PostProcessSettings, ScreenReflectionQuality,
    ScreenReflectionSettings, ToneCurveSettings, ToneMapOperator, VisualizationMode,
};
use plana_world::player_settings::GraphicsQuality;
use plana_world::{Reflect, Resource};

/// Engine-wide render settings: tone mapping, anti-aliasing, auto exposure, culling, mesh LOD, local shadow budget,
/// screen-space reflections, realtime probe GI and the viewport debug view.
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(tuning = "render")]
pub struct RenderTuning {
    /// HDR tone mapping operator (Aces, Agx, AgxPunchy, Neutral, Gt, Gt7, TonyMcMapface)
    pub tone_mapper: ToneMapOperator,
    /// Post-process anti-aliasing mode (None, Fxaa, Taa)
    pub anti_aliasing: AntiAliasingMode,
    /// How far Taa moves toward the current frame where particles cover a pixel (higher = less ghosting, more
    /// flicker)
    #[field(default = 0.75, range(0.0, 1.0), advanced)]
    pub taa_reactive_current_weight: f32,
    /// Enable GPU luminance histogram auto-exposure
    #[field(default = true)]
    pub auto_exposure_enabled: bool,
    /// Temporal auto-exposure adaptation rate
    #[field(default = 3.0, at_least = 0.1)]
    pub exposure_adaptation_per_sec: f32,
    /// Enable GPU compute frustum culling before indirect draw
    #[field(default = true, advanced)]
    pub gpu_culling_enabled: bool,
    /// Skip main view objects hidden behind nearer geometry (two-phase depth pyramid test; needs GPU culling and
    /// adds a depth prepass)
    #[field(default = true, advanced)]
    pub occlusion_culling_enabled: bool,
    /// Trace the sun's shadows so that their edges widen with the distance to what casts them (needs Taa and a GPU
    /// with ray tracing; otherwise, and on Toon surfaces, the cascaded shadow map is used)
    #[field(default = true)]
    pub ray_traced_shadows: bool,
    /// Sun cascaded shadow map size in texels per cascade (512..8192)
    #[field(default = 2048, range(512, 8192))]
    pub sun_shadow_map_resolution: u32,
    /// Where the sun shadow cascades split the view distance: 0 = evenly, 1 = logarithmically (sharper near the
    /// camera, coarser far away)
    #[field(default = 0.65, range(0.0, 1.0), advanced)]
    pub sun_shadow_cascade_split_blend: f32,
    /// Most CastShadows spot or point lights that get shadow atlas tiles per frame (0..8)
    #[field(default = 8, range(0, 8))]
    pub local_shadow_max_lights: u32,
    /// Square local light shadow atlas size in texels (512..8192)
    #[field(default = 4096, range(512, 8192), advanced)]
    pub local_shadow_atlas_resolution: u32,
    /// Decals drawn per frame, the nearest to the camera first (0..4096)
    #[field(default = 256, range(0, 4096), advanced)]
    pub max_decals: u32,
    /// A mesh is simplified while it strays less than a pixel divided by this (> 1 keeps finer LODs further out)
    #[field(default = 1.0, range(0.1, 10.0))]
    pub mesh_lod_distance_scale: f32,
    /// Force mesh LOD level [0..3], or -1 for automatic distance selection
    #[field(default = -1, advanced)]
    pub force_mesh_lod: i32,
    /// Most samples along a material texture seen at a grazing angle (1 = trilinear only)
    #[field(default = 8, range(1, 16))]
    pub texture_max_anisotropy: u32,
    /// Reflection probe capture size in texels per cube face; mirror-like reflections keep half of it. A change
    /// captures every probe again
    #[field(default = 128, range(32, 1024))]
    pub reflection_probe_resolution: u32,
    /// What the viewport shows. Lit: final image. CsmCascades: lit, tinted per sun shadow cascade. LightingOnly:
    /// lighting on gray surfaces without normal maps; DetailLighting: the same with normal maps. Raw data modes (no
    /// exposure, bloom, depth of field, fog or color grading): Unlit (base color + emissive); BaseColor;
    /// WorldNormal; OrmMaterial (r=AO, g=roughness, b=metallic); Roughness; Metallic; ShadingModel (gray Lit PBR,
    /// orange Toon, cyan Unlit); ScreenOcclusion (r=AO, g=contact shadow); ToonRamp (Toon ramp coordinate after
    /// face SDF and shadows, black = not Toon); ToonShadow (black = cast shadow, red = bangs shadow); ToonFaceSdf
    /// (gray = face SDF light, blue = spherical fallback without an SDF texture); ToonTones (which toon color
    /// covers what: yellow highlight, orange base, blue first shade, dark purple second shade); PartRole (peach
    /// Face, coral Skin, purple Hair, cyan Eye, yellow Brow, green Cloth, blue Metal, gray None, near-black not
    /// Toon); Wireframe (triangle edges over dark surfaces); MeshLod (white LOD0, green LOD1, yellow LOD2, red
    /// LOD3); SceneDepth (view distance, log scale: white near, black at 1 km); MotionVectors (screen motion since
    /// last frame, hue = direction); LightComplexity (local lights in the pixel's cluster: black 0, blue 1, green
    /// 2-3, yellow 4-7, red 8+); ScreenReflections (screen-space reflection color times its confidence, black =
    /// probes / IBL only)
    #[field(view_option)]
    pub visualization_mode: VisualizationMode,
    #[field(flatten)]
    pub screen_reflection: ScreenReflectionSettings,
    #[field(flatten)]
    pub gi: GiSettings,
    #[field(flatten)]
    pub advanced: AdvancedSettings,
    #[field(flatten)]
    pub tone_curve: ToneCurveSettings,
}

impl RenderTuning {
    pub fn apply_to(&self, settings: &mut PostProcessSettings) {
        settings.tone_mapper = self.tone_mapper;
        settings.anti_aliasing = self.anti_aliasing;
        settings.taa_reactive_current_weight = self.taa_reactive_current_weight;
        settings.auto_exposure_enabled = self.auto_exposure_enabled;
        settings.exposure_adaptation_per_sec = self.exposure_adaptation_per_sec;
        settings.gpu_culling_enabled = self.gpu_culling_enabled;
        settings.occlusion_culling_enabled = self.occlusion_culling_enabled;
        settings.ray_traced_shadows = self.ray_traced_shadows;
        settings.texture_max_anisotropy = self.texture_max_anisotropy;
        settings.reflection_probe_resolution = self.reflection_probe_resolution;
        settings.screen_reflections = self.screen_reflection;
        settings.gi = self.gi;
        settings.advanced = self.advanced;
        settings.tone_curve = self.tone_curve;
        settings.visualization_mode = self.visualization_mode;
    }

    /// The developer's values with the costly ones lowered to what the player's quality allows.
    #[must_use]
    pub fn at_quality(&self, quality: GraphicsQuality) -> Self {
        let caps = match quality {
            GraphicsQuality::Low => &LOW_CAPS,
            GraphicsQuality::Medium => &MEDIUM_CAPS,
            GraphicsQuality::High => return self.clone(),
        };
        let mut capped = self.clone();
        capped.ray_traced_shadows &= caps.ray_traced_shadows;
        lower(
            &mut capped.sun_shadow_map_resolution,
            caps.sun_shadow_map_resolution,
        );
        lower(
            &mut capped.local_shadow_max_lights,
            caps.local_shadow_max_lights,
        );
        lower(
            &mut capped.local_shadow_atlas_resolution,
            caps.local_shadow_atlas_resolution,
        );
        lower(
            &mut capped.mesh_lod_distance_scale,
            caps.mesh_lod_distance_scale,
        );
        lower(
            &mut capped.screen_reflection.quality,
            caps.screen_reflection_quality,
        );
        lower(&mut capped.gi.probes_per_frame, caps.gi_probes_per_frame);
        capped
    }
}

fn lower<T: PartialOrd>(value: &mut T, cap: T) {
    if cap < *value {
        *value = cap;
    }
}

struct QualityCaps {
    ray_traced_shadows: bool,
    sun_shadow_map_resolution: u32,
    local_shadow_max_lights: u32,
    local_shadow_atlas_resolution: u32,
    mesh_lod_distance_scale: f32,
    screen_reflection_quality: ScreenReflectionQuality,
    gi_probes_per_frame: u32,
}

const LOW_CAPS: QualityCaps = QualityCaps {
    ray_traced_shadows: false,
    sun_shadow_map_resolution: 1024,
    local_shadow_max_lights: 2,
    local_shadow_atlas_resolution: 1024,
    mesh_lod_distance_scale: 0.5,
    screen_reflection_quality: ScreenReflectionQuality::Off,
    gi_probes_per_frame: 512,
};

const MEDIUM_CAPS: QualityCaps = QualityCaps {
    ray_traced_shadows: true,
    sun_shadow_map_resolution: 2048,
    local_shadow_max_lights: 4,
    local_shadow_atlas_resolution: 2048,
    mesh_lod_distance_scale: 0.75,
    screen_reflection_quality: ScreenReflectionQuality::Low,
    gi_probes_per_frame: 1024,
};
