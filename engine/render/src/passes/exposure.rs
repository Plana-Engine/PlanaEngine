//! How bright the picture is shown: measured from the picture itself, and evened out between its bright and dark areas.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{BindResource, ComputePipeline, Gpu, ShaderEntry, StorageBuffer};

use super::dispatch;
use crate::color_luts::ColorLuts;
use crate::gpu_types::{
    ExposurePushConstants, LOCAL_EXPOSURE_SLICES, LOCAL_EXPOSURE_TILES_X, LOCAL_EXPOSURE_TILES_Y,
    LocalExposurePushConstants,
};
use crate::post_process::PictureInputs;
use crate::settings::PostProcessSettings;

pub struct Exposure {
    build_histogram: ComputePipeline,
    adapt: ComputePipeline,
    histogram: wgpu::Buffer,
    /// The exposure, and the exposed light that the display shows as white.
    state: StorageBuffer<[f32; 4]>,
    /// Nothing was measured yet that the next picture could go on from.
    starts_anew: bool,
}

fn gpu_buffer(gpu: &Gpu, label: &str, size: u64) -> wgpu::Buffer {
    gpu.device.create_buffer(&wgpu::BufferDescriptor {
        label: Some(label),
        size,
        usage: wgpu::BufferUsages::STORAGE,
        mapped_at_creation: false,
    })
}

/// The least and the most that the exposure may change, in EV.
fn limits_ev(settings: &PostProcessSettings) -> (f32, f32) {
    let max = settings.auto_exposure_max_compensation_ev;
    (settings.auto_exposure_min_compensation_ev.min(max), max)
}

impl Exposure {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        const HISTOGRAM_BINS: u64 = 256;
        let pipeline = |entry| gpu.compute_pipeline(&ShaderEntry::new("LuminanceHistogram", entry));
        let mut state = StorageBuffer::new(gpu, "exposure");
        state.write(gpu, &[[1.0, 1.0, 0.0, 0.0]]);
        Ok(Self {
            build_histogram: pipeline("BuildHistogram")?,
            adapt: pipeline("AdaptExposure")?,
            histogram: gpu_buffer(gpu, "luminance histogram", HISTOGRAM_BINS * 4),
            state,
            starts_anew: true,
        })
    }

    pub fn state(&self) -> &wgpu::Buffer {
        &self.state.buffer
    }

    /// The next picture gets its exposure at once.
    pub fn forget(&mut self) {
        self.starts_anew = true;
    }

    pub fn record(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        settings: &PostProcessSettings,
        inputs: &PictureInputs<'_>,
        color: &wgpu::TextureView,
        tone_curve: &wgpu::Buffer,
        luts: &ColorLuts,
    ) -> Result<()> {
        let (width, height) = inputs.view.size;
        let advanced = &settings.advanced;
        let (min_ev, max_ev) = limits_ev(settings);
        let compensation = settings.exposure_compensation_ev.exp2();
        let constants = ExposurePushConstants {
            width,
            height,
            delta_sec: inputs.delta_sec.clamp(1.0 / 240.0, 0.25),
            exposure_adaptation_per_sec: settings.exposure_adaptation_per_sec,
            target_exposure_scale: compensation,
            auto_exposure_enabled: u32::from(settings.auto_exposure_enabled),
            manual_exposure_linear: compensation,
            force_instant_adapt: u32::from(self.starts_anew || settings.force_instant_exposure),
            min_exposure_scale: min_ev.exp2(),
            max_exposure_scale: max_ev.exp2(),
            min_metered_luminance: advanced.exposure_min_metered_ratio,
            max_metered_luminance: advanced
                .exposure_max_metered_ratio
                .max(advanced.exposure_min_metered_ratio),
            metered_low_fraction: advanced.exposure_metered_low_fraction,
            metered_high_fraction: advanced.exposure_metered_high_fraction,
            compensated_fraction: advanced.exposure_compensated_fraction,
            tone_map_operator: settings.tone_mapper as u32,
            ..Default::default()
        };
        let histogram = ("Histogram", BindResource::from(&self.histogram));
        let reads = [("Hdr", color.into()), histogram];
        let group = self.build_histogram.bind(gpu, 3, &reads)?;
        let groups = (width.div_ceil(16), height.div_ceil(16), 1);
        dispatch(encoder, &self.build_histogram, &group, &constants, groups);

        let reads = [
            histogram,
            ("Exposure", self.state().into()),
            ("ToneCurve", tone_curve.into()),
            ("TonyLut", luts.tony_mc_mapface().into()),
        ];
        let group = self.adapt.bind(gpu, 3, &reads)?;
        dispatch(encoder, &self.adapt, &group, &constants, (1, 1, 1));
        self.starts_anew = false;
        Ok(())
    }
}

