//! Reflection probes: rooms get the light and the reflections of a cube map that is captured in their middle.

use plana_core::error::Result;
use plana_core::math::{Mat4, Vec3, perspective};
use plana_rhi::wgpu;
use plana_rhi::{
    BindResource, Gpu, GroupLayout, RenderPipeline, RenderRecipe, StorageBuffer, TargetTexture,
};

use super::sky_light::{
    Cube, CubeFaces, IRRADIANCE_TEXELS, LIGHT_FORMAT, PREFILTERED_MIPS, SkyLight, light_source_mips,
};
use super::surfaces::{SurfaceDraws, Surfaces};
use super::{SharedGroups, color_attachment, draw_fullscreen};
use crate::camera::cube_face_view;
use crate::draw_lists::DrawList;
use crate::frustum::Frustum;
use crate::gpu_types::{
    GpuLocalLight, GpuReflectionProbe, GpuSceneGlobals, IblBakeMode, IblBakePushConstants,
    PbrPushConstants, ReflectionProbeCapturePushConstants, ReflectionProbeCaptureStep, columns,
};
use crate::passes::culling::CullView;
use crate::reflection_probes::{AroundProbes, MAX_REFLECTION_PROBES, ProbeSchedule};
use crate::scene::{ReflectionProbe, RenderScene};
use crate::settings::VisualizationMode;
use crate::surface_pipelines::{
    DEPTH_FORMAT, HDR_FORMAT, SurfaceUse, VELOCITY_FORMAT, depth_state,
};

const FACES: usize = 6;

/// The cubes of all probes, one behind the other.
struct ProbeCubes {
    probes: Vec<CubeFaces>,
    view: wgpu::TextureView,
}

impl ProbeCubes {
    fn new(gpu: &Gpu, label: &str, texels: u32, mips: u32) -> Self {
        let cubes = MAX_REFLECTION_PROBES as u32;
        let texture = CubeFaces::texture(gpu, label, texels, mips, cubes);
        Self {
            probes: (0..cubes)
                .map(|cube| CubeFaces::of_cube(&texture, cube))
                .collect(),
            view: texture.create_view(&wgpu::TextureViewDescriptor {
                dimension: Some(wgpu::TextureViewDimension::CubeArray),
                ..Default::default()
            }),
        }
    }
}

struct Targets {
    texels: u32,
    color: TargetTexture,
    velocity: TargetTexture,
    depth: TargetTexture,
    captured: Cube,
    /// The captured cube with mips, which the light is gathered from.
    source: Cube,
    irradiance: ProbeCubes,
    prefiltered: ProbeCubes,
}

impl Targets {
    fn new(gpu: &Gpu, texels: u32) -> Self {
        let size = (texels, texels);
        let source_mips = light_source_mips(texels);
        Self {
            texels,
            color: gpu.target("probe face color", size, HDR_FORMAT),
            velocity: gpu.target("probe face velocity", size, VELOCITY_FORMAT),
            depth: gpu.target("probe face depth", size, DEPTH_FORMAT),
            captured: Cube::new(gpu, "captured probe", texels, 1),
            source: Cube::new(gpu, "light around probe", texels, source_mips),
            irradiance: ProbeCubes::new(gpu, "probe irradiance", IRRADIANCE_TEXELS, 1),
            prefiltered: ProbeCubes::new(gpu, "probe prefiltered", texels / 2, PREFILTERED_MIPS),
        }
    }
}

/// The capture of a frame.
struct Capture {
    slot: usize,
    /// Relative to the camera.
    center: Vec3,
    near_m: f32,
    far_m: f32,
    /// Slightly more than 1, as the faces overlap by a texel.
    half_slope: f32,
}

impl Capture {
    fn view_projection(&self, face: u32, eye: Vec3) -> Mat4 {
        let fov_y_radians = 2.0 * self.half_slope.atan();
        perspective(fov_y_radians, 1.0, self.near_m, self.far_m) * cube_face_view(face, eye)
    }

