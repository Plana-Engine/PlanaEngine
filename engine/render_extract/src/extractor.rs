//! Puts the parts of the scene together, one frame after another.

use std::collections::BTreeSet;
use std::rc::Rc;
use std::sync::Arc;

use plana_asset::asset_manager::AssetManager;
use plana_core::files::Files;
use plana_core::math::{Vec4, WorldPosition};
use plana_core::string_id::StringId;
use plana_render::camera::Camera as RenderCamera;
use plana_render::scene::{
    DebugLine, GiGrid, LightGlow, LocalLight, MaterialOverrides, ObjectShape, RenderScene,
    SceneObject,
};
use plana_world::SystemParam;
use plana_world::components::RenderExtractKey;
use plana_world::debug_draw::{DebugDraw, DebugDrawParams, LineStyle};
use plana_world::draw_pose::DrawnCamera;
use plana_world::light_units::exposure_from_ev100;
use plana_world::player_settings::GraphicsSettings;
use plana_world::world::Service;
use plana_world::world::params::{Res, SrvMut};

use crate::camera::{Lenses, SceneToon};
use crate::color_lut::ColorLutCache;
use crate::decals_and_probes::DecalsAndProbes;
use crate::frame::{AssetAccess, Frame, MeshDetail, Problems};
use crate::ground::GroundMeshes;
use crate::ground_cover::Covers;
use crate::lights::{LightSourceMeshes, Lights, SourceReader, apply_shadow_tuning};
use crate::meshes::{NamedMeshes, ObjectMaker, RigidMeshes, extract_debug_meshes};
use crate::motion_history::MotionHistory;
use crate::on_ground::OnGround;
use crate::particles::{ParticleInstances, extract_particles};
use crate::render_tuning::RenderTuning;
use crate::skinned_meshes::SkinnedMeshes;
use crate::sky::Sky;
use crate::soft_ground::{DrawnMarks, SoftGround};
use crate::viewer_camera::ViewerCamera;
use crate::water::Water;
use plana_core::asset_path::ColorLutPath;
use plana_core::sections;

/// What a picture knows of the one before it.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum HistoryUse {
    /// The next picture continues from this one.
    Record,
    /// It is drawn beside the pictures of the game, which continue as if it was not.
    #[default]
    Read,
    /// Nothing moved: one scene can be drawn over several frames without a smear.
    Ignore,
}

/// Asks for the scene of one frame.
#[derive(Clone, Debug, Default)]
pub struct FrameRequest {
    /// Of the picture, width by height; none keeps the default.
    pub aspect_ratio: Option<f32>,
    pub history: HistoryUse,
    /// Whether debug lines of one frame are gone after it.
    pub ages_debug_lines: bool,
    /// Else what is not loaded yet is missing in the scene.
    pub wait_for_assets: bool,
    pub material_overrides: Arc<MaterialOverrides>,
    /// How often content on disk was replaced so far.
    pub changed_files: u64,
    /// Beside what the world shows. They stand still.
    pub more_objects: Vec<SceneObject>,
    /// These lights and glows too, as they are for a camera exposure of 1.
    pub far_lights: Vec<LocalLight>,
    pub light_glows: Vec<LightGlow>,
    pub coming_meshes: Vec<StringId>,
    /// Those that the world still shows stay all the same.
    pub gone_meshes: Vec<StringId>,
    /// Since the last picture; none means a tick.
    pub delta_sec: Option<f32>,
}

/// Makes a scene out of the world in the frame after a `request`.
pub struct RenderExtractor {
    pub viewer_camera: ViewerCamera,
    pub motion_history: MotionHistory,
    assets: Arc<AssetManager>,
    files: Rc<dyn Files>,
    request: Option<FrameRequest>,
    scene: Option<RenderScene>,
    problems: Problems,
    color_lut: ColorLutCache,
    light_sources: LightSourceMeshes,
    on_ground: OnGround,
    named_meshes: NamedMeshes,
    drawn_marks: DrawnMarks,
    drawn_water_tick: u64,
    /// Empty, with the memory of an earlier scene.
    spare_objects: Vec<SceneObject>,
}

fn keep_what_is_shown(scene: &mut RenderScene) {
    if scene.gone_meshes.is_empty() {
        return;
    }
    let mut gone: BTreeSet<StringId> = scene.gone_meshes.drain(..).collect();
    for object in &scene.objects {
        if let ObjectShape::Cooked(mesh) = object.shape {
            gone.remove(&mesh);
        }
    }
    gone.retain(|mesh| !scene.coming_meshes.contains(mesh));
    scene.gone_meshes.extend(gone);
}

