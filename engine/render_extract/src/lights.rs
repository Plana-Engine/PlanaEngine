use std::collections::{HashMap, HashSet};

use plana_asset::format::MeshEmission;
use plana_asset::lease::{Lease, LoadState};
use plana_asset::mesh::Mesh as MeshAsset;
use plana_core::angle::{Degrees, Radians};
use plana_core::bail;
use plana_core::error::Result;
use plana_core::math::{FloatExt, Vec2, Vec3};
use plana_render::scene::{LocalLight, LocalLightShape, RenderScene, SpotLight as SpotShape};
use plana_world::SystemParam;
use plana_world::components::{
    DirectionalLight, DirectionalLightRuntime, GlobalTransform, LightFlicker, MaterialOverride,
    Mesh, PointLight, RectLight, SpotLight,
};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::light_units::{candela_from_lumens, nits_from_lumens};
use plana_world::query::Query;
use plana_world::world_systems::{Suns, find_drawn_sun};

use crate::frame::{AssetAccess, Frame, Problems, Shown, each_visible};
use crate::render_tuning::RenderTuning;

type Sun = (
    &'static DirectionalLight,
    Option<&'static DirectionalLightRuntime>,
    &'static GlobalTransform,
);
type GlowingMesh = (
    &'static Mesh,
    &'static GlobalTransform,
    Option<&'static MaterialOverride>,
);

#[derive(SystemParam)]
pub(crate) struct Lights<'w> {
    shown_suns: Suns<'w>,
    suns: Query<'w, Sun>,
    points: Shown<'w, PointLight>,
    spots: Shown<'w, SpotLight>,
    rects: Shown<'w, RectLight>,
    flickers: Query<'w, &'static LightFlicker>,
    meshes: Query<'w, GlowingMesh>,
}

/// The meshes that lights shine from, by their entity.
pub(crate) type LightSources = HashMap<u64, LightSource>;

#[derive(Clone, Copy)]
pub(crate) struct LightSource {
    pub emission_scale: Vec3,
    /// In `RenderScene::local_lights`; none when it is off.
    pub light: Option<u32>,
}

/// The meshes that the lights of the last frame shone from, kept loaded.
pub(crate) type LightSourceMeshes = Vec<Lease<MeshAsset>>;

/// A light of any kind.
pub(crate) struct Emitter<'a> {
    pub place: &'a GlobalTransform,
    pub shape: LocalLightShape,
    pub color: Vec3,
    pub intensity_lm: f32,
    pub range_m: f32,
    pub source_mesh: Option<&'a EntityRef>,
    cast_shadows: bool,
    volumetric_scale: f32,
}

/// Has the fields that all kinds of lights share.
macro_rules! emitter {
    ($place:expr, $light:expr, $shape:expr) => {
        Self {
            place: $place,
            shape: $shape,
            color: $light.color,
            intensity_lm: $light.intensity_lm,
            range_m: $light.range_m,
            source_mesh: $light.source_mesh.as_ref(),
            cast_shadows: $light.cast_shadows,
            volumetric_scale: $light.volumetric_scale,
        }
    };
}

impl<'a> Emitter<'a> {
    pub fn point(place: &'a GlobalTransform, light: &'a PointLight) -> Self {
        emitter!(place, light, LocalLightShape::Point)
    }

    pub fn spot(place: &'a GlobalTransform, light: &'a SpotLight) -> Self {
        let outer = Radians::from(Degrees(light.outer_cone_deg.0.clamp(0.5, 89.0))).0;
        let inner = Radians::from(Degrees(light.inner_cone_deg.0.max(0.0))).0;
        let shape = SpotShape {
            inner_cone_radians: inner.min(outer),
            outer_cone_radians: outer,
            toon_key_light: light.toon_key_light,
            cookie_texture: light.cookie_texture_path.clone(),
            light_profile: light.ies_profile_path.clone(),
        };
        emitter!(place, light, LocalLightShape::Spot(shape))
    }

