//! The waves that bodies make on water. They live in a square of cells that moves with the camera.

use plana_core::error::Result;
use plana_core::math::{Vec2, Vec3, WorldPosition};
use plana_rhi::wgpu;
use plana_rhi::{BindResource, Gpu, RenderPipeline, RenderRecipe, StorageBuffer, TargetTexture};

use super::draw_fullscreen;
use crate::gpu_types::{
    GpuSceneGlobals, GpuWaterContact, WATER_RIPPLE_CELL_M, WATER_RIPPLE_CELLS,
    WaterRipplesPushConstants,
};
use crate::scene::{WaterContact, WaterStep};

/// The height of the water, how fast it rises, and how it flows below.
const FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;
/// Waves can no longer be seen this long after the last body touched the water.
const LIFE_SEC: f32 = 12.0;
/// Each cell looks at all of them.
const MOST_CONTACTS: usize = 64;

pub struct WaterRipples {
    pipeline: RenderPipeline,
    contacts: StorageBuffer<GpuWaterContact>,
    /// Before the newest step and after it, in turn. Made when something touches water for the first time.
    heights: Option<[TargetTexture; 2]>,
    newest: usize,
    /// The world position of the first cell.
    corner: WorldPosition,
    last_tick: u64,
    life_left_sec: f32,
}

fn corner_around(center: WorldPosition) -> WorldPosition {
    const CELL_M: f64 = WATER_RIPPLE_CELL_M as f64;
    let snap =
        |value: f64| ((value / CELL_M).floor() - 0.5 * f64::from(WATER_RIPPLE_CELLS)) * CELL_M;
    WorldPosition::new(snap(center.x), 0.0, snap(center.z))
}

fn gpu_contact(contact: &WaterContact, corner: WorldPosition) -> GpuWaterContact {
    let origin = WorldPosition::new(corner.x, contact.surface_y, corner.z);
    let center: Vec3 = contact.center.offset_from(origin).as_vec3();
    GpuWaterContact {
        center_and_half_width: center.extend(contact.half_width_m).to_array(),
        moved_and_half_height: contact.moved_m.extend(contact.half_height_m).to_array(),
        flow_mps: [contact.water_velocity_mps.x, contact.water_velocity_mps.z],
        ..Default::default()
    }
}

impl WaterRipples {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            pipeline: gpu.render_pipeline(&RenderRecipe {
                targets: &[Some(FORMAT.into())],
                ..RenderRecipe::fullscreen("WaterRipples", "FragmentMain")
            })?,
            contacts: StorageBuffer::new(gpu, "water contacts"),
            heights: None,
            newest: 0,
            corner: WorldPosition::default(),
            last_tick: 0,
            life_left_sec: 0.0,
        })
    }

    /// For the shaders of water.
    pub fn heights(&self) -> Option<&wgpu::TextureView> {
        let heights = self.heights.as_ref()?;
        Some(&heights[self.newest].read_view)
    }

    /// Moves the waves on by the steps that they have not had yet.
    pub fn record(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        recent: &[WaterStep],
        camera: WorldPosition,
    ) -> Result<()> {
        if recent.last().is_some_and(|last| last.tick < self.last_tick) {
            // Another scene, or an earlier moment of this one.
            self.last_tick = 0;
            self.life_left_sec = 0.0;
        }
        let first_new = recent.partition_point(|step| step.tick <= self.last_tick);
        let steps = &recent[first_new..];
        let Some(last) = steps.last() else {
            return Ok(());
        };
        self.last_tick = last.tick;
        let is_touched = steps.iter().any(|step| !step.contacts.is_empty());
        if !is_touched && self.life_left_sec <= 0.0 {
            return Ok(());
        }
        // Where the first step finds the waves that were there.
        let mut last_heights = self.move_window(camera);

        let mut contacts = Vec::new();
        let mut moves = Vec::new();
        for step in steps {
            self.life_left_sec = if step.contacts.is_empty() {
                self.life_left_sec - step.delta_sec
            } else {
                LIFE_SEC
            };
            if self.life_left_sec <= 0.0 || step.delta_sec <= 0.0 {
                continue;
            }
            let first_contact = contacts.len() as u32;
            let taken = step.contacts.iter().take(MOST_CONTACTS);
            contacts.extend(taken.map(|contact| gpu_contact(contact, self.corner)));
            let window_move_cells = last_heights.take();
            moves.push(WaterRipplesPushConstants {
                has_source: u32::from(!moves.is_empty() || window_move_cells.is_some()),
                first_contact,
                contact_count: contacts.len() as u32 - first_contact,
                window_move_cells: window_move_cells.unwrap_or_default(),
                delta_sec: step.delta_sec,
            });
        }
        self.contacts.write(gpu, &contacts);
        let heights = self.heights.get_or_insert_with(|| {
            let size = (WATER_RIPPLE_CELLS, WATER_RIPPLE_CELLS);
            std::array::from_fn(|_| gpu.target("water ripples", size, FORMAT))
        });
        for constants in moves {
            let before = &heights[self.newest].read_view;
            self.newest = 1 - self.newest;
            let reads = [
                ("Source", BindResource::from(before)),
                ("Contact", (&self.contacts.buffer).into()),
            ];
            let own = self.pipeline.bind(gpu, 3, &reads)?;
            let into = &heights[self.newest].view;
            draw_fullscreen(encoder, into, &self.pipeline, &own, &constants);
        }
        Ok(())
    }

    /// Puts the window around the camera. Returns by how many cells it moved, or nothing when no wave of before is in it.
    fn move_window(&mut self, camera: WorldPosition) -> Option<[i32; 2]> {
        let corner = corner_around(camera);
        let moved_m = corner.offset_from(std::mem::replace(&mut self.corner, corner));
        let moved = [moved_m.x, moved_m.z].map(|m| (m / f64::from(WATER_RIPPLE_CELL_M)).round());
        let is_near = moved
            .iter()
            .all(|cells| cells.abs() < f64::from(WATER_RIPPLE_CELLS));
        (self.life_left_sec > 0.0 && is_near).then(|| moved.map(|cells| cells as i32))
    }

    pub fn fill(&self, globals: &mut GpuSceneGlobals, camera: WorldPosition) {
        if self.life_left_sec > 0.0 {
            let corner = self.corner.offset_from(camera).as_vec3();
            globals.has_water_ripple = 1;
            globals.water_ripple_corner = Vec2::new(corner.x, corner.z).to_array();
        }
    }
}
