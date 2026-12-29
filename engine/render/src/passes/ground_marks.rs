//! The map of what feet and bodies pressed into the ground around the camera. It is drawn from the marks of the scene
//! and can be drawn anew from them at any time.

use plana_core::error::Result;
use plana_core::math::{Vec2, WorldPosition};
use plana_rhi::wgpu;
use plana_rhi::{
    Gpu, OWN_GROUP, RenderPipeline, RenderRecipe, ShaderEntry, StorageBuffer, TargetTexture,
};

use super::color_attachment;
use crate::gpu_types::{
    GROUND_MARK_CELL_M, GROUND_MARK_CELLS, GpuGroundMark, GpuSceneGlobals, MARK_SHAPE_LEFT_FOOT,
    MARK_SHAPE_RIGHT_FOOT, MARK_SHAPE_ROUND,
};
use crate::scene::RenderScene;
use crate::soft_ground::{GroundMark, GroundMarks as SceneMarks, MarkShape};

const MARKS_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;
const HEIGHTS_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::R16Float;
const WIDTH_M: f32 = GROUND_MARK_CELLS as f32 * GROUND_MARK_CELL_M;

pub struct GroundMarks {
    pipeline: RenderPipeline,
    stamps: StorageBuffer<GpuGroundMark>,
    /// Made with the first mark.
    maps: Option<[TargetTexture; 2]>,
    drawn: Option<DrawnMarks>,
}

/// What the map shows.
struct DrawnMarks {
    /// The world position of the first cell, at the height that the heights in the map count from.
    corner: WorldPosition,
    /// The snow that had fallen when the map was begun.
    first_fallen_m: f32,
    /// What fell since then.
    fallen_m: f32,
    count: u64,
    newest: GroundMark,
}

fn corner_around(center: WorldPosition) -> WorldPosition {
    const CELL_M: f64 = GROUND_MARK_CELL_M as f64;
    let snap =
        |value: f64| ((value / CELL_M).floor() - 0.5 * f64::from(GROUND_MARK_CELLS)) * CELL_M;
    WorldPosition::new(snap(center.x), center.y.floor(), snap(center.z))
}

/// Overlapping marks keep the larger value.
fn keep_larger(format: wgpu::TextureFormat) -> wgpu::ColorTargetState {
    let larger = wgpu::BlendComponent {
        src_factor: wgpu::BlendFactor::One,
        dst_factor: wgpu::BlendFactor::One,
        operation: wgpu::BlendOperation::Max,
    };
    wgpu::ColorTargetState {
        format,
        blend: Some(wgpu::BlendState {
            color: larger,
            alpha: larger,
        }),
        write_mask: wgpu::ColorWrites::ALL,
    }
}

impl DrawnMarks {
    /// Whether new marks can be added to what is drawn.
    fn goes_on(&self, scene: &SceneMarks, fallen_snow_m: f32, camera: WorldPosition) -> bool {
        const MOST_OFF_CENTER_M: f32 = 5.0;
        const MOST_ABOVE_M: f64 = 20.0;
        /// Else small numbers lose their last digits, and marks that are full stay in the map.
        const MOST_FALLEN_M: f32 = 0.1;
        let half = f64::from(0.5 * WIDTH_M);
        let off_center = Vec2::new(
            (camera.x - self.corner.x - half) as f32,
            (camera.z - self.corner.z - half) as f32,
        );
        let fallen_m = fallen_snow_m - self.first_fallen_m;
        let first = scene.made_count - scene.marks.len() as u64;
        let newest = self.count.checked_sub(first + 1);
        let newest = newest.and_then(|index| scene.marks.get(index as usize));
        off_center.abs().max_element() < MOST_OFF_CENTER_M
            && (camera.y - self.corner.y).abs() < MOST_ABOVE_M
            && (0.0..MOST_FALLEN_M).contains(&fallen_m)
            && newest == Some(&self.newest)
    }

    fn stamp_of(&self, mark: &GroundMark) -> Option<GpuGroundMark> {
        let center = mark.center.offset_from(self.corner).as_vec3();
        let reach_m = mark.half_along_m.length() + mark.half_width_m + 0.3;
        let is_inside = |along: f32| along > -reach_m && along < WIDTH_M + reach_m;
        (is_inside(center.x) && is_inside(center.z)).then(|| GpuGroundMark {
            center_m: [center.x, center.z],
            half_along_m: mark.half_along_m.to_array(),
            half_width_m: mark.half_width_m,
            height_m: center.y,
            snow_depth_m: mark.snow_depth_m,
            mud_depth_m: mark.mud_depth_m,
            fallen_snow_m: mark.fallen_snow_m - self.first_fallen_m,
            shape: match mark.shape {
                MarkShape::LeftFoot => MARK_SHAPE_LEFT_FOOT,
                MarkShape::RightFoot => MARK_SHAPE_RIGHT_FOOT,
                MarkShape::Round => MARK_SHAPE_ROUND,
            },
            ..Default::default()
        })
    }
}

