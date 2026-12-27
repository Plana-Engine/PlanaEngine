//! The point, spot and rectangle lights of a frame, as the shaders read them, and which of them throw shadows.

use plana_core::math::{self, Mat4, Vec3, Vec4, safe_normalize};

use crate::camera::{Camera, cube_face_view};
use crate::gpu_types::{
    GpuInstanceData, GpuLocalLight, GpuLocalShadow, GpuSceneGlobals, INSTANCE_FLAG_LIGHT_SOURCE,
    LOCAL_LIGHT_POINT, LOCAL_LIGHT_RECT, LOCAL_LIGHT_SPOT, LOCAL_LIGHT_SPOT_BEAM,
    POINT_SHADOW_GUARD_TEXELS, columns,
};
use crate::light_clusters::{ClusterView, Clusters, Sphere};
use crate::local_shadow_atlas::{ShadowCandidate, ShadowTile, append_shadow_tiles};
use crate::scene::{LocalLight, LocalLightShape, RenderScene};
use crate::settings::VolumetricSettings;

/// Tiles of the shadow atlas; a light to all sides takes six.
pub const MAX_LOCAL_SHADOWS: usize = 32;

/// Places for them in `GpuFogParams`.
const MAX_BEAMS: usize = 64;

/// The shaders go through each kind on its own, so the lights stand in this order.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
enum LightKind {
    PointOrSpot,
    PointOrSpotWithSource,
    Rect,
}

impl LightKind {
    fn of(light: &LocalLight) -> Self {
        match light.shape {
            LocalLightShape::Rect { .. } => Self::Rect,
            _ if light.source_area_m2 > 0.0 => Self::PointOrSpotWithSource,
            _ => Self::PointOrSpot,
        }
    }
}

/// Where the lights of a scene stand among those of the GPU.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct LightOrder {
    /// Indices in the scene.
    pub sorted: Vec<u32>,
    /// By index in the scene.
    pub places: Vec<u32>,
    pub first_with_source: u32,
    pub first_rect: u32,
}

impl LightOrder {
    pub fn new(lights: &[LocalLight]) -> Self {
        let kind = |&index: &u32| LightKind::of(&lights[index as usize]);
        let mut sorted: Vec<u32> = (0..lights.len() as u32).collect();
        sorted.sort_by_key(kind);
        let mut places = vec![0; lights.len()];
        for (place, &index) in (0..).zip(&sorted) {
            places[index as usize] = place;
        }
        let first = |wanted| sorted.partition_point(|index| kind(index) < wanted) as u32;
        Self {
            first_with_source: first(LightKind::PointOrSpotWithSource),
            first_rect: first(LightKind::Rect),
            sorted,
            places,
        }
    }

    /// Turns the lights that instances name as in the scene into those of the GPU.
    pub fn apply_to(&self, instances: &mut [GpuInstanceData]) {
        for instance in instances {
            if instance.flags & INSTANCE_FLAG_LIGHT_SOURCE != 0 {
                instance.source_of_light = self.places[instance.source_of_light as usize];
            }
        }
    }
}

/// What a light sees of its casters.
#[derive(Clone, Debug)]
pub struct LocalShadowView {
    pub view_projection: Mat4,
    pub tile: ShadowTile,
    /// The mesh that a light shines from is in no shadow of that light.
    pub leaves_out_light_sources: bool,
}

pub struct LocalLights {
    pub order: LightOrder,
    pub lights: Vec<GpuLocalLight>,
    /// In the space of the view.
    spheres: Vec<Sphere>,
    toon_key_light: Option<u32>,
    pub shadow_views: Vec<LocalShadowView>,
    /// The spot lights whose cones are seen in the fog.
    pub beams: Vec<u32>,
    atlas_resolution: u32,
}

impl LocalLights {
    pub fn of_scene(scene: &RenderScene, camera: &Camera) -> Self {
        let mut placed = Self {
            order: LightOrder::new(&scene.local_lights),
            lights: Vec::new(),
            spheres: Vec::new(),
            toon_key_light: None,
            shadow_views: Vec::new(),
            beams: Vec::new(),
            atlas_resolution: scene.local_light_settings.shadow_atlas_resolution,
        };
        let sorted: Vec<_> = placed
            .order
            .sorted
            .iter()
            .map(|&index| &scene.local_lights[index as usize])
            .collect();
        let view = camera.camera_relative_view();
        for &light in &sorted {
            placed.add(light, camera, &view);
        }
        placed.place_shadows(
            &sorted,
            camera,
            scene.local_light_settings.max_shadowed_lights,
        );
        placed.choose_beams(&sorted, camera, &scene.volumetrics);
        placed
    }

