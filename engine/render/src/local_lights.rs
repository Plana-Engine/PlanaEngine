//! The point, spot and rectangle lights of a frame, as the shaders read them, and which of them throw shadows.

use plana_core::math::{Mat4, Vec3, Vec4, look_to_mat4, perspective, safe_normalize};

use crate::assets::SlotFinder;
use crate::camera::{Camera, cube_face_view};
use crate::gpu_types::{
    GpuInstanceData, GpuLocalLight, GpuLocalShadow, GpuSceneGlobals, INSTANCE_FLAG_LIGHT_SOURCE,
    LOCAL_LIGHT_POINT, LOCAL_LIGHT_RECT, LOCAL_LIGHT_SPOT, LOCAL_LIGHT_SPOT_BEAM,
    POINT_SHADOW_GUARD_TEXELS, columns,
};
use crate::light_clusters::{ClusterView, Clusters, Sphere};
use crate::local_shadow_atlas::{ShadowCandidate, ShadowTile, append_shadow_tiles};
use crate::reflection_probes::distance_to_box;
use crate::scene::{LocalLight, LocalLightShape, ReflectionProbe, RenderScene};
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
    /// The far lights stand before it.
    pub first_near: u32,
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
            first_near: 0,
        }
    }

    /// Makes room for the far lights of the scene.
    fn stand_after(&mut self, far_count: u32) {
        for place in &mut self.places {
            *place += far_count;
        }
        self.first_near += far_count;
        self.first_with_source += far_count;
        self.first_rect += far_count;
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
    /// The same with the shadows of the lamps around the probe that is captured in this frame.
    pub lights_around_probe: Vec<GpuLocalLight>,
    /// In the space of the view.
    spheres: Vec<Sphere>,
    toon_key_light: Option<u32>,
    pub shadow_views: Vec<LocalShadowView>,
    /// The spot lights whose cones are seen in the fog.
    pub beams: Vec<u32>,
    atlas_resolution: u32,
}

impl LocalLights {
    pub fn of_scene(
        scene: &RenderScene,
        camera: &Camera,
        captured_probe: Option<&ReflectionProbe>,
        slots: &mut SlotFinder<'_>,
    ) -> Self {
        let mut placed = Self {
            order: LightOrder::new(&scene.local_lights),
            lights: Vec::new(),
            lights_around_probe: Vec::new(),
            spheres: Vec::new(),
            toon_key_light: None,
            shadow_views: Vec::new(),
            beams: Vec::new(),
            atlas_resolution: scene.local_light_settings.shadow_atlas_resolution,
        };
        let view = camera.camera_relative_view();
        let shape = ClusterView::of_camera(camera);
        let far = scene.far_lights.iter();
        let mut sorted: Vec<_> = far
            .filter(|light| sphere_of(light, camera, &view).is_in_view(&shape))
            .collect();
        placed.order.stand_after(sorted.len() as u32);
        let near = placed.order.sorted.iter();
        sorted.extend(near.map(|&index| &scene.local_lights[index as usize]));
        for &light in &sorted {
            placed.add(light, camera, &view, slots);
        }
        let max_lights = scene.local_light_settings.max_shadowed_lights;
        let mut tiles = Vec::new();
        let seen = placed.lights_in_view(&sorted, camera);
        let views = placed.place_shadows(&sorted, &mut tiles, &seen, max_lights);
        fill_shadow_views(&mut placed.lights, views);
        if let Some(probe) = captured_probe {
            let around = placed.lights_around(&sorted, camera, probe);
            let is_new =
                |light: &ShadowCandidate| !tiles.iter().any(|tile| tile.light == light.light);
            let around: Vec<_> = around.into_iter().filter(is_new).collect();
            let views = placed.place_shadows(&sorted, &mut tiles, &around, max_lights);
            placed.lights_around_probe.clone_from(&placed.lights);
            fill_shadow_views(&mut placed.lights_around_probe, views);
        }
        // Only the view of the frame has beams.
        placed.choose_beams(&sorted, camera, &scene.volumetrics);
        placed
    }