impl GroundMarks {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            pipeline: gpu.render_pipeline(&RenderRecipe {
                vertex: ShaderEntry::new("GroundMarkStamps", "VertexMain"),
                targets: &[
                    Some(keep_larger(MARKS_FORMAT)),
                    Some(keep_larger(HEIGHTS_FORMAT)),
                ],
                primitive: wgpu::PrimitiveState {
                    topology: wgpu::PrimitiveTopology::TriangleStrip,
                    ..Default::default()
                },
                ..RenderRecipe::fullscreen("GroundMarkStamps", "FragmentMain")
            })?,
            stamps: StorageBuffer::new(gpu, "ground marks"),
            maps: None,
            drawn: None,
        })
    }

    /// The marks, and the heights of the ground they are in.
    pub fn maps(&self) -> [Option<&wgpu::TextureView>; 2] {
        let maps = self.maps.as_ref();
        [0, 1].map(|map| Some(&maps?[map].read_view))
    }

    /// Adds the marks that are new since the last frame.
    pub fn record(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        scene: &RenderScene,
        camera: WorldPosition,
    ) -> Result<()> {
        let marks = &scene.ground_marks;
        let Some(&newest) = marks.marks.last() else {
            self.drawn = None;
            return Ok(());
        };
        let fallen_snow_m = scene.weather.fallen_snow_m;
        let goes_on = |drawn: &DrawnMarks| drawn.goes_on(marks, fallen_snow_m, camera);
        let last = self.drawn.take().filter(goes_on);
        let is_anew = last.is_none();
        let mut drawn = last.unwrap_or_else(|| DrawnMarks {
            corner: corner_around(camera),
            first_fallen_m: fallen_snow_m,
            fallen_m: 0.0,
            count: 0,
            newest,
        });
        let new_count = (marks.made_count - drawn.count).min(marks.marks.len() as u64) as usize;
        let new = &marks.marks[marks.marks.len() - new_count..];
        let stamps: Vec<_> = new.iter().filter_map(|mark| drawn.stamp_of(mark)).collect();
        drawn.fallen_m = fallen_snow_m - drawn.first_fallen_m;
        drawn.count = marks.made_count;
        drawn.newest = newest;
        self.drawn = Some(drawn);
        if !is_anew && stamps.is_empty() {
            return Ok(());
        }

        let [marks, heights] = self.maps.get_or_insert_with(|| {
            let size = (GROUND_MARK_CELLS, GROUND_MARK_CELLS);
            [
                gpu.target("ground marks", size, MARKS_FORMAT),
                gpu.target("ground mark heights", size, HEIGHTS_FORMAT),
            ]
        });
        const FAR_BELOW_M: f64 = -1.0e4;
        let far_below = wgpu::Color {
            r: FAR_BELOW_M,
            ..wgpu::Color::TRANSPARENT
        };
        let targets = [
            (&marks.view, wgpu::Color::TRANSPARENT),
            (&heights.view, far_below),
        ];
        let targets =
            targets.map(|(view, empty)| Some(color_attachment(view, is_anew.then_some(empty))));
        self.stamps.write(gpu, &stamps);
        let own = [("Mark", (&self.stamps.buffer).into())];
        let own = self.pipeline.bind(gpu, &own)?;
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("ground marks"),
            color_attachments: &targets,
            ..Default::default()
        });
        if !stamps.is_empty() {
            pass.set_pipeline(&self.pipeline.pipeline);
            pass.set_bind_group(OWN_GROUP, &own, &[]);
            pass.draw(0..4, 0..stamps.len() as u32);
        }
        Ok(())
    }

    pub fn fill(&self, globals: &mut GpuSceneGlobals, camera: WorldPosition) {
        if let Some(drawn) = &self.drawn {
            let corner = drawn.corner.offset_from(camera).as_vec3();
            globals.has_ground_marks = 1;
            globals.ground_mark_corner = [corner.x, corner.z];
            globals.ground_mark_base_y = corner.y;
            globals.fallen_snow_m = drawn.fallen_m;
        }
    }
}