    fn add(&mut self, light: &LocalLight, camera: &Camera, view: &Mat4) {
        let position = light.position.offset_from(camera.world_origin).to_f32();
        let range_m = math::max(light.range_m, 0.01);
        let direction = safe_normalize(light.direction, Vec3::FORWARD);
        let radiance = light.color * math::max(light.intensity, 0.0);
        let mut gpu = GpuLocalLight {
            position_and_range: position.extend(range_m).to_array(),
            radiance_and_type: radiance.extend(LOCAL_LIGHT_POINT).to_array(),
            direction_and_cos_outer: direction.extend(-1.0).to_array(),
            spot_params: [1.0, 0.5, light.volumetric_scale, -1.0],
            rect_size_and_source: [0.0, 0.0, 0.0, light.source_area_m2],
            ..Default::default()
        };
        let mut sphere = Sphere {
            center: position,
            radius_m: range_m,
        };
        let across = light.right - direction * light.right.dot(direction);
        let right = safe_normalize(across, Vec3::RIGHT);
        match &light.shape {
            LocalLightShape::Point => {}
            LocalLightShape::Spot(spot) => {
                let cos_outer = spot.outer_cone_radians.cos();
                let cos_inner = spot.inner_cone_radians.cos();
                gpu.radiance_and_type[3] = LOCAL_LIGHT_SPOT;
                gpu.direction_and_cos_outer[3] = cos_outer;
                gpu.spot_params[0] = cos_inner;
                gpu.spot_params[1] = 1.0 / math::max(cos_inner - cos_outer, 1.0e-4);
                gpu.cookie_right_and_texture = right.extend(0.0).to_array();
                sphere = Sphere::around_cone(position, direction, range_m, spot.outer_cone_radians);
                if spot.toon_key_light && self.toon_key_light.is_none() {
                    self.toon_key_light = Some(self.lights.len() as u32);
                }
            }
            LocalLightShape::Rect {
                half_size_m,
                two_sided,
            } => {
                let lit_sides = if *two_sided { 2.0 } else { 1.0 };
                gpu.radiance_and_type[3] = LOCAL_LIGHT_RECT;
                gpu.cookie_right_and_texture = right.extend(0.0).to_array();
                gpu.rect_size_and_source = [
                    half_size_m.x,
                    half_size_m.y,
                    lit_sides,
                    light.source_area_m2,
                ];
            }
        }
        sphere.center = view.transform_point(sphere.center);
        self.lights.push(gpu);
        self.spheres.push(sphere);
    }

    fn place_shadows(&mut self, sorted: &[&LocalLight], camera: &Camera, max_lights: u32) {
        let view = ClusterView::of_camera(camera);
        let candidates: Vec<_> = (0..)
            .zip(sorted)
            .zip(self.lights.iter().zip(&self.spheres))
            .filter(|((_, light), (_, sphere))| light.cast_shadows && sphere.is_in_view(&view))
            .map(|((index, light), (gpu, _))| ShadowCandidate {
                light: index,
                priority: size_on_screen(gpu),
                needs_cube: !matches!(light.shape, LocalLightShape::Spot(_)),
            })
            .collect();
        let mut tiles = Vec::new();
        append_shadow_tiles(
            &mut tiles,
            &candidates,
            max_lights,
            MAX_LOCAL_SHADOWS,
            self.atlas_resolution,
        );
        for tile in tiles {
            let light = sorted[tile.light as usize];
            let gpu = &mut self.lights[tile.light as usize];
            if tile.face == 0 {
                gpu.spot_params[3] = self.shadow_views.len() as f32;
            }
            self.shadow_views.push(LocalShadowView {
                view_projection: shadow_view_projection(light, gpu, &tile),
                tile,
                leaves_out_light_sources: light.source_area_m2 > 0.0,
            });
        }
    }