impl RenderExtractor {
    pub fn new(assets: Arc<AssetManager>, files: Rc<dyn Files>) -> Self {
        Self {
            viewer_camera: ViewerCamera::default(),
            motion_history: MotionHistory::default(),
            assets,
            files,
            request: None,
            scene: None,
            problems: Problems::default(),
            color_lut: ColorLutCache::default(),
            light_sources: LightSourceMeshes::default(),
            on_ground: OnGround::default(),
            named_meshes: NamedMeshes::default(),
            drawn_marks: DrawnMarks::default(),
            drawn_water_tick: 0,
            spare_objects: Vec::new(),
        }
    }

    pub fn request(&mut self, frame: FrameRequest) {
        self.request = Some(frame);
        self.scene = None;
    }
    /// The scene of the last request, once.
    pub fn take_scene(&mut self) -> Option<RenderScene> {
        self.scene.take()
    }
    /// The file whose colors the camera last had.
    pub fn color_lut_path(&self) -> Option<&ColorLutPath> {
        self.color_lut.path()
    }
    /// After it was drawn, so that the next one goes into the same memory.
    pub fn give_back(&mut self, scene: RenderScene) {
        self.spare_objects = scene.objects;
        self.spare_objects.clear();
    }
}

impl Service for RenderExtractor {
    const SERVICE_NAME: &'static str = "RenderExtractor";
    type Key = RenderExtractKey;
}

/// Everything that a scene is made of.
#[derive(SystemParam)]
pub(crate) struct SceneParts<'w> {
    lenses: Lenses<'w>,
    lights: Lights<'w>,
    decals_and_probes: DecalsAndProbes<'w>,
    particles: Res<'w, ParticleInstances>,
    sky: Sky<'w>,
    toon: SceneToon<'w>,
    ground_meshes: GroundMeshes<'w>,
    covers: Covers<'w>,
    water: Water<'w>,
    soft_ground: SoftGround<'w>,
    rigid_meshes: RigidMeshes<'w>,
    skinned_meshes: SkinnedMeshes<'w>,
    tuning: Res<'w, RenderTuning>,
    graphics: Res<'w, GraphicsSettings>,
}

/// Before the debug lines are drawn, which are left out far away from the view.
pub(crate) fn place_view(
    camera: Res<DrawnCamera>,
    mut extractor: SrvMut<RenderExtractor>,
    mut debug: SrvMut<DebugDraw>,
) {
    if extractor.request.is_none() {
        return;
    }
    let viewer = &mut extractor.viewer_camera;
    debug.view_origin = if viewer.enabled {
        viewer.place(&camera).position
    } else if camera.entity.is_some() {
        camera.pose.position
    } else {
        RenderCamera::default().world_origin
    };
}

pub(crate) fn extract(
    frame: Frame,
    parts: SceneParts,
    debug_params: Res<DebugDrawParams>,
    mut debug: SrvMut<DebugDraw>,
    mut extractor: SrvMut<RenderExtractor>,
) {
    let Some(request) = extractor.request.take() else {
        debug.end_frame();
        return;
    };
    let mut scene = extractor.extract_scene(&request, &frame, &parts, &debug, debug_params.cameras);
    add_debug_lines(&debug, debug_params.world_origin_axes, &mut scene);
    if request.ages_debug_lines {
        debug.end_frame();
    }
    if let Some(delta_sec) = request.delta_sec {
        scene.delta_sec = delta_sec;
    }
    extractor.scene = Some(scene);
}

