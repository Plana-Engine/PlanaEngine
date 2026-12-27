use plana_world::{NamedEnum, Reflect, Resource};

/// What something is made of: how it slides and bounces, how it sounds, which dust it makes.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, PartialOrd, Ord, Hash, NamedEnum)]
pub enum SurfaceType {
    #[default]
    Default,
    Asphalt,
    Concrete,
    Dirt,
    Grass,
    Gravel,
    Sand,
    Metal,
    Wood,
    Glass,
    Water,
    Ice,
    Rubber,
    Character,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct SurfaceMaterial {
    /// Coulomb friction coefficient
    #[field(default = 0.65, at_least = 0.0)]
    pub friction: f32,
    /// Elastic bounce [0..1]
    #[field(default = 0.15, range(0.0, 1.0))]
    pub restitution: f32,
    /// Scales a character's ground acceleration and deceleration
    #[field(default = 1.0, at_least = 0.01)]
    pub traction_scale: f32,
}

const fn material(friction: f32, restitution: f32, traction_scale: f32) -> SurfaceMaterial {
    SurfaceMaterial {
        friction,
        restitution,
        traction_scale,
    }
}

/// Friction, bounce and character traction of every surface type
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(tuning = "surface_materials")]
pub struct SurfaceMaterialsParams {
    #[field(flatten, default = material(0.65, 0.15, 1.0))]
    pub default: SurfaceMaterial,
    #[field(flatten, default = material(0.9, 0.1, 1.05))]
    pub asphalt: SurfaceMaterial,
    #[field(flatten, default = material(0.85, 0.12, 1.0))]
    pub concrete: SurfaceMaterial,
    #[field(flatten, default = material(0.6, 0.08, 0.76))]
    pub dirt: SurfaceMaterial,
    #[field(flatten, default = material(0.52, 0.06, 0.68))]
    pub grass: SurfaceMaterial,
    #[field(flatten, default = material(0.58, 0.1, 0.72))]
    pub gravel: SurfaceMaterial,
    #[field(flatten, default = material(0.48, 0.04, 0.58))]
    pub sand: SurfaceMaterial,
    #[field(flatten, default = material(0.45, 0.3, 0.82))]
    pub metal: SurfaceMaterial,
    #[field(flatten, default = material(0.55, 0.22, 0.85))]
    pub wood: SurfaceMaterial,
    #[field(flatten, default = material(0.3, 0.35, 0.65))]
    pub glass: SurfaceMaterial,
    #[field(flatten, default = material(0.25, 0.02, 0.45))]
    pub water: SurfaceMaterial,
    #[field(flatten, default = material(0.1, 0.15, 0.22))]
    pub ice: SurfaceMaterial,
    #[field(flatten, default = material(0.95, 0.55, 1.1))]
    pub rubber: SurfaceMaterial,
    #[field(flatten, default = material(0.0, 0.0, 1.0))]
    pub character: SurfaceMaterial,
}

impl SurfaceMaterialsParams {
    pub fn of(&self, surface: SurfaceType) -> &SurfaceMaterial {
        match surface {
            SurfaceType::Default => &self.default,
            SurfaceType::Asphalt => &self.asphalt,
            SurfaceType::Concrete => &self.concrete,
            SurfaceType::Dirt => &self.dirt,
            SurfaceType::Grass => &self.grass,
            SurfaceType::Gravel => &self.gravel,
            SurfaceType::Sand => &self.sand,
            SurfaceType::Metal => &self.metal,
            SurfaceType::Wood => &self.wood,
            SurfaceType::Glass => &self.glass,
            SurfaceType::Water => &self.water,
            SurfaceType::Ice => &self.ice,
            SurfaceType::Rubber => &self.rubber,
            SurfaceType::Character => &self.character,
        }
    }
}