    fn choose_beams(&mut self, sorted: &[&LocalLight], camera: &Camera, fog: &VolumetricSettings) {
        if !fog.enabled || !fog.spot_beams_enabled {
            return;
        }
        let view = ClusterView::of_camera(camera);
        self.beams = (0..)
            .zip(sorted.iter().zip(&self.spheres))
            .filter(|(_, (light, sphere))| {
                matches!(light.shape, LocalLightShape::Spot(_))
                    && light.volumetric_scale > 0.0
                    && sphere.is_in_view(&view)
            })
            .map(|(index, _)| index)
            .collect();
        let size = |&beam: &u32| size_on_screen(&self.lights[beam as usize]);
        self.beams.sort_by(|a, b| size(b).total_cmp(&size(a)));
        self.beams
            .truncate(MAX_BEAMS.min(fog.beam_max_lights as usize));
        for &beam in &self.beams {
            self.lights[beam as usize].radiance_and_type[3] = LOCAL_LIGHT_SPOT_BEAM;
        }
    }

    /// The part of the atlas that belongs to each view.
    pub fn shadows(&self) -> Vec<GpuLocalShadow> {
        let share = |texels: u32| texels as f32 / self.atlas_resolution as f32;
        self.shadow_views
            .iter()
            .map(
                |LocalShadowView {
                     view_projection,
                     tile,
                     ..
                 }| GpuLocalShadow {
                    camera_relative_view_proj: columns(view_projection),
                    atlas_rect: [
                        share(tile.x),
                        share(tile.y),
                        share(tile.size),
                        share(tile.size),
                    ],
                },
            )
            .collect()
    }

    /// The side of the shadow atlas that this frame needs.
    pub fn atlas_resolution(&self) -> Option<u32> {
        (!self.shadow_views.is_empty()).then_some(self.atlas_resolution)
    }

    pub fn fill_clusters(&self, camera: &Camera, clusters: &mut Clusters) {
        clusters.build(&ClusterView::of_camera(camera), &self.spheres);
    }

    /// `clusters` are those of `fill_clusters`; the decals have clusters of the same shape.
    pub fn fill_globals(&self, globals: &mut GpuSceneGlobals, clusters: &Clusters) {
        let grid = clusters.grid();
        globals.cluster_tiles_x = grid.tiles_x;
        globals.cluster_tiles_y = grid.tiles_y;
        globals.cluster_slices = grid.slices;
        globals.cluster_z_params = [clusters.z_scale, clusters.z_bias, 0.0, 0.0];
        globals.local_light_count = self.lights.len() as u32;
        globals.first_light_with_source = self.order.first_with_source;
        globals.first_rect_light = self.order.first_rect;
        if let Some(light) = self.toon_key_light {
            globals.toon_key_light_index = light;
        }
        if let Some(resolution) = self.atlas_resolution() {
            globals.local_shadow_count = self.shadow_views.len() as u32;
            globals.local_shadow_atlas_texel = 1.0 / resolution as f32;
        }
    }
}

/// Larger for a light that reaches farther and is nearer to the camera.
fn size_on_screen(light: &GpuLocalLight) -> f32 {
    let [x, y, z, range_m] = light.position_and_range;
    range_m / Vec3::new(x, y, z).length().max(0.5)
}

fn shadow_view_projection(light: &LocalLight, gpu: &GpuLocalLight, tile: &ShadowTile) -> Mat4 {
    let position = Vec4::from(gpu.position_and_range).xyz();
    let range_m = gpu.position_and_range[3];
    let near_m = math::max(0.05, range_m * 0.002);
    let looks_at_square =
        |fov_y_radians: f32| Mat4::perspective_rh(fov_y_radians, 1.0, near_m, range_m);
    let LocalLightShape::Spot(spot) = &light.shape else {
        // The faces overlap, so that a soft edge can be read across the border of a tile.
        let half_slope = 1.0 + 2.0 * POINT_SHADOW_GUARD_TEXELS / tile.size.max(8) as f32;
        let face = cube_face_view(tile.face, position);
        return looks_at_square(2.0 * half_slope.atan()) * face;
    };
    let direction = Vec4::from(gpu.direction_and_cos_outer).xyz();
    let up = if direction.y.abs() > 0.99 {
        -Vec3::FORWARD
    } else {
        Vec3::UP
    };
    let fov_y = 2.0 * spot.outer_cone_radians + 2.0_f32.to_radians();
    looks_at_square(fov_y.min(176.0_f32.to_radians())) * Mat4::look_to_rh(position, direction, up)
}