    fn add(
        &mut self,
        light: &LocalLight,
        camera: &Camera,
        view: &Mat4,
        slots: &mut SlotFinder<'_>,
    ) {
        let position = light.position.offset_from(camera.world_origin).as_vec3();
        let range_m = light.range_m.max(0.01);
        let direction = safe_normalize(light.direction, Vec3::NEG_Z);
        let radiance = light.color * light.intensity.max(0.0);
        let mut gpu = GpuLocalLight {
            position_and_range: position.extend(range_m).to_array(),
            radiance_and_type: radiance.extend(LOCAL_LIGHT_POINT).to_array(),
            direction_and_cos_outer: direction.extend(-1.0).to_array(),
            spot_params: [1.0, 0.5, light.volumetric_scale, -1.0],
            rect_size_and_source: [0.0, 0.0, 0.0, light.source_area_m2],
            ..Default::default()
        };
        let across = light.right - direction * light.right.dot(direction);
        let right = safe_normalize(across, Vec3::X);
        match &light.shape {
            LocalLightShape::Point => {}
            LocalLightShape::Spot(spot) => {
                let cos_outer = spot.outer_cone_radians.cos();
                let cos_inner = spot.inner_cone_radians.cos();
                gpu.radiance_and_type[3] = LOCAL_LIGHT_SPOT;
                gpu.direction_and_cos_outer[3] = cos_outer;
                gpu.spot_params[0] = cos_inner;
                gpu.spot_params[1] = 1.0 / (cos_inner - cos_outer).max(1.0e-4);
                let cookie = slots.texture(spot.cookie_texture.as_ref()).unwrap_or(0.0);
                gpu.cookie_right_and_texture = right.extend(cookie).to_array();
                gpu.ies_profile[0] = slots.texture(spot.light_profile.as_ref()).unwrap_or(0.0);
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
        self.lights.push(gpu);
        self.spheres.push(sphere_of(light, camera, view));
    }

    /// Those with shadows, the ones that are large in the picture first.
    fn lights_in_view(&self, sorted: &[&LocalLight], camera: &Camera) -> Vec<ShadowCandidate> {
        let view = ClusterView::of_camera(camera);
        (0..)
            .zip(sorted)
            .zip(self.lights.iter().zip(&self.spheres))
            .filter(|((_, light), (_, sphere))| light.cast_shadows && sphere.is_in_view(&view))
            .map(|((index, light), (gpu, _))| ShadowCandidate {
                light: index,
                priority: size_on_screen(gpu),
                needs_cube: needs_cube(light),
            })
            .collect()
    }

    /// Those with shadows that shine into the room of a probe. Without a shadow their light would pass through its walls
    /// into the capture.
    fn lights_around(
        &self,
        sorted: &[&LocalLight],
        camera: &Camera,
        probe: &ReflectionProbe,
    ) -> Vec<ShadowCandidate> {
        let center = probe.position.offset_from(camera.world_origin).as_vec3();
        let lights = (0..).zip(sorted).zip(&self.lights);
        lights
            .filter(|((_, light), _)| light.cast_shadows)
            .filter_map(|((index, light), gpu)| {
                let [x, y, z, range_m] = gpu.position_and_range;
                let from_probe = Vec3::new(x, y, z) - center;
                let reaches_room = distance_to_box(from_probe, probe) < range_m;
                reaches_room.then(|| ShadowCandidate {
                    light: index,
                    // Never above zero, so that they take the smallest tiles, which must not come before larger ones.
                    priority: -from_probe.length() / range_m,
                    needs_cube: needs_cube(light),
                })
            })
            .collect()
    }

    /// Gives lights the tiles that are left. Returns the first shadow view of each that got some.
    fn place_shadows(
        &mut self,
        sorted: &[&LocalLight],
        tiles: &mut Vec<ShadowTile>,
        candidates: &[ShadowCandidate],
        max_lights: u32,
    ) -> Vec<(u32, usize)> {
        let resolution = self.atlas_resolution;
        append_shadow_tiles(tiles, candidates, max_lights, MAX_LOCAL_SHADOWS, resolution);
        let mut first_views = Vec::new();
        for tile in &tiles[self.shadow_views.len()..] {
            let light = sorted[tile.light as usize];
            let gpu = &self.lights[tile.light as usize];
            if tile.face == 0 {
                first_views.push((tile.light, self.shadow_views.len()));
            }
            self.shadow_views.push(LocalShadowView {
                view_projection: shadow_view_projection(light, gpu, tile),
                tile: *tile,
                leaves_out_light_sources: light.source_area_m2 > 0.0,
            });
        }
        first_views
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

    /// A light shines on toon characters as the sun does, and some light throws shadows.
    pub fn has_shadowed_key_light(&self) -> bool {
        self.toon_key_light.is_some() && !self.shadow_views.is_empty()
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
        globals.first_near_light = self.order.first_near;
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

/// Around what a light reaches, in the space of the view.
fn sphere_of(light: &LocalLight, camera: &Camera, view: &Mat4) -> Sphere {
    let position = light.position.offset_from(camera.world_origin).as_vec3();
    let radius_m = light.range_m.max(0.01);
    let mut sphere = match &light.shape {
        LocalLightShape::Spot(spot) => {
            let direction = safe_normalize(light.direction, Vec3::NEG_Z);
            Sphere::around_cone(position, direction, radius_m, spot.outer_cone_radians)
        }
        _ => Sphere {
            center: position,
            radius_m,
        },
    };
    sphere.center = view.transform_point3(sphere.center);
    sphere
}

/// Larger for a light that reaches farther and is nearer to the camera.
fn size_on_screen(light: &GpuLocalLight) -> f32 {
    let [x, y, z, range_m] = light.position_and_range;
    range_m / Vec3::new(x, y, z).length().max(0.5)
}

fn needs_cube(light: &LocalLight) -> bool {
    !matches!(light.shape, LocalLightShape::Spot(_))
}

fn fill_shadow_views(lights: &mut [GpuLocalLight], first_views: Vec<(u32, usize)>) {
    for (light, view) in first_views {
        lights[light as usize].spot_params[3] = view as f32;
    }
}

fn shadow_view_projection(light: &LocalLight, gpu: &GpuLocalLight, tile: &ShadowTile) -> Mat4 {
    let position = Vec4::from(gpu.position_and_range).truncate();
    let range_m = gpu.position_and_range[3];
    let near_m = (range_m * 0.002).max(0.05);
    let looks_at_square = |fov_y_radians: f32| perspective(fov_y_radians, 1.0, near_m, range_m);
    let LocalLightShape::Spot(spot) = &light.shape else {
        // The faces overlap, so that a soft edge can be read across the border of a tile.
        let half_slope = 1.0 + 2.0 * POINT_SHADOW_GUARD_TEXELS / tile.size.max(8) as f32;
        let face = cube_face_view(tile.face, position);
        return looks_at_square(2.0 * half_slope.atan()) * face;
    };
    let direction = Vec4::from(gpu.direction_and_cos_outer).truncate();
    let up = if direction.y.abs() > 0.99 {
        Vec3::Z
    } else {
        Vec3::Y
    };
    let fov_y = 2.0 * spot.outer_cone_radians + 2.0_f32.to_radians();
    looks_at_square(fov_y.min(176.0_f32.to_radians())) * look_to_mat4(position, direction, up)
}
