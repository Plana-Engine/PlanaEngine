//! The fields of a material's look, in the words of `cook.json` rules and `.material.json` files.

use crate::format::{AlphaMode, MaterialRecord, PartRole, ShadingModel, toon_flag};
use plana_core::Reflect;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::math::{Vec2, Vec3, Vec4};
use plana_core::reader::JsonObjectReader;
use plana_core::reflect::{FieldFilter, FieldInfo, FieldKind};

/// A material's look in the cook.json / .material.json rule vocabulary
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct MaterialLook {
    pub shading_model: ShadingModel,
    pub role: PartRole,
    /// Base color rgb and alpha, multiplied with the albedo texture
    #[field(default = Vec4::splat(1.0), linear_color)]
    pub base_color: Vec4,
    /// Light the surface gives off, rgb in nits: a lit window ~ 100, a neon sign ~ 1000
    #[field(linear_color)]
    pub emissive_nits: Vec3,
    #[field(range(0, 1))]
    pub metallic: f32,
    #[field(default = 1.0, range(0, 1))]
    pub roughness: f32,
    #[field(default = 1.0)]
    pub normal_scale: f32,
    #[field(default = 1.0, range(0, 1))]
    pub occlusion_strength: f32,
    pub alpha_mode: AlphaMode,
    #[field(default = 0.5, range(0, 1))]
    pub alpha_cutoff: f32,
    pub double_sided: bool,
    /// Toon: draws a line around this part
    #[field(default = true)]
    pub outline: bool,
    /// Toon: how thick that line is, 1 as thick as the scene's Toon Shading sets it
    #[field(default = 1.0, at_least = 0, slider(0, 3))]
    pub outline_width_scale: f32,
    /// Toon: an eye or brow that shows faintly through the hair in front of it
    #[field(default = true)]
    pub see_through: bool,
    /// Toon: the iris seems to lie inside the eye
    pub eye_parallax: bool,
    /// Toon: cloth with a soft glow on its edges
    pub fabric_sheen: bool,
    pub face_feature_map: bool,
    /// Toon: this eye is painted with its highlights: they stay bright and the shader adds none
    pub painted_eye_highlights: bool,
    /// What each value does is up to the custom shader
    pub custom_params: Vec4,
    /// Toon: higher is lit more
    #[field(range(-1, 1))]
    pub shading_shift: f32,
    #[field(default = Vec3::splat(1.0), linear_color)]
    pub shade_color: Vec3,
    /// Toon: color the line takes on, and how much of it (a) instead of the scene's
    #[field(linear_color)]
    pub outline_color: Vec4,
    /// Toon: skin color that a stocking lets through, a = how much of it shows from straight ahead
    #[field(linear_color)]
    pub skin_under_fabric: Vec4,
    /// Toon: how bright the edge light is on this part, 1 as the scene sets it
    #[field(default = 1.0, at_least = 0, slider(0, 3))]
    pub rim_scale: f32,
    /// Toon: how bright the shine is on this part, 1 as the scene sets it
    #[field(default = 1.0, at_least = 0, slider(0, 3))]
    pub specular_scale: f32,
    /// Toon: how dark shadows cast on this part are, 0 for none
    #[field(default = 1.0, range(0, 1))]
    pub shadow_scale: f32,
    /// 0 (infinite) or at least 1
    #[field(default = 1.5, at_least = 0)]
    pub ior: f32,
    #[field(default = 1.0, range(0, 1))]
    pub specular_factor: f32,
    #[field(default = Vec3::splat(1.0), linear_color)]
    pub specular_color: Vec3,
    /// Clearcoat factor, roughness
    pub clearcoat: Vec2,
    #[field(default = 8.0)]
    pub detail_uv_scale: f32,
    #[field(default = 1.0)]
    pub detail_normal_scale: f32,
    /// How far the surface sinks where the albedo's alpha is 0; alpha 1 lies on the mesh. Brick ~ 0.01, 0 = flat
    #[field(at_least = 0)]
    pub relief_depth_m: f32,
    /// How many meters the top of a plant 1 m tall leans in a wind of 10 m/s; it grows with the square of the height.
    /// Grass ~ 1.5, a tree ~ 0.01, 0 = stiff
    #[field(at_least = 0)]
    pub wind_bend: f32,
    /// How far leaves tremble in a wind of 10 m/s, in meters. Grass ~ 0.01
    #[field(at_least = 0)]
    pub wind_flutter_m: f32,
    /// LitPbr: how much of the light on one side of a leaf shines out of the other. Leaves ~ 0.5
    #[field(range(0, 1))]
    pub translucency: f32,
}

