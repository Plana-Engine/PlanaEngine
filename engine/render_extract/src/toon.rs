use plana_asset::format::PartRole;
use plana_core::math::Vec3;
use plana_render::settings::{
    ToonBangsShadowParams, ToonEyesParams, ToonEyesThroughHairParams, ToonFaceParams,
    ToonHairShineParams, ToonLightParams, ToonOutlineParams, ToonRampRow, ToonRimParams,
    ToonSettings, ToonShadingParams, ToonShineParams, ToonSkinGlowParams,
};
use plana_world::components::Environment;
use plana_world::{Component, NamedEnum, Reflect};

/// Of one part: the first and the second shade, each its tint, amount and softness.
fn shades(first: ([f32; 3], f32, f32), second: ([f32; 3], f32, f32)) -> ToonRampRow {
    ToonRampRow {
        first_shade_tint: Vec3::from(first.0),
        first_shade_amount_ratio: first.1,
        first_shade_softness_ratio: first.2,
        second_shade_tint: Vec3::from(second.0),
        second_shade_amount_ratio: second.1,
        second_shade_softness_ratio: second.2,
        ..ToonRampRow::default()
    }
}

// The Editor lists the groups in this order.
/// How toon characters of the scene look, one group per part of them.
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(root_only, requires(Environment))]
pub struct Toon {
    #[field(flatten, default = shades(([0.88, 0.66, 0.66], 0.5, 0.035), ([0.7, 0.5, 0.56], 0.14, 0.1)))]
    pub skin: ToonRampRow,
    #[field(flatten, default = shades(([0.62, 0.56, 0.7], 0.48, 0.06), ([0.42, 0.38, 0.54], 0.16, 0.12)))]
    pub hair: ToonRampRow,
    #[field(flatten)]
    pub cloth: ToonRampRow,
    #[field(flatten, default = shades(([0.56, 0.56, 0.68], 0.48, 0.025), ([0.36, 0.36, 0.5], 0.18, 0.06)))]
    pub metal: ToonRampRow,
    #[field(flatten)]
    pub other: ToonRampRow,
    #[field(flatten)]
    pub outline: ToonOutlineParams,
    #[field(flatten)]
    pub rim: ToonRimParams,
    #[field(flatten)]
    pub light: ToonLightParams,
    #[field(flatten)]
    pub hair_shine: ToonHairShineParams,
    #[field(flatten)]
    pub shine: ToonShineParams,
    #[field(flatten)]
    pub eyes: ToonEyesParams,
    #[field(flatten)]
    pub eyes_through_hair: ToonEyesThroughHairParams,
    #[field(flatten)]
    pub bangs_shadow: ToonBangsShadowParams,
    #[field(flatten)]
    pub face: ToonFaceParams,
    #[field(flatten)]
    pub skin_glow: ToonSkinGlowParams,
}

impl Toon {
    pub fn to_settings(&self) -> ToonSettings {
        let mut ramp_rows = [self.other; PartRole::ALL.len()];
        for (row, roles) in [
            (self.skin, &[PartRole::Face, PartRole::Skin][..]),
            (self.hair, &[PartRole::Hair, PartRole::Brow]),
            (self.cloth, &[PartRole::Cloth]),
            (self.metal, &[PartRole::Metal]),
        ] {
            for &role in roles {
                ramp_rows[role as usize] = row;
            }
        }
        ToonSettings {
            shading: ToonShadingParams {
                outline: self.outline,
                rim: self.rim,
                light: self.light,
                hair_shine: self.hair_shine,
                shine: self.shine,
                eyes: self.eyes,
                eyes_through_hair: self.eyes_through_hair,
                bangs_shadow: self.bangs_shadow,
                face: self.face,
                skin_glow: self.skin_glow,
            },
            ramp_rows,
        }
    }
}