    /// `globals`: those of the frame, without what only its own view has.
    fn face_globals(&self, globals: &GpuSceneGlobals, texels: u32, face: u32) -> GpuSceneGlobals {
        let view_projection = columns(&self.view_projection(face, self.center));
        let size = texels as f32;
        GpuSceneGlobals {
            camera_relative_view_proj: view_projection,
            unjittered_view_proj: view_projection,
            previous_unjittered_view_proj: view_projection,
            inverse_view_proj: columns(&self.view_projection(face, Vec3::ZERO).inverse()),
            camera_relative_view: columns(&cube_face_view(face, self.center)),
            viewport_size_and_inverse: [size, size, 1.0 / size, 1.0 / size],
            camera_params: [self.near_m, self.far_m, self.half_slope, 1.0],
            camera_orthographic: 0,
            view_mode: VisualizationMode::Lit,
            material_mip_bias: 0.0,
            light_source_share: 0.0,
            cluster_tiles_x: 0,
            shading_eye_position: self.center.extend(0.0).to_array(),
            ..*globals
        }
    }
}

/// How many probes light the picture, and how many captures were made so far.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ReflectionProbeCounts {
    pub in_use: u32,
    pub captures: u32,
}

pub struct ReflectionProbes {
    surfaces: RenderPipeline,
    /// Copies a face into the cube, and makes the mips.
    copy: RenderPipeline,
    probes: StorageBuffer<GpuReflectionProbe>,
    globals: [StorageBuffer<GpuSceneGlobals>; FACES],
    lights: StorageBuffer<GpuLocalLight>,
    schedule: ProbeSchedule,
    targets: Option<Targets>,
    capture: Option<Capture>,
    in_use: u32,
    has_said_no_room: bool,
}

/// What a capture is drawn with.
pub struct CaptureInputs<'a> {
    pub shared: &'a SharedGroups,
    /// The layout of the group with the scene, and what the frame has in it.
    pub scene_layout: &'a GroupLayout,
    pub of_scene: &'a [(&'a str, BindResource<'a>)],
    pub surfaces: &'a Surfaces,
    pub draws: &'a SurfaceDraws<'a>,
    pub sky_light: &'a SkyLight,
    pub sample_count: u32,
}