impl MaterialLook {
    pub fn of(record: &MaterialRecord) -> Self {
        let has = |flag| record.toon_flags & flag != 0;
        let [shade_r, shade_g, shade_b, _] = record.shade_color;
        let [outline_width_scale, rim_scale, specular_scale, shadow_scale] = record.toon_params;
        Self {
            shading_model: record.shading_model,
            role: record.part_role,
            base_color: record.base_color.into(),
            emissive_nits: record.emissive_nits.into(),
            metallic: record.metallic,
            roughness: record.roughness,
            normal_scale: record.normal_scale,
            occlusion_strength: record.occlusion_strength,
            alpha_mode: record.alpha_mode,
            alpha_cutoff: record.alpha_cutoff,
            double_sided: record.double_sided != 0,
            outline: !has(toon_flag::DISABLE_OUTLINE),
            outline_width_scale,
            see_through: !has(toon_flag::DISABLE_SEE_THROUGH),
            eye_parallax: has(toon_flag::EYE_PARALLAX),
            fabric_sheen: has(toon_flag::FABRIC_SHEEN),
            face_feature_map: has(toon_flag::FACE_FEATURE_MAP),
            painted_eye_highlights: has(toon_flag::PAINTED_EYE_HIGHLIGHTS),
            custom_params: record.custom_params.into(),
            shading_shift: record.shading_shift,
            shade_color: Vec3::new(shade_r, shade_g, shade_b),
            outline_color: record.outline_color.into(),
            skin_under_fabric: record.skin_under_fabric.into(),
            rim_scale,
            specular_scale,
            shadow_scale,
            ior: record.ior,
            specular_factor: record.specular_factor,
            specular_color: record.specular_color.into(),
            clearcoat: record.clearcoat.into(),
            detail_uv_scale: record.detail_uv_scale,
            detail_normal_scale: record.detail_normal_scale,
            relief_depth_m: record.relief_depth_m,
            wind_bend: record.wind_bend,
            wind_flutter_m: record.wind_flutter_m,
            translucency: record.translucency,
        }
    }

    /// `HAS_SHADE_COLOR` and the shade color's alpha, which are no part of a look, stay as they are in `old`.
    fn write_over(&self, old: &MaterialRecord) -> MaterialRecord {
        let flags = [
            (toon_flag::DISABLE_OUTLINE, !self.outline),
            (toon_flag::DISABLE_SEE_THROUGH, !self.see_through),
            (toon_flag::EYE_PARALLAX, self.eye_parallax),
            (toon_flag::FABRIC_SHEEN, self.fabric_sheen),
            (toon_flag::FACE_FEATURE_MAP, self.face_feature_map),
            (
                toon_flag::PAINTED_EYE_HIGHLIGHTS,
                self.painted_eye_highlights,
            ),
        ];
        let set_flags = flags
            .into_iter()
            .filter(|(_, is_set)| *is_set)
            .fold(0, |all, (flag, _)| all | flag);
        MaterialRecord {
            base_color: self.base_color.to_array(),
            emissive_nits: self.emissive_nits.to_array(),
            normal_scale: self.normal_scale,
            metallic: self.metallic,
            roughness: self.roughness,
            occlusion_strength: self.occlusion_strength,
            alpha_cutoff: self.alpha_cutoff,
            shading_model: self.shading_model,
            alpha_mode: self.alpha_mode,
            double_sided: self.double_sided.into(),
            part_role: self.role,
            custom_params: self.custom_params.to_array(),
            shading_shift: self.shading_shift,
            toon_flags: old.toon_flags & toon_flag::HAS_SHADE_COLOR | set_flags,
            toon_params: [
                self.outline_width_scale,
                self.rim_scale,
                self.specular_scale,
                self.shadow_scale,
            ],
            shade_color: self.shade_color.extend(old.shade_color[3]).to_array(),
            outline_color: self.outline_color.to_array(),
            ior: self.ior,
            specular_factor: self.specular_factor,
            specular_color: self.specular_color.to_array(),
            clearcoat: self.clearcoat.to_array(),
            relief_depth_m: self.relief_depth_m,
            detail_uv_scale: self.detail_uv_scale,
            detail_normal_scale: self.detail_normal_scale,
            wind_bend: self.wind_bend,
            wind_flutter_m: self.wind_flutter_m,
            translucency: self.translucency,
            skin_under_fabric: self.skin_under_fabric.to_array(),
        }
    }
}

