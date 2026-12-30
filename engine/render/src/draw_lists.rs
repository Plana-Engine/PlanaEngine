//! Which instances are drawn together. The GPU fills the lists.

use crate::gpu_types::{
    CULL_FILTER_ALPHA_MASK, CULL_FILTER_DEPTH_ONLY_CASTERS, CULL_FILTER_DOUBLE_SIDED,
    CULL_FILTER_FRAGMENT_CASTERS, CULL_FILTER_HAIR_STENCIL, CULL_FILTER_OUTLINE,
    CULL_FILTER_PLANTS, CULL_FILTER_SHADOW_CASTERS, CULL_FILTER_SINGLE_SIDED,
    CULL_FILTER_STATIC_ONLY, CULL_FILTER_STOPS_RAIN, CULL_FILTER_TOON,
    CULL_FILTER_WITHOUT_ALPHA_MASK, CULL_FILTER_WITHOUT_PLANTS, CULL_FILTER_WITHOUT_TOON,
    INSTANCE_FLAG_ALPHA_MASK, INSTANCE_FLAG_DOUBLE_SIDED, INSTANCE_FLAG_TOON,
    MAIN_BUCKET_ALPHA_MASK_BIT, MAIN_BUCKET_DOUBLE_SIDED_BIT, MAIN_BUCKET_TOON_BIT,
};
use crate::local_lights::MAX_LOCAL_SHADOWS;
use crate::shadow_cascades::{FIRST_FAR_CASCADE, MAX_SHADOW_CASCADES};

/// Surfaces of the main view that one pipeline draws.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SurfaceKind {
    pub double_sided: bool,
    pub toon: bool,
    pub cut_out: bool,
}

impl SurfaceKind {
    pub const COUNT: usize = 8;
    /// Of index 0.
    pub const FIRST: Self = Self {
        double_sided: false,
        toon: false,
        cut_out: false,
    };

    pub fn all() -> impl Iterator<Item = Self> {
        (0..Self::COUNT as u32).map(|bits| Self {
            double_sided: bits & MAIN_BUCKET_DOUBLE_SIDED_BIT != 0,
            toon: bits & MAIN_BUCKET_TOON_BIT != 0,
            cut_out: bits & MAIN_BUCKET_ALPHA_MASK_BIT != 0,
        })
    }

    pub fn of_instance(flags: u32) -> Self {
        Self {
            double_sided: flags & INSTANCE_FLAG_DOUBLE_SIDED != 0,
            toon: flags & INSTANCE_FLAG_TOON != 0,
            cut_out: flags & INSTANCE_FLAG_ALPHA_MASK != 0,
        }
    }

    /// Its place among all kinds, for the shaders too.
    pub fn index(self) -> u32 {
        let bit = |set, bit| if set { bit } else { 0 };
        bit(self.double_sided, MAIN_BUCKET_DOUBLE_SIDED_BIT)
            | bit(self.toon, MAIN_BUCKET_TOON_BIT)
            | bit(self.cut_out, MAIN_BUCKET_ALPHA_MASK_BIT)
    }

    fn cull_filter(self) -> u32 {
        let either = |set, yes, no| if set { yes } else { no };
        either(
            self.double_sided,
            CULL_FILTER_DOUBLE_SIDED,
            CULL_FILTER_SINGLE_SIDED,
        ) | either(self.toon, CULL_FILTER_TOON, CULL_FILTER_WITHOUT_TOON)
            | either(
                self.cut_out,
                CULL_FILTER_ALPHA_MASK,
                CULL_FILTER_WITHOUT_ALPHA_MASK,
            )
    }
}

/// What a caster needs to be drawn into a shadow map.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CasterKind {
    /// Leaves only its depth.
    Solid,
    /// Has holes, or its character goes into the caster map.
    Shaded,
}

/// When surfaces of the main view are found to be visible.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Moment {
    /// Before anything of the view is drawn.
    Early,
    /// By the depth of the early ones. See `OcclusionCulling`.
    Late,
}

impl CasterKind {
    pub const ALL: [Self; 2] = [Self::Solid, Self::Shaded];