    pub fn rect(place: &'a GlobalTransform, light: &'a RectLight) -> Self {
        let scale = place.scale.abs();
        let shape = LocalLightShape::Rect {
            half_size_m: light.size_m * Vec2::new(scale.x, scale.y) * 0.5,
            two_sided: light.two_sided,
        };
        emitter!(place, light, shape)
    }

    pub fn is_on(&self) -> bool {
        let shines = self.range_m > 0.0 && self.intensity_lm > 0.0;
        shines && self.rect_area_m2().is_none_or(|area_m2| area_m2 > 0.0)
    }

    /// The shining area of a rectangle.
    pub fn rect_area_m2(&self) -> Option<f32> {
        let LocalLightShape::Rect {
            half_size_m,
            two_sided,
        } = self.shape
        else {
            return None;
        };
        let sides = if two_sided { 2.0 } else { 1.0 };
        Some(4.0 * half_size_m.x * half_size_m.y * sides)
    }

    /// Candelas, or nits for a rectangle.
    fn intensity(&self, lumens: f32) -> f32 {
        self.rect_area_m2().map_or_else(
            || candela_from_lumens(lumens),
            |area_m2| nits_from_lumens(lumens, area_m2),
        )
    }
}

/// The mesh of an emitter.
struct Glow {
    /// At luminance 1.
    color: Vec3,
    area_m2: f32,
}

const NO_GLOW: Glow = Glow {
    color: Vec3::splat(1.0),
    area_m2: 0.0,
};

impl Lights<'_> {
    pub fn extract_sun(&self, frame: &Frame, exposure: f32, scene: &mut RenderScene) {
        let sun = find_drawn_sun(frame.entities, &self.shown_suns);
        let Some((light, keyed, place)) = sun.and_then(|sun| self.suns.get(sun)) else {
            return;
        };
        let rotation = keyed
            .filter(|keyed| keyed.rotation_keyed)
            .map_or(place.rotation, |keyed| keyed.rotation);
        scene.direction_to_sun = (rotation * Vec3::Z).normalize();
        let environment = &mut scene.environment;
        environment.sun_color = keyed
            .filter(|keyed| keyed.color_keyed)
            .map_or(light.color, |keyed| keyed.color);
        environment.sun_intensity = light.illuminance_lux.max(0.0) * exposure;
        environment.shadow_max_distance_m = light.shadow_max_distance_m;
        environment.shadow_normal_bias_m = light.shadow_normal_bias_m;
        environment.shadow_cascade_count = light.shadow_cascade_count;
        environment.contact_shadow_length_m = light.contact_shadow_length_m.max(0.0);
    }

    pub fn extract_local(
        &self,
        frame: &Frame,
        sources: SourceReader,
        exposure: f32,
        scene: &mut RenderScene,
    ) -> LightSources {
        sources.loaded.clear();
        let mut out = LocalLights {
            lights: self,
            frame,
            reader: sources,
            exposure,
            scene,
            sources: LightSources::new(),
            lit: HashSet::new(),
        };
        for (entity, place, light) in each_visible!(self.points) {
            out.add(entity, Emitter::point(place, light));
        }
        for (entity, place, light) in each_visible!(self.spots) {
            out.add(entity, Emitter::spot(place, light));
        }
        for (entity, place, light) in each_visible!(self.rects) {
            out.add(entity, Emitter::rect(place, light));
        }
        let points = self.points.iter();
        let points = points.map(|(entity, _, _, light)| (entity, &light.source_mesh));
        let spots = self.spots.iter();
        let spots = spots.map(|(entity, _, _, light)| (entity, &light.source_mesh));
        let rects = self.rects.iter();
        let rects = rects.map(|(entity, _, _, light)| (entity, &light.source_mesh));
        for (light, source_mesh) in points.chain(spots).chain(rects) {
            if let Some(source_mesh) = source_mesh
                && !out.lit.contains(&light)
            {
                out.darken_source(light, source_mesh);
            }
        }
        out.sources
    }

    fn flicker_of(&self, entity: EntityId, elapsed_sec: f32) -> Flicker {
        let Some(flicker) = self.flickers.get(entity) else {
            return Flicker {
                scale: 1.0,
                offset_m: Vec3::ZERO,
            };
        };
        let time = elapsed_sec * flicker.speed_hz.max(0.0);
        let noise =
            |channel: u32| flicker_noise(time, entity.index.wrapping_mul(4).wrapping_add(channel));
        Flicker {
            scale: 1.0 + flicker.brightness_swing_ratio.clamp(0.0, 1.0) * noise(0),
            offset_m: Vec3::new(noise(1), noise(2), noise(3)) * flicker.sway_m,
        }
    }
}

