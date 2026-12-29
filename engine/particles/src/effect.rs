//! What an effect file holds: one struct for each of its objects, with the file's names. The comments are what the
//! Editor and agents read about them.

use plana_core::angle::Degrees;
use plana_core::asset_path::{MaterialPath, MeshPath, TexturePath};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_library::{JsonDocument, JsonLibrary};
use plana_core::math::{Vec2, Vec3, Vec4};
use plana_core::particle_playback::ParticlePlayback;
use plana_core::{NamedEnum, Reflect, bail};

use crate::parse::parse_effect;
use crate::values::{OverLife, Range};

pub const SCHEMA_VERSION: u32 = 1;
pub const EMITTER_MAX_PARTICLES: u32 = 65536;
pub const MESH_EMITTER_MAX_PARTICLES: u32 = 4096;
pub const FLIPBOOK_MAX_SIDE: u32 = 16;
pub const MAX_REFRACTION_STRENGTH: f32 = 0.2;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum BlendMode {
    Additive,
    #[default]
    AlphaBlend,
    Distortion,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum Facing {
    #[default]
    Camera,
    Effect,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum Lighting {
    #[default]
    Unlit,
    Lit,
}

/// When particles appear and how many
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct Spawn {
    /// Seconds after the effect starts, or after a burst request, before this emitter spawns
    #[field(at_least = 0.0)]
    pub delay_sec: f32,
    /// Particles spawned each second while the effect emits
    #[field(at_least = 0.0)]
    pub rate_per_sec: f32,
    /// Particles spawned at once when an effect with an end starts, and at each burst interval
    pub burst_count: u32,
    /// Seconds between repeated bursts; 0 does not repeat
    #[field(at_least = 0.0)]
    pub burst_interval_sec: f32,
    /// How long an effect that plays once keeps emitting
    #[field(at_least = 0.0)]
    pub duration_sec: f32,
}

impl Spawn {
    pub fn spawns_over_time(&self) -> bool {
        self.rate_per_sec > 0.0 || self.burst_interval_sec > 0.0
    }
    fn has_no_end(&self) -> bool {
        self.spawns_over_time() && self.duration_sec <= 0.0
    }
}

// The modules of "Init"

/// How long each particle lives
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct Lifetime {
    /// Seconds a particle lives
    #[field(default = Range::constant(1.0), required)]
    pub sec: Range<f32>,
}

/// Starts particles inside a sphere instead of at one point
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct SpawnSphere {
    /// Particles start anywhere inside this sphere, in meters
    #[field(required)]
    pub radius_m: f32,
}

/// Starts particles on a ring around the effect's forward
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct SpawnRing {
    /// Outer radius in meters
    #[field(required, at_least = 0.0)]
    pub radius_m: f32,
    /// How far inward from the radius particles may start; the radius itself fills a disc
    #[field(at_least = 0.0)]
    pub width_m: f32,
}

/// Throws particles out in a cone, such as sparks or a fountain
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct ConeVelocity {
    /// How far from the effect's forward a particle may start; 180 is every way
    #[field(required, range(0.0, 180.0))]
    pub half_angle_deg: Degrees,
    /// No particle starts closer to forward than this; near half_angle_deg it makes a flat ring
    #[field(range(0.0, 180.0))]
    pub inner_half_angle_deg: Degrees,
    /// Starting speed in meters per second
    #[field(default = Range::constant(0.0), required)]
    pub speed_mps: Range<f32>,
}

/// How big each particle starts
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct Size {
    /// Starting size in meters
    #[field(default = Range::constant(0.1), required)]
    pub m: Range<f32>,
}

/// The color each particle starts with
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct Color {
    /// Starting linear RGBA color
    #[field(default = Range::constant(Vec4::splat(1.0)), required, linear_color)]
    pub color: Range<Vec4>,
}

/// Starts particles turned, and keeps them turning
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct Rotation {
    /// Starting turn in degrees
    #[field(default = Range::constant(0.0), required)]
    pub angle_deg: Range<f32>,
    /// Turning speed in degrees per second
    #[field(default = Range::constant(0.0), required)]
    pub speed_deg_per_sec: Range<f32>,
}

// The modules of "Update"

/// Pushes particles steadily one way, such as gravity, wind or rising smoke
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct Acceleration {
    /// World acceleration in m/s^2; gravity is [0, -9.81, 0]
    #[field(required)]
    pub mps2: Vec3,
}

/// Slows particles down, as air does
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct Drag {
    /// How fast the speed dies away: each second leaves exp(-this) of it (1 leaves 37 %)
    #[field(required, at_least = 0.0)]
    pub per_sec: f32,
}

/// Swirls particles like moving air does; add Drag to hold it
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct Turbulence {
    /// How hard the air pushes, in m/s^2
    #[field(required, at_least = 0.0)]
    pub strength_mps2: f32,
    /// Size of a swirl in meters
    #[field(default = 0.5, required, at_least = 0.01)]
    pub scale_m: f32,
}

/// Draws particles to the effect's position, turning around its forward; add Drag to keep them from flying past
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct Vortex {
    /// How hard the effect's position pulls, in m/s^2; negative pushes away
    #[field(required)]
    pub pull_mps2: f32,
    /// How hard particles are turned around the effect's forward, in m/s^2
    pub swirl_mps2: f32,
    /// Particles this close to the effect's position end
    #[field(at_least = 0.0)]
    pub end_radius_m: f32,
}

/// Grows or shrinks particles as they age
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct SizeOverLife {
    /// Multiplies the starting size
    #[field(required)]
    pub scale: OverLife<f32>,
}

/// Changes color as particles age, such as a fade out
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct ColorOverLife {
    /// Multiplies the starting linear RGBA color
    #[field(required, linear_color)]
    pub color: OverLife<Vec4>,
}

/// Bounces particles off what the camera sees
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct DepthCollision {
    #[field(default = 0.3, required, range(0.0, 1.0))]
    pub bounce: f32,
    #[field(default = 0.2, required, range(0.0, 1.0))]
    pub friction: f32,
    /// Share of the lifetime a hit takes away
    #[field(required, range(0.0, 1.0))]
    pub lifetime_loss: f32,
    /// How deep behind a surface still counts as a hit, in meters
    #[field(default = 0.5, required, at_least = 0.001)]
    pub surface_thickness_m: f32,
}

/// Eats the sprite away along a noise texture; with SixWayLight it tears the thin edges first
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct Dissolve {
    #[field(required)]
    pub texture: TexturePath,
    /// 0 is whole, 1 is gone
    #[field(required)]
    pub amount: OverLife<f32>,
    /// Glowing edge; not drawn with SixWayLight
    #[field(range(0.0, 1.0))]
    pub edge_width: f32,
    #[field(default = Vec3::splat(1.0), linear_color)]
    pub edge_color: Vec3,
    #[field(at_least = 0.0)]
    pub edge_nits: f32,
    /// Lay the texture exactly over the sprite, so it can draw a pattern in order; off shifts it per particle
    pub aligned: bool,
}

// The kinds of "Render", and the objects inside it

/// Plays the texture as a grid of frames
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct Flipbook {
    #[field(default = 1, required, range(1.0, FLIPBOOK_MAX_SIDE))]
    pub columns: u32,
    #[field(default = 1, required, range(1.0, FLIPBOOK_MAX_SIDE))]
    pub rows: u32,
    /// 0 plays every frame once over the particle's life
    #[field(at_least = 0.0)]
    pub frames_per_sec: f32,
    pub random_start_frame: bool,
    /// Leaves out this many frames at the start of the grid
    pub skip_frames: u32,
    /// Same grid of frames; linear red and green say how far right and down the picture moves by the next frame, 0 to
    /// 1 for -0.1 to 0.1 of a frame, so frames flow into each other instead of fading
    pub motion_texture: Option<TexturePath>,
}

/// Lights the sprite as a volume, for smoke and clouds: two textures baked with light from six sides take the place of
/// "Texture" and "Lighting"
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct SixWayLight {
    /// Red, green, blue: light from the right, from above, from the viewer; alpha: opacity, which the particle's alpha
    /// lowers by thinning the smoke
    #[field(required)]
    pub positive_texture: TexturePath,
    /// Red, green, blue: light from the left, from below, from behind
    #[field(required)]
    pub negative_texture: TexturePath,
    /// How much the emitter's particles shade each other; 0 is not at all
    #[field(default = 1.0, at_least = 0.0)]
    pub self_shadow_scale: f32,
    /// The particles also shade the smoke of the effect's other emitters
    pub shades_effect: bool,
}

/// Stands the sprite on its particle like a flame: its foot stays there, it points where the particle moves (up at
/// rest) and turns to the camera around that direction only
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct Standing {
    /// Height as a multiple of the size, which is the width
    #[field(required, at_least = 0.01)]
    pub height_ratio: f32,
}

/// Warps the texture with a noise texture
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct UvDistortion {
    #[field(required)]
    pub texture: TexturePath,
    #[field(required, range(0.0, 1.0))]
    pub strength: f32,
    pub scroll: Vec2,
}

/// Draws each particle as a flat picture that faces the camera, such as smoke, fire or sparks
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct Sprite {
    pub blend_mode: BlendMode,
    pub lighting: Lighting,
    /// Light the particle gives off, in nits
    #[field(at_least = 0.0)]
    pub emissive_nits: f32,
    /// How much the camera's exposure changes the glow: 1 is real light, white at night; lower keeps a fire's colors
    /// at night, with emissive_nits set for a sunny day
    #[field(default = 1.0, range(0.0, 1.0))]
    pub exposure_weight: f32,
    pub texture: Option<TexturePath>,
    /// A higher one draws over a lower one
    pub sort_priority: i32,
    pub facing: Facing,
    /// Stretches the sprite along its path by the distance moved in this time
    #[field(at_least = 0.0)]
    pub velocity_stretch_sec: f32,
    /// Texture widths moved each second; needs a texture without a flipbook
    pub uv_scroll: Vec2,
    /// A texture whose alpha stays still while the main one moves
    pub alpha_mask: Option<TexturePath>,
    /// The parts of the texture that glow, on the same frames: emissive_nits lights only these
    pub emission_texture: Option<TexturePath>,
    /// Only with BlendMode Distortion: the bend, as a fraction of the view height
    #[field(range(0.0, MAX_REFRACTION_STRENGTH))]
    pub refraction_strength: f32,
    #[field(skip)]
    pub flipbook: Option<Flipbook>,
    #[field(skip)]
    pub six_way_light: Option<SixWayLight>,
    #[field(skip)]
    pub standing: Option<Standing>,
    #[field(skip)]
    pub uv_distortion: Option<UvDistortion>,
}

/// Joins the emitter's particles into one band in spawn order: a trail behind a moving thing, such as a ball, sword or
/// bullet. An emitter that jumps to a new place draws the band across the gap
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct Ribbon {
    pub blend_mode: BlendMode,
    pub lighting: Lighting,
    /// Light the particle gives off, in nits
    #[field(at_least = 0.0)]
    pub emissive_nits: f32,
    /// How much the camera's exposure changes the glow: 1 is real light, white at night; lower keeps a fire's colors
    /// at night, with emissive_nits set for a sunny day
    #[field(default = 1.0, range(0.0, 1.0))]
    pub exposure_weight: f32,
    pub texture: Option<TexturePath>,
    /// A higher one draws over a lower one
    pub sort_priority: i32,
}

/// Draws each particle as a 3D model, such as debris
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct Mesh {
    #[field(required)]
    pub mesh: MeshPath,
    pub material: Option<MaterialPath>,
}

/// One point light at the effect for its newest particle: Color and ColorOverLife color and dim it
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct Light {
    /// Light in lumens before the color dims it
    #[field(default = 1000.0, required, at_least = 0.0)]
    pub intensity_lm: f32,
    /// How much the camera's exposure changes the light: 1 is real light; lower dims it at night, with intensity_lm set
    /// for a sunny day
    #[field(default = 1.0, range(0.0, 1.0))]
    pub exposure_weight: f32,
    /// How far it reaches, in meters
    #[field(default = 8.0, required, at_least = 0.01)]
    pub range_m: f32,
    /// How far along the effect's forward it stands, in meters
    pub forward_offset_m: f32,
    pub cast_shadows: bool,
}

/// The "Type" of "Render".
#[derive(Clone, Copy, Debug, PartialEq, Eq, NamedEnum)]
pub enum RenderKind {
    Sprite,
    Ribbon,
    Mesh,
    Light,
}

#[derive(Clone, Debug, PartialEq)]
pub enum Render {
    Sprite(Box<Sprite>),
    Ribbon(Ribbon),
    Mesh(Mesh),
    Light(Light),
}

impl Default for Render {
    fn default() -> Self {
        Self::new(RenderKind::Sprite)
    }
}

impl Render {
    pub fn new(kind: RenderKind) -> Self {
        match kind {
            RenderKind::Sprite => Self::Sprite(Box::default()),
            RenderKind::Ribbon => Self::Ribbon(Ribbon::default()),
            RenderKind::Mesh => Self::Mesh(Mesh::default()),
            RenderKind::Light => Self::Light(Light::default()),
        }
    }
    pub fn kind(&self) -> RenderKind {
        match self {
            Self::Sprite(_) => RenderKind::Sprite,
            Self::Ribbon(_) => RenderKind::Ribbon,
            Self::Mesh(_) => RenderKind::Mesh,
            Self::Light(_) => RenderKind::Light,
        }
    }
}

/// One stream of particles that share a look; an effect plays all of its emitters together
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct Emitter {
    /// Most particles alive at a time; more are not spawned
    #[field(default = 256, range(1.0, EMITTER_MAX_PARTICLES))]
    pub max_particles: u32,
    /// Living particles are carried along when the effect moves
    pub moves_with_effect: bool,

    #[field(skip)]
    pub name: String,
    #[field(skip)]
    pub spawn: Spawn,

    #[field(skip)]
    pub lifetime: Lifetime,
    #[field(skip)]
    pub spawn_sphere: SpawnSphere,
    #[field(skip)]
    pub spawn_ring: SpawnRing,
    #[field(skip)]
    pub cone_velocity: ConeVelocity,
    #[field(skip)]
    pub size: Size,
    #[field(skip)]
    pub color: Color,
    #[field(skip)]
    pub rotation: Rotation,

    #[field(skip)]
    pub acceleration: Acceleration,
    #[field(skip)]
    pub drag: Drag,
    #[field(skip)]
    pub turbulence: Turbulence,
    #[field(skip)]
    pub vortex: Vortex,
    #[field(skip)]
    pub size_over_life: SizeOverLife,
    #[field(skip)]
    pub color_over_life: ColorOverLife,
    #[field(skip)]
    pub depth_collision: Option<DepthCollision>,
    #[field(skip)]
    pub dissolve: Option<Dissolve>,

    #[field(skip)]
    pub render: Render,
}

impl Emitter {
    pub fn longest_lifetime_sec(&self) -> f32 {
        self.lifetime.sec.max
    }
    fn gives_light(&self) -> bool {
        let (nits, blend_mode) = match &self.render {
            Render::Sprite(sprite) => (sprite.emissive_nits, sprite.blend_mode),
            Render::Ribbon(ribbon) => (ribbon.emissive_nits, ribbon.blend_mode),
            Render::Mesh(_) | Render::Light(_) => return false,
        };
        nits > 0.0 || blend_mode == BlendMode::Additive
    }
}

#[derive(Clone, Debug)]
pub struct Effect {
    pub path: String,
    pub emitters: Vec<Emitter>,
    /// Of those with an end: so many emit at a time, and as many more fade out.
    pub max_instances: u32,
    pub cull_distance_m: f32,
}

impl Effect {
    /// Such an effect is previewed at night, where an emitter without light of its own cannot be seen.
    pub fn gives_light(&self) -> bool {
        self.emitters.iter().any(Emitter::gives_light)
    }

    /// Only an effect that ends can be played otherwise than on and on.
    pub fn check_playback(&self, playback: ParticlePlayback) -> Result<()> {
        let endless = self.emitters.iter().find(|it| it.spawn.has_no_end());
        match endless.filter(|_| playback != ParticlePlayback::Continuous) {
            Some(emitter) => bail!(
                "{}: emitter '{}' spawns over time without an end, so {} leaves that out: give its spawn a \
                 duration_sec",
                self.path,
                emitter.name,
                playback.name()
            ),
            None => Ok(()),
        }
    }
}

impl JsonDocument for Effect {
    const NAME: &str = "Particle effect";
    fn parse(root: &Json, path: &str) -> Result<Self> {
        parse_effect(root, path)
    }
    fn inspect(&self, out: &mut Json) {
        let names: Vec<_> = self.emitters.iter().map(|each| &*each.name).collect();
        out.set("emitters", names);
    }
}

pub type EffectLibrary = JsonLibrary<Effect>;