/// The key of every field that a rule can set.
pub fn material_rule_keys() -> impl Iterator<Item = &'static str> {
    MaterialLook::info().fields.iter().map(|field| field.key)
}

pub fn is_material_rule_field(key: &str) -> bool {
    material_rule_keys().any(|known| known == key)
}

/// The value as the field takes it: a rule may write a name in any case ("toon"), and a shorter list changes only its
/// first numbers. A base or emissive color is always written whole.
fn complete_value(
    field: &FieldInfo,
    value: &Json,
    current: &Json,
) -> std::result::Result<Json, String> {
    if field.kind == FieldKind::Enum {
        let text = value.as_str().unwrap_or_default();
        let known = field
            .enum_names
            .iter()
            .find(|name| name.eq_ignore_ascii_case(text));
        return known.map(|name| Json::from(*name)).ok_or_else(|| {
            let (last, others) = field.enum_names.split_last().expect("an enum has names");
            format!("must be {} or {last}", others.join(", "))
        });
    }
    let mut whole = value.clone();
    if value.is_array() && current.is_array() {
        let least = if matches!(field.key, "BaseColor" | "EmissiveNits") {
            3
        } else {
            1
        };
        let (count, most) = (value.elements().len(), current.elements().len());
        if !(least..=most).contains(&count) {
            return Err(format!("must have {least} to {most} numbers"));
        }
        for kept in &current.elements()[count..] {
            whole.push(kept.clone());
        }
    }
    Ok(whole)
}

fn read_field(
    reader: &mut JsonObjectReader,
    index: usize,
    field: &FieldInfo,
    look: &mut MaterialLook,
) {
    let Some(value) = reader.find(field.key) else {
        return;
    };
    let written =
        complete_value(field, value, &look.read_field(index, FieldFilter::All)).and_then(|whole| {
            field
                .check(&whole)
                .and_then(|()| look.write_field(index, &whole, FieldFilter::All))
                .map_err(|error| error.message)
        });
    if let Err(message) = written {
        reader.fail(field.key, message);
    }
}

fn check_look(reader: &mut JsonObjectReader, look: &MaterialLook) {
    if reader.has("Ior") && look.ior != 0.0 && look.ior < 1.0 {
        reader.fail("Ior", "must be 0 or at least 1");
    }
    if reader.has("DetailUvScale") && look.detail_uv_scale <= 0.0 {
        reader.fail("DetailUvScale", "must be greater than 0");
    }
    if look.relief_depth_m > 0.0
        && (look.alpha_mode != AlphaMode::Opaque || look.shading_model != ShadingModel::LitPbr)
    {
        reader.fail(
            "ReliefDepthM",
            "needs ShadingModel LitPbr and AlphaMode Opaque, because the albedo's alpha is the height",
        );
    }
}

/// The material with the fields that the rule names; other keys of the rule are not looked at.
pub fn apply_material_rule(
    rule: &Json,
    material: &MaterialRecord,
    error_path: &str,
) -> Result<MaterialRecord> {
    let mut reader = JsonObjectReader::allowing_unknown(rule, error_path);
    let mut look = MaterialLook::of(material);
    for (index, field) in MaterialLook::info().fields.iter().enumerate() {
        read_field(&mut reader, index, field, &mut look);
    }
    check_look(&mut reader, &look);
    let sets_shade_color = reader.has("ShadeColor");
    reader.finish()?;
    let mut next = look.write_over(material);
    if sets_shade_color {
        next.toon_flags |= toon_flag::HAS_SHADE_COLOR;
    }
    Ok(next)
}

/// Every field as a rule would write it. A material without a shade color of its own leaves that one out.
pub fn describe_material(material: &MaterialRecord) -> Json {
    let mut fields = MaterialLook::of(material).to_json(FieldFilter::All);
    if material.toon_flags & toon_flag::HAS_SHADE_COLOR == 0 {
        fields.erase("ShadeColor");
    }
    fields
}