pub(crate) fn apply_shadow_tuning(tuning: &RenderTuning, scene: &mut RenderScene) {
    scene.environment.shadow_map_resolution = tuning.sun_shadow_map_resolution;
    scene.environment.shadow_cascade_split_blend = tuning.sun_shadow_cascade_split_blend;
    scene.local_light_settings.max_shadowed_lights = tuning.local_shadow_max_lights;
    scene.local_light_settings.shadow_atlas_resolution = tuning.local_shadow_atlas_resolution;
}

struct Flicker {
    scale: f32,
    offset_m: Vec3,
}

/// Smooth noise in -1..1 made of three speeds, like a flame's.
fn flicker_noise(mut time: f32, salt: u32) -> f32 {
    let lattice_value = |cell: f32| {
        let mut bits =
            (cell as i64 as u32).wrapping_mul(747_796_405) ^ salt.wrapping_mul(2_891_336_453);
        bits = (bits >> 16 ^ bits).wrapping_mul(277_803_737);
        bits = (bits >> 15 ^ bits).wrapping_mul(747_796_405);
        (bits >> 8) as f32 * (2.0 / 16_777_215.0) - 1.0
    };
    let mut sum = 0.0;
    let mut weight = 0.55;
    for _ in 0..3 {
        let cell = time.floor();
        let along = time - cell;
        let eased = along.smoothstep(0.0, 1.0);
        sum += lattice_value(cell).lerp(lattice_value(cell + 1.0), eased) * weight;
        time = time * 2.3 + 17.0;
        weight *= 0.55;
    }
    sum.clamp(-1.0, 1.0)
}

/// Where the meshes of lights come from.
pub(crate) struct SourceReader<'a> {
    pub assets: &'a AssetAccess,
    pub loaded: &'a mut LightSourceMeshes,
    pub problems: &'a mut Problems,
}

struct LocalLights<'a, 'l, 'f> {
    lights: &'a Lights<'l>,
    frame: &'a Frame<'f>,
    reader: SourceReader<'a>,
    exposure: f32,
    scene: &'a mut RenderScene,
    sources: LightSources,
    /// The lights with a source that shine.
    lit: HashSet<EntityId>,
}