impl RenderExtractor {
    fn extract_scene(
        &mut self,
        request: &FrameRequest,
        frame: &Frame,
        parts: &SceneParts,
        debug: &DebugDraw,
        shows_cameras: bool,
    ) -> RenderScene {
        let tuning = parts.tuning.at_quality(parts.graphics.quality);
        let sim_tick = frame.time.latest_tick;
        let mut scene = RenderScene {
            wait_for_assets: request.wait_for_assets,
            sim_tick,
            delta_sec: frame.tick.step_sec as f32,
            elapsed_sec: (frame.tick.game_sec + frame.tick.game_delta_sec()) as f32,
            material_overrides: request.material_overrides.clone(),
            objects: std::mem::take(&mut self.spare_objects),
            coming_meshes: request.coming_meshes.iter().copied().collect(),
            gone_meshes: request.gone_meshes.clone(),
            ..RenderScene::default()
        };
        if let Some(aspect_ratio) = request.aspect_ratio {
            scene.camera.aspect_ratio = aspect_ratio;
        }
        let assets = AssetAccess {
            manager: self.assets.clone(),
            wait: request.wait_for_assets,
        };
        self.extract_look(request, frame, parts, &tuning, &mut scene);
        let exposure = scene.camera_exposure;

        parts.lights.extract_sun(frame, exposure, &mut scene);
        apply_shadow_tuning(&tuning, &mut scene);
        let sources = SourceReader {
            assets: &assets,
            loaded: &mut self.light_sources,
            problems: &mut self.problems,
        };
        let light_sources = parts
            .lights
            .extract_local(frame, sources, exposure, &mut scene);
        let far_lights = request.far_lights.iter().cloned();
        scene.far_lights = far_lights
            .map(|light| LocalLight {
                intensity: light.intensity * exposure,
                ..light
            })
            .collect();
        let glows = request.light_glows.iter();
        scene.light_glows = glows
            .map(|glow| LightGlow {
                intensity: glow.intensity * exposure,
                ..*glow
            })
            .collect();
        scene.decal_settings.max_decals = tuning.max_decals;
        parts.decals_and_probes.extract(frame, &mut scene);
        scene.gi_grids = GiGrid::OF_GAMES.to_vec();
        extract_particles(&parts.particles, exposure, &mut scene);
        let drawn_tick = &mut self.drawn_water_tick;
        parts
            .water
            .extract_contacts(request.history, drawn_tick, &mut scene);
        parts.sky.extract(frame, &mut scene);
        parts
            .soft_ground
            .extract(frame, &mut self.drawn_marks, &mut scene);

        let mut no_history = MotionHistory::default();
        let motion = match request.history {
            HistoryUse::Record | HistoryUse::Read => &mut self.motion_history,
            HistoryUse::Ignore => &mut no_history,
        };
        motion.begin(request.history == HistoryUse::Record);
        scene.objects.reserve(motion.previous_object_count());
        let mut make = ObjectMaker {
            assets: &assets,
            detail: MeshDetail::new(&tuning),
            problems: &mut self.problems,
            motion,
            scene: &mut scene,
        };
        let (meshes, covers) = (&parts.ground_meshes, &parts.covers);
        let on_ground = sections::time("extract.ground", || {
            self.on_ground.follow(meshes, covers, &assets, make.scene)
        });
        let names = &mut self.named_meshes;
        let rigid = &parts.rigid_meshes;
        sections::time("extract.meshes", || {
            rigid.extract(frame, &light_sources, on_ground, names, &mut make);
        });
        rigid.extract_coming_pieces(&mut make);
        for object in &request.more_objects {
            make.scene.objects.push(SceneObject {
                lod_distance_scale: make.detail.lod_distance_scale,
                forced_lod: make.detail.forced_lod,
                ..object.clone()
            });
        }
        parts.water.extract_river_banks(frame, make.scene);
        parts.water.extract_sea(frame, &mut make);
        let face = parts.toon.get().face;
        parts.skinned_meshes.extract(frame, &face, &mut make);
        if shows_cameras && (!frame.time.scene_started || self.viewer_camera.enabled) {
            rigid.extract_camera_previews(frame, &mut make);
        }
        extract_debug_meshes(debug, &mut make);
        make.motion.commit();
        sections::time("extract.sort_out", || keep_what_is_shown(&mut scene));
        scene
    }

    /// The camera, and all that makes the look of the picture.
    fn extract_look(
        &mut self,
        request: &FrameRequest,
        frame: &Frame,
        parts: &SceneParts,
        tuning: &RenderTuning,
        scene: &mut RenderScene,
    ) {
        tuning.apply_to(&mut scene.post_process);
        let mut look = parts.lenses.extract_camera(&frame.camera, scene);
        if self.viewer_camera.enabled {
            self.viewer_camera.place(&frame.camera);
            self.viewer_camera.show(scene);
        }
        parts.lenses.blend_volumes(frame, scene, &mut look);
        if self.viewer_camera.enabled {
            ViewerCamera::adjust_look(&mut look);
        }
        look.apply_to(&mut scene.post_process);
        let grading = &mut scene.post_process.color_grading;
        if grading.enabled
            && let Some(path) = &look.lut_path
        {
            let files = self.files.as_ref();
            grading.lut = self.color_lut.read(files, path, request.changed_files);
        }
        scene.camera_exposure = exposure_from_ev100(scene.post_process.camera_exposure_ev100);
        scene.toon = parts.toon.get().to_settings();
    }
}

fn add_debug_lines(debug: &DebugDraw, shows_axes: bool, scene: &mut RenderScene) {
    let mut axes = DebugDraw::default();
    if shows_axes && !scene.objects.is_empty() {
        let above_ground = WorldPosition::new(0.0, 0.05, 0.0);
        axes.world_axes(above_ground, 1.5, LineStyle::color(Vec4::splat(1.0)));
    }
    let camera = scene.camera.world_origin;
    let lines = axes.lines().iter().chain(debug.lines());
    scene.debug_lines.extend(lines.map(|line| DebugLine {
        start: line.start.offset_from(camera).as_vec3(),
        end: line.end.offset_from(camera).as_vec3(),
        color: line.style.color,
        depth_test: line.style.depth_test,
    }));
}