impl ReflectionProbes {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            // The faces have no depth from before.
            surfaces: gpu.render_pipeline(&RenderRecipe {
                depth: Some(depth_state(true)),
                ..SurfaceUse::Lit.recipe(&"PbrLit".into())
            })?,
            copy: gpu.render_pipeline(&RenderRecipe {
                targets: &[Some(LIGHT_FORMAT.into())],
                ..RenderRecipe::fullscreen("ReflectionProbeCapture", "FragmentMain")
            })?,
            probes: StorageBuffer::new(gpu, "reflection probes"),
            globals: std::array::from_fn(|_| StorageBuffer::new(gpu, "globals of a probe face")),
            lights: StorageBuffer::new(gpu, "local lights around a probe"),
            schedule: ProbeSchedule::default(),
            targets: None,
            capture: None,
            in_use: 0,
            has_said_no_room: false,
        })
    }

    pub fn counts(&self) -> ReflectionProbeCounts {
        ReflectionProbeCounts {
            in_use: self.in_use,
            captures: self.schedule.captures_done(),
        }
    }

    pub fn forget(&mut self) {
        self.schedule = ProbeSchedule::default();
        self.has_said_no_room = false;
    }

    pub fn recapture(&mut self) {
        self.schedule.recapture();
    }

    /// The probe that is captured in the frame that starts now.
    pub fn next<'a>(&self, scene: &'a RenderScene) -> Option<&'a ReflectionProbe> {
        let is_measured = scene.left_out.is_some();
        self.schedule
            .next(&scene.reflection_probes)
            .filter(|_| !is_measured)
    }

    /// Whether this frame draws what is around a probe. Known after `prepare`.
    pub fn is_capturing(&self) -> bool {
        self.capture.is_some()
    }

    /// Fills in the probes. `globals` are finished but for what only the view of the frame has, and `lights` are those
    /// with the shadows around the probe that is captured.
    pub fn prepare(
        &mut self,
        gpu: &Gpu,
        scene: &RenderScene,
        around: &AroundProbes,
        lights: &[GpuLocalLight],
        globals: &mut GpuSceneGlobals,
    ) {
        self.capture = None;
        self.in_use = 0;
        self.report_no_room(scene.reflection_probes.len());
        if scene.reflection_probes.is_empty() {
            return;
        }
        let texels = scene
            .post_process
            .reflection_probe_resolution
            .clamp(16, 1024);
        if self
            .targets
            .as_ref()
            .is_none_or(|targets| targets.texels != texels)
        {
            self.targets = Some(Targets::new(gpu, texels));
            self.schedule.forget_captures();
        }
        let plan = self.schedule.plan(scene, around);
        let camera = &scene.camera;
        let center = |index: usize| {
            let position = scene.reflection_probes[index].position;
            position.offset_from(camera.world_origin).as_vec3()
        };
        if let Some((index, slot)) = plan.capture {
            let capture = Capture {
                slot,
                center: center(index),
                near_m: 0.05,
                far_m: camera.far_plane_m.max(100.0),
                half_slope: 1.0 + 2.0 / texels as f32,
            };
            for (face, buffer) in (0..).zip(&mut self.globals) {
                buffer.write(gpu, &[capture.face_globals(globals, texels, face)]);
            }
            self.lights.write(gpu, lights);
            self.capture = Some(capture);
        }
        let ev100 = scene.post_process.camera_exposure_ev100;
        let probes = plan.in_use.iter().map(|probe| {
            let ReflectionProbe {
                half_extents_m,
                blend_distance_m,
                ..
            } = scene.reflection_probes[probe.index];
            let blend_distance_m = blend_distance_m.max(0.01);
            let exposure_change = (probe.captured_ev100 - ev100).exp2();
            GpuReflectionProbe {
                center_and_blend_distance: center(probe.index).extend(blend_distance_m).to_array(),
                half_extents: half_extents_m.extend(exposure_change).to_array(),
                cube_index: probe.slot as u32,
                padding0: [0; 3],
            }
        });
        let probes: Vec<_> = probes.collect();
        self.probes.write(gpu, &probes);
        self.in_use = probes.len() as u32;
        globals.reflection_probe_count = self.in_use;
    }

    fn report_no_room(&mut self, probe_count: usize) {
        let has_no_room = probe_count > MAX_REFLECTION_PROBES;
        if has_no_room && !self.has_said_no_room {
            log::warn!(
                "The scene has {probe_count} reflection probes; only the {MAX_REFLECTION_PROBES} nearest to the camera \
                 light it at a time"
            );
        }
        self.has_said_no_room = has_no_room;
    }

    /// Of the group with the scene.
    pub fn table(&self) -> (&'static str, BindResource<'_>) {
        ("ReflectionProbes", (&self.probes.buffer).into())
    }

    /// Of the group with the lighting.
    pub fn light(&self) -> [(&'static str, BindResource<'_>); 2] {
        let view = |cubes: fn(&Targets) -> &ProbeCubes| {
            self.targets.as_ref().map(|targets| &cubes(targets).view)
        };
        [
            (
                "ProbeIrradianceCubes",
                view(|targets| &targets.irradiance).into(),
            ),
            (
                "ProbePrefilteredCubes",
                view(|targets| &targets.prefiltered).into(),
            ),
        ]
    }

    /// What the faces of the capture see.
    pub fn cull_views(&self) -> impl Iterator<Item = CullView> {
        self.capture.iter().flat_map(|capture| {
            (0..FACES as u32).map(|face| CullView {
                list: DrawList::ProbeFace(face),
                frustum: Frustum::new(&capture.view_projection(face, capture.center)),
                leaves_out_light_sources: false,
            })
        })
    }

    /// Draws the capture of this frame, if it has one, and gathers the light from it.
    pub fn record(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        inputs: &CaptureInputs<'_>,
    ) -> Result<()> {
        let (Some(capture), Some(targets)) = (&self.capture, &self.targets) else {
            return Ok(());
        };
        for (face, globals) in (0..).zip(&self.globals) {
            self.draw_face(gpu, encoder, inputs, targets, face, globals)?;
            let constants = ReflectionProbeCapturePushConstants {
                face_view_proj: columns(&capture.view_projection(face, Vec3::ZERO)),
                step: ReflectionProbeCaptureStep::CopyFace,
                face_index: face,
                target_dimension: targets.texels,
                padding0: [0; 1],
            };
            let source = [
                ("Source", (&targets.color.read_view).into()),
                ("SourceCube", BindResource::Nothing),
            ];
            let group = self.copy.bind(gpu, &source)?;
            let target = targets.captured.faces.face(0, face);
            draw_fullscreen(encoder, target, &self.copy, &group, &constants);
        }
        self.make_mips(gpu, encoder, targets)?;
        Self::gather_light(gpu, encoder, inputs, targets, capture.slot)
    }

    fn draw_face(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        inputs: &CaptureInputs<'_>,
        targets: &Targets,
        face: u32,
        globals: &StorageBuffer<GpuSceneGlobals>,
    ) -> Result<()> {
        let of_face: Vec<_> = inputs
            .of_scene
            .iter()
            .map(|&(name, resource)| match name {
                "Globals" => (name, (&globals.buffer).into()),
                "LocalLights" => (name, (&self.lights.buffer).into()),
                _ => (name, resource),
            })
            .collect();
        let [table, _, lighting] = &inputs.shared.groups;
        let scene = inputs
            .scene_layout
            .bind(gpu, "scene around probe", &of_face)?;
        let shared = SharedGroups {
            groups: [table.clone(), scene, lighting.clone()],
            rays: None,
        };
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("probe face"),
            color_attachments: &[
                Some(color_attachment(
                    &targets.color.view,
                    Some(wgpu::Color::BLACK),
                )),
                Some(color_attachment(
                    &targets.velocity.view,
                    Some(wgpu::Color::TRANSPARENT),
                )),
            ],
            depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                view: &targets.depth.view,
                depth_ops: Some(wgpu::Operations {
                    load: wgpu::LoadOp::Clear(1.0),
                    store: wgpu::StoreOp::Discard,
                }),
                stencil_ops: Some(wgpu::Operations {
                    load: wgpu::LoadOp::Clear(0),
                    store: wgpu::StoreOp::Discard,
                }),
            }),
            ..Default::default()
        });
        inputs.draws.geometry.set_on(&mut pass);
        shared.set_for_drawing(&mut pass, &self.surfaces);
        let constants = PbrPushConstants::default();
        pass.set_immediates(0, bytemuck::bytes_of(&constants));
        inputs
            .draws
            .culling
            .draw(&mut pass, DrawList::ProbeFace(face));
        inputs.surfaces.draw_sky(&mut pass, &shared, false);
        Ok(())
    }

    fn make_mips(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        targets: &Targets,
    ) -> Result<()> {
        let source = [
            ("Source", BindResource::Nothing),
            ("SourceCube", (&targets.captured.view).into()),
        ];
        let group = self.copy.bind(gpu, &source)?;
        for mip in 0..light_source_mips(targets.texels) {
            for face_index in 0..FACES as u32 {
                let constants = ReflectionProbeCapturePushConstants {
                    step: ReflectionProbeCaptureStep::Downsample,
                    face_index,
                    target_dimension: targets.source.faces.mip_texels(mip),
                    ..Default::default()
                };
                let target = targets.source.faces.face(mip, face_index);
                draw_fullscreen(encoder, target, &self.copy, &group, &constants);
            }
        }
        Ok(())
    }

    fn gather_light(
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        inputs: &CaptureInputs<'_>,
        targets: &Targets,
        slot: usize,
    ) -> Result<()> {
        let irradiance = IblBakePushConstants {
            mode: IblBakeMode::Irradiance,
            sample_count: inputs.sample_count,
            // The room holds lamps and their highlights, as a photo of the sky holds the sun.
            panorama_cube_dimension: targets.texels,
            ..Default::default()
        };
        let source = &targets.source;
        let faces = &targets.irradiance.probes[slot];
        let (sky_light, table) = (inputs.sky_light, &inputs.shared.groups[0]);
        sky_light.gather(gpu, encoder, table, faces, 0, source, irradiance)?;
        let faces = &targets.prefiltered.probes[slot];
        for mip in 0..PREFILTERED_MIPS {
            let roughness = mip as f32 / (PREFILTERED_MIPS - 1) as f32;
            let light = IblBakePushConstants {
                mode: IblBakeMode::Prefilter,
                sun_direction_and_roughness: [0.0, 0.0, 0.0, roughness],
                ..irradiance
            };
            sky_light.gather(gpu, encoder, table, faces, mip, source, light)?;
        }
        Ok(())
    }
}