/// Brings bright and dark areas of the picture closer to middle grey, each by its own exposure.
pub struct LocalExposure {
    build: ComputePipeline,
    resolve: ComputePipeline,
    luminance: wgpu::Buffer,
    offsets: wgpu::Buffer,
}

impl LocalExposure {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        // One slice more for the sums over all of them.
        const CELLS: u32 =
            LOCAL_EXPOSURE_TILES_X * LOCAL_EXPOSURE_TILES_Y * (LOCAL_EXPOSURE_SLICES + 1);
        const GRID_BYTES: u64 = CELLS as u64 * size_of::<[f32; 2]>() as u64;
        let pipeline = |entry| gpu.compute_pipeline(&ShaderEntry::new("LocalExposure", entry));
        Ok(Self {
            build: pipeline("BuildLuminanceGrid")?,
            resolve: pipeline("ResolveOffsets")?,
            luminance: gpu_buffer(gpu, "luminance grid", GRID_BYTES),
            offsets: gpu_buffer(gpu, "exposure offset grid", GRID_BYTES),
        })
    }

    /// Gives back the exposure of each area, or `None` when the picture keeps its contrast.
    pub fn record(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        settings: &PostProcessSettings,
        color: &wgpu::TextureView,
        exposure: &wgpu::Buffer,
    ) -> Result<Option<&wgpu::Buffer>> {
        let advanced = &settings.advanced;
        let keeps_contrast = advanced.local_exposure_highlight_contrast_scale >= 1.0
            && advanced.local_exposure_shadow_contrast_scale >= 1.0;
        if keeps_contrast || !settings.auto_exposure_enabled {
            return Ok(None);
        }
        let (min_exposure_ev, max_exposure_ev) = limits_ev(settings);
        let constants = LocalExposurePushConstants {
            highlight_contrast_scale: advanced.local_exposure_highlight_contrast_scale,
            shadow_contrast_scale: advanced.local_exposure_shadow_contrast_scale,
            surroundings_fraction: advanced.local_exposure_surroundings_fraction,
            min_exposure_ev,
            max_exposure_ev,
        };
        let luminance = ("LuminanceGrid", BindResource::from(&self.luminance));
        let exposure = ("Exposure", BindResource::from(exposure));
        let reads = [("Hdr", color.into()), exposure, luminance];
        let group = self.build.bind(gpu, 3, &reads)?;
        let tiles = (LOCAL_EXPOSURE_TILES_X, LOCAL_EXPOSURE_TILES_Y);
        let groups = (tiles.0, tiles.1, 1);
        dispatch(encoder, &self.build, &group, &constants, groups);

        let reads = [luminance, exposure, ("OffsetGrid", (&self.offsets).into())];
        let group = self.resolve.bind(gpu, 3, &reads)?;
        let groups = (
            tiles.0.div_ceil(8),
            tiles.1.div_ceil(8),
            LOCAL_EXPOSURE_SLICES,
        );
        dispatch(encoder, &self.resolve, &group, &constants, groups);
        Ok(Some(&self.offsets))
    }
}