impl LocalLights<'_, '_, '_> {
    fn add(&mut self, entity: EntityId, light: Emitter) {
        if !light.is_on() {
            return;
        }
        let place = self.frame.drawn_at(entity, light.place);
        let flicker = self.lights.flicker_of(entity, self.scene.elapsed_sec);
        let intensity_lm = light.intensity_lm * flicker.scale;
        let glow = self.link_source(entity, &light, intensity_lm);
        self.scene.local_lights.push(LocalLight {
            position: place.position.translated(flicker.offset_m),
            direction: place.forward(),
            right: place.right(),
            color: light.color * glow.color,
            intensity: light.intensity(intensity_lm) * self.exposure,
            range_m: light.range_m,
            cast_shadows: light.cast_shadows,
            volumetric_scale: light.volumetric_scale,
            source_area_m2: glow.area_m2,
            entity_id: entity.to_bits(),
            effect_key: None,
            shape: light.shape,
        });
    }

    /// Ties a light to the mesh it shines from, whose emission is scaled to the light's lumens. No glow without a
    /// source, while the mesh is loading and after an error in the scene.
    fn link_source(&mut self, entity: EntityId, light: &Emitter, intensity_lm: f32) -> Glow {
        let Some(source_mesh) = light.source_mesh else {
            return NO_GLOW;
        };
        self.lit.insert(entity);
        match self.read_source(source_mesh) {
            Ok(None) => NO_GLOW,
            Ok(Some((source, _, _))) if self.sources.contains_key(&source.to_bits()) => {
                self.report(entity, "another light already has this source");
                NO_GLOW
            }
            Ok(Some((source, emission, scale))) => {
                let (color, luminance_m2) = color_of(&emission);
                let per_nit = nits_from_lumens(intensity_lm, luminance_m2 * scale * scale);
                let linked = LightSource {
                    emission_scale: light.color * per_nit,
                    light: Some(self.scene.local_lights.len() as u32),
                };
                self.sources.insert(source.to_bits(), linked);
                Glow {
                    color,
                    area_m2: emission.area_m2 * scale * scale,
                }
            }
            Err(error) => {
                self.report(entity, &error.message);
                NO_GLOW
            }
        }
    }

    /// For a light that is off or hidden. Another light that shines from the same mesh keeps it lit.
    fn darken_source(&mut self, light: EntityId, source_mesh: &EntityRef) {
        match self.read_source(source_mesh) {
            Ok(None) => {}
            Ok(Some((source, _, _))) => {
                let dark = LightSource {
                    emission_scale: Vec3::ZERO,
                    light: None,
                };
                self.sources.entry(source.to_bits()).or_insert(dark);
            }
            Err(error) => self.report(light, &error.message),
        }
    }

    fn report(&mut self, light: EntityId, problem: &str) {
        let name = self.frame.name_of(light);
        let problem = format!("Light '{name}' ignores its source_mesh: {problem}");
        self.reader.problems.report(problem);
    }

    /// The entity of the mesh, its light and its size; None while it is loading.
    fn read_source(&mut self, source: &EntityRef) -> Result<Option<(EntityId, MeshEmission, f32)>> {
        let source = self.frame.entities.resolve(source);
        let found = source.and_then(|entity| Some((entity, self.lights.meshes.get(entity)?)));
        let Some((entity, (mesh, place, material))) = found else {
            bail!("the source has no Mesh");
        };
        let (path, scale) = find_glowing_mesh(mesh, place, material)?;
        let lease: Lease<MeshAsset> = self.reader.assets.load(path);
        let is_loading = lease.state() == LoadState::Loading;
        let emission = lease.get().and_then(|mesh| mesh.emission);
        self.reader.loaded.push(lease);
        if is_loading {
            return Ok(None);
        }
        let Some(emission) = emission else {
            bail!(
                "the source mesh does not glow, or was cooked before meshes stored their emission"
            );
        };
        Ok(Some((entity, emission, scale)))
    }
}

/// Its color at luminance 1, and its nits added up over its area in square meters.
pub(crate) fn color_of(emission: &MeshEmission) -> (Vec3, f32) {
    const LUMINANCE: Vec3 = Vec3::new(0.2126, 0.7152, 0.0722);
    let nits_m2 = Vec3::from(emission.nits_m2);
    let luminance_m2 = nits_m2.dot(LUMINANCE);
    (nits_m2 / luminance_m2, luminance_m2)
}

/// The mesh that a light may shine from, and its size. Its cooked emission is what it shows.
pub(crate) fn find_glowing_mesh<'a>(
    mesh: &'a Mesh,
    place: &GlobalTransform,
    material: Option<&MaterialOverride>,
) -> Result<(&'a str, f32)> {
    if material.is_some_and(|material| material.material_asset_path.is_some()) {
        bail!("the source replaces its material, so its cooked emission is not what it shows");
    }
    let scale = place.scale.abs();
    let largest = scale.x.max(scale.y).max(scale.z);
    if largest > scale.x.min(scale.y).min(scale.z) * 1.001 {
        bail!("the source is scaled differently along its axes");
    }
    let Some(path) = &mesh.mesh_asset_path else {
        bail!("the source's Mesh names no mesh");
    };
    Ok((path.as_str(), scale.x))
}
