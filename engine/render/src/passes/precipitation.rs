//! Rain, snow, blown sand, splashes on the ground and lightning. They follow from the time alone, so nothing of them is
//! simulated.

use plana_core::error::Result;
use plana_core::math::Vec3;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, ShaderEntry, TargetTexture};

use super::effect_image::{EffectImage, REACTIVE_FORMAT};
use super::surfaces::HDR_FORMAT;
use super::{SharedGroups, TRANSMITTANCE_BLEND, color_attachment};
use crate::gpu_types::{
    PRECIPITATION_LIGHTNING, PRECIPITATION_RAIN, PRECIPITATION_SAND, PRECIPITATION_SNOW,
    PRECIPITATION_SPLASH, PrecipitationPushConstants,
};
use crate::settings::WeatherSettings;

/// As Precipitation.slang draws them: the bolt itself and its branches.
const LIGHTNING_SEGMENTS: u32 = 64 + 5 * 16;
const VERTICES_OF_DROP: u32 = 6;

pub struct Precipitation {
    pipeline: RenderPipeline,
}

/// A box of air around the camera with falling things in it.
struct DropLayer {
    box_m: f32,
    most_drops: u32,
    most_flakes: u32,
    /// Far away, one of them stands for the many that a pixel cannot tell apart.
    rain_radius_m: f32,
    snow_radius_m: f32,
    sand_radius_m: f32,
    nearest_m: f32,
}

const DROP_LAYERS: [DropLayer; 2] = [
    DropLayer {
        box_m: 16.0,
        most_drops: 45_000,
        most_flakes: 40_000,
        rain_radius_m: 0.0014,
        snow_radius_m: 0.0045,
        sand_radius_m: 0.0016,
        nearest_m: 1.2,
    },
    DropLayer {
        box_m: 64.0,
        most_drops: 80_000,
        most_flakes: 80_000,
        rain_radius_m: 0.005,
        snow_radius_m: 0.02,
        sand_radius_m: 0.008,
        nearest_m: 7.0,
    },
];

/// Things that are drawn alike.
struct Drops {
    count: u32,
    constants: PrecipitationPushConstants,
}

/// The heaviest rain, snow and dust that more drops are drawn for.
struct Amounts {
    rain: f32,
    snow: f32,
    dust: f32,
}

impl Amounts {
    fn of(weather: &WeatherSettings) -> Self {
        let share = |amount: f32, most: f32| (amount / most).clamp(0.0, 1.0).sqrt();
        Self {
            rain: share(weather.rain_mm_per_hour, 40.0),
            snow: share(weather.snow_mm_per_hour, 8.0),
            dust: share(weather.dust_density_per_m, 0.07),
        }
    }
}

fn falling_drops(weather: &WeatherSettings) -> Vec<Drops> {
    let count = |most: u32, share: f32| (most as f32 * share) as u32;
    let amounts = Amounts::of(weather);
    let mut drops = Vec::new();
    // Most lightning stays inside the clouds; only some of it reaches the ground.
    if weather.lightning_illuminance > 0.0 && weather.lightning_seed % 5 < 2 {
        drops.push(Drops {
            count: LIGHTNING_SEGMENTS,
            constants: PrecipitationPushConstants {
                travel_and_box_m: weather
                    .lightning_direction
                    .extend(weather.lightning_distance_m)
                    .to_array(),
                shape: PRECIPITATION_LIGHTNING,
                radius_m: 0.6,
                opacity: weather.lightning_illuminance.min(1.0),
                seed: weather.lightning_seed,
                ..Default::default()
            },
        });
    }
    let moving =
        |shape, travel_m: Vec3, box_m, velocity_mps: Vec3, streak_sec| PrecipitationPushConstants {
            travel_and_box_m: travel_m.extend(box_m).to_array(),
            velocity_and_streak_sec: velocity_mps.extend(streak_sec).to_array(),
            shape,
            ..Default::default()
        };
    let (rain_travel, rain_velocity) = (weather.rain_travel_m, weather.rain_velocity_mps);
    drops.push(Drops {
        count: count(5000, amounts.rain),
        constants: PrecipitationPushConstants {
            radius_m: 0.03,
            opacity: 0.6,
            ..moving(PRECIPITATION_SPLASH, rain_travel, 24.0, rain_velocity, 0.0)
        },
    });
    for layer in &DROP_LAYERS {
        let (nearest_m, box_m) = (layer.nearest_m, layer.box_m);
        let (snow_travel, snow_velocity) = (weather.snow_travel_m, weather.snow_velocity_mps);
        let (air_travel, wind) = (weather.air_travel_m, weather.wind_velocity_mps);
        drops.push(Drops {
            count: count(layer.most_drops, amounts.rain),
            constants: PrecipitationPushConstants {
                radius_m: layer.rain_radius_m,
                opacity: 0.5,
                nearest_m,
                ..moving(
                    PRECIPITATION_RAIN,
                    rain_travel,
                    box_m,
                    rain_velocity,
                    1.0 / 48.0,
                )
            },
        });
        drops.push(Drops {
            count: count(layer.most_flakes, amounts.snow),
            constants: PrecipitationPushConstants {
                radius_m: layer.snow_radius_m,
                opacity: 0.95,
                nearest_m,
                ..moving(
                    PRECIPITATION_SNOW,
                    snow_travel,
                    box_m,
                    snow_velocity,
                    1.0 / 90.0,
                )
            },
        });
        drops.push(Drops {
            count: count(layer.most_flakes, amounts.dust),
            constants: PrecipitationPushConstants {
                radius_m: layer.sand_radius_m,
                opacity: 0.7,
                nearest_m,
                ..moving(PRECIPITATION_SAND, air_travel, box_m, wind, 1.0 / 120.0)
            },
        });
    }
    drops.retain(|drops| drops.count > 0);
    drops
}

impl Precipitation {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let target = |format| {
            Some(wgpu::ColorTargetState {
                format,
                blend: Some(TRANSMITTANCE_BLEND),
                write_mask: wgpu::ColorWrites::ALL,
            })
        };
        let recipe = RenderRecipe {
            vertex: ShaderEntry::new("Precipitation", "VertexMain"),
            targets: &[target(HDR_FORMAT), target(REACTIVE_FORMAT)],
            ..RenderRecipe::fullscreen("Precipitation", "FragmentMain")
        };
        Ok(Self {
            pipeline: gpu.render_pipeline(&recipe)?,
        })
    }

    pub fn record(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        weather: &WeatherSettings,
        depth: &wgpu::TextureView,
        color: &TargetTexture,
        reactive: &mut EffectImage,
    ) -> Result<()> {
        let drops = falling_drops(weather);
        if drops.is_empty() {
            return Ok(());
        }
        let own = self.pipeline.bind(gpu, 3, &[("Depth", depth.into())])?;
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("precipitation"),
            color_attachments: &[
                Some(color_attachment(&color.view, None)),
                Some(reactive.attachment()),
            ],
            ..Default::default()
        });
        shared.set_for_drawing(&mut pass, &self.pipeline);
        pass.set_bind_group(3, &own, &[]);
        for Drops { count, constants } in drops {
            pass.set_immediates(0, bytemuck::bytes_of(&constants));
            pass.draw(0..count * VERTICES_OF_DROP, 0..1);
        }
        Ok(())
    }
}