    fn cull_filter(self) -> u32 {
        CULL_FILTER_SHADOW_CASTERS
            | match self {
                Self::Solid => CULL_FILTER_DEPTH_ONLY_CASTERS,
                Self::Shaded => CULL_FILTER_FRAGMENT_CASTERS,
            }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DrawList {
    SunShadow {
        cascade: u32,
        casters: CasterKind,
    },
    /// Grass and reeds in a far cascade, which are not drawn into it in each frame.
    FarPlants {
        cascade: u32,
        casters: CasterKind,
    },
    /// By the place among the shadow views of the frame.
    LocalShadow {
        index: u32,
        casters: CasterKind,
    },
    Surfaces(SurfaceKind, Moment),
    ToonOutline,
    ToonHair,
    /// What keeps the snow off the ground.
    SkyCover(CasterKind),
    /// What a side of the cube around a reflection probe shows.
    ProbeFace(u32),
}

impl DrawList {
    const CASCADES: u32 = MAX_SHADOW_CASCADES as u32;
    const LOCAL_SHADOWS: u32 = 2 * Self::CASCADES;
    const SKY_COVER: u32 = Self::LOCAL_SHADOWS + 2 * MAX_LOCAL_SHADOWS as u32;
    const PROBE_FACES: u32 = Self::SKY_COVER + 2;
    const SURFACES: u32 = Self::PROBE_FACES + 6;
    const TOON: u32 = Self::SURFACES + 2 * SurfaceKind::COUNT as u32;
    const FAR_PLANTS: u32 = Self::TOON + 2;
    const FAR_CASCADES: u32 = Self::CASCADES - FIRST_FAR_CASCADE as u32;
    pub const COUNT: u32 = Self::FAR_PLANTS + 2 * Self::FAR_CASCADES;

    pub fn index(self) -> u32 {
        match self {
            Self::SunShadow { cascade, casters } => match casters {
                CasterKind::Solid => cascade,
                CasterKind::Shaded => Self::CASCADES + cascade,
            },
            Self::FarPlants { cascade, casters } => {
                let map = cascade - FIRST_FAR_CASCADE as u32;
                Self::FAR_PLANTS
                    + match casters {
                        CasterKind::Solid => map,
                        CasterKind::Shaded => Self::FAR_CASCADES + map,
                    }
            }
            Self::LocalShadow { index, casters } => {
                Self::LOCAL_SHADOWS
                    + match casters {
                        CasterKind::Solid => index,
                        CasterKind::Shaded => MAX_LOCAL_SHADOWS as u32 + index,
                    }
            }
            Self::ToonOutline => Self::TOON,
            Self::ToonHair => Self::TOON + 1,
            Self::Surfaces(kind, moment) => {
                Self::SURFACES
                    + match moment {
                        Moment::Early => kind.index(),
                        Moment::Late => SurfaceKind::COUNT as u32 + kind.index(),
                    }
            }
            Self::SkyCover(CasterKind::Solid) => Self::SKY_COVER,
            Self::SkyCover(CasterKind::Shaded) => Self::SKY_COVER + 1,
            Self::ProbeFace(face) => Self::PROBE_FACES + face,
        }
    }

    pub fn cull_filter(self) -> u32 {
        match self {
            Self::SunShadow { cascade, casters } if cascade as usize >= FIRST_FAR_CASCADE => {
                casters.cull_filter() | CULL_FILTER_WITHOUT_PLANTS
            }
            Self::FarPlants { casters, .. } => casters.cull_filter() | CULL_FILTER_PLANTS,
            Self::SunShadow { casters, .. } | Self::LocalShadow { casters, .. } => {
                casters.cull_filter()
            }
            Self::SkyCover(casters) => {
                casters.cull_filter() | CULL_FILTER_STATIC_ONLY | CULL_FILTER_STOPS_RAIN
            }
            Self::ProbeFace(_) => CULL_FILTER_STATIC_ONLY,
            Self::ToonOutline => CULL_FILTER_OUTLINE,
            Self::ToonHair => CULL_FILTER_HAIR_STENCIL,
            Self::Surfaces(kind, _) => kind.cull_filter(),
        }
    }
}
