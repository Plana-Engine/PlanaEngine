use std::f32::consts::{PI, TAU};
use std::path::Path;
use std::sync::Arc;

use plana_asset::asset_manager::AssetManager;
use plana_asset::format::{
    AssetKind, Chunk, PixelFormat, TextureHeader, chunk, serialize_container,
};
use plana_core::asset_path::{MeshPath, TexturePath};
use plana_core::math::{Vec2, Vec3, Vec4, WorldPosition};
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_platform::file_system::{Access, FileSystem};
use plana_render::scene::{
    LocalLight, LocalLightShape, ParticleCollision, ParticleCurveKey, ParticleDissolve,
    ParticleEmitter, ParticleFlipbook, ParticleShape, ParticleSpawn, ParticleStep, RenderScene,
    SpotLight,
};
use plana_render::settings::AntiAliasingMode;

use crate::pictures::{
    assert_no_complaints, engine_assets, made_texture, open_renderer, sunlit_shapes,
};
use crate::post_process::{assert_frames_look_like, assert_frames_with_assets_look_like};

const STEP_SEC: f32 = 1.0 / 60.0;

pub fn emitter(key: u64, origin: WorldPosition) -> ParticleEmitter {
    ParticleEmitter {
        key,
        effect_key: key,
        max_particles: 256,
        origin,
        axis: Vec3::Y,
        moves_with_effect: false,
        spawns_continuously: false,
        cone_half_angle_radians: 0.0,
        cone_inner_half_angle_radians: 0.0,
        spawn_sphere_radius_m: 0.0,
        spawn_ring_radius_m: 0.0,
        spawn_ring_width_m: 0.0,
        speed_mps: Vec2::ZERO,
        lifetime_sec: Vec2::new(1.0, 1.0),
        size_m: Vec2::new(0.1, 0.1),
        color_min: Vec4::new(1.0, 1.0, 1.0, 1.0),
        color_max: Vec4::new(1.0, 1.0, 1.0, 1.0),
        acceleration_mps2: Vec3::ZERO,
        drag_per_sec: 0.0,
        turbulence_strength_mps2: 0.0,
        turbulence_scale_m: 0.5,
        vortex_pull_mps2: 0.0,
        vortex_swirl_mps2: 0.0,
        vortex_end_radius_m: 0.0,
        size_over_life: Vec::new(),
        color_over_life: Vec::new(),
        collision: None,
        rotation_radians: Vec2::ZERO,
        rotation_speed_radians_per_sec: Vec2::ZERO,
        emissive_scale: 0.0,
        lit: false,
        additive: false,
        refraction_strength: 0.0,
        texture: None,
        six_way_negative_texture: None,
        self_shadow: 0.0,
        shades_effect: false,
        flipbook: ParticleFlipbook {
            columns: 1,
            rows: 1,
            motion_texture: None,
            frames_per_sec: 0.0,
            random_start_frame: false,
            skip_frames: 0,
        },
        standing_height_ratio: 0.0,
        faces_effect: false,
        velocity_stretch_sec: 0.0,
        uv_scroll_per_sec: Vec2::ZERO,
        alpha_mask: None,
        emission_texture: None,
        distortion_texture: None,
        distortion_strength: 0.0,
        distortion_scroll_per_sec: Vec2::ZERO,
        dissolve: None,
        shape: ParticleShape::Sprite,
        sort_priority: 0,
        material: None,
    }
}

fn curve<T: Copy>(keys: &[(f32, T)]) -> Vec<ParticleCurveKey<T>> {
    let key = |&(life_fraction, value): &_| ParticleCurveKey {
        life_fraction,
        value,
    };
    keys.iter().map(key).collect()
}

fn grey(value: f32, alpha: f32) -> Vec4 {
    Vec4::new(value, value, value, alpha)
}

/// One step for each frame, in which every emitter spawns this many particles.
/// They count from 1: the tests share a renderer, and the step 0 of a scene without particles may be the last it drew.
fn emit(scene: &mut RenderScene, frame: u32, emitters: Vec<(ParticleEmitter, u32)>) {
    scene.elapsed_sec = STEP_SEC * frame as f32;
    scene.particle_frame = u64::from(frame) + 1;
    let spawns = emitters.iter().map(|(emitter, count)| ParticleSpawn {
        emitter_key: emitter.key,
        count: *count,
        seed: emitter.key as u32 * 1000 + frame,
        origin: emitter.origin,
        previous_origin: emitter.origin,
        axis: emitter.axis,
    });
    scene.particle_steps = vec![ParticleStep {
        delta_sec: STEP_SEC,
        spawns: spawns.collect(),
    }];
    scene.particle_emitters = emitters.into_iter().map(|(emitter, _)| emitter).collect();
}

fn fire(key: u64) -> ParticleEmitter {
    ParticleEmitter {
        spawns_continuously: true,
        cone_half_angle_radians: 0.4,
        speed_mps: Vec2::new(0.8, 1.6),
        lifetime_sec: Vec2::new(0.3, 0.6),
        size_m: Vec2::new(0.15, 0.3),
        color_min: Vec4::new(1.0, 0.3, 0.05, 0.6),
        color_max: Vec4::new(1.0, 0.6, 0.2, 0.9),
        drag_per_sec: 1.0,
        turbulence_strength_mps2: 3.0,
        size_over_life: curve(&[(0.0, 0.3), (0.3, 1.0), (1.0, 0.2)]),
        color_over_life: curve(&[(0.0, grey(1.0, 1.0)), (1.0, Vec4::new(0.8, 0.2, 0.1, 0.0))]),
        emissive_scale: 2.0,
        additive: true,
        ..emitter(key, WorldPosition::new(-1.2, 0.2, 0.5))
    }
}

fn smoke(key: u64) -> ParticleEmitter {
    ParticleEmitter {
        spawn_sphere_radius_m: 0.15,
        cone_half_angle_radians: 0.3,
        speed_mps: Vec2::new(0.4, 0.9),
        size_m: Vec2::new(0.4, 0.6),
        color_min: grey(0.5, 0.3),
        color_max: grey(0.8, 0.5),
        rotation_radians: Vec2::new(0.0, TAU),
        rotation_speed_radians_per_sec: Vec2::new(-1.0, 1.0),
        lit: true,
        ..emitter(key, WorldPosition::new(0.9, 0.4, 1.0))
    }
}

fn sparks(key: u64) -> ParticleEmitter {
    ParticleEmitter {
        cone_half_angle_radians: PI,
        speed_mps: Vec2::new(0.5, 2.0),
        size_m: Vec2::new(0.03, 0.05),
        acceleration_mps2: Vec3::new(0.0, -9.8, 0.0),
        collision: Some(ParticleCollision {
            bounce: 0.6,
            friction: 0.2,
            lifetime_loss: 0.1,
            surface_thickness_m: 0.3,
        }),
        emissive_scale: 4.0,
        velocity_stretch_sec: 0.03,
        ..emitter(key, WorldPosition::new(0.2, 1.4, 0.8))
    }
}

/// A flat ring that is drawn into its middle and lies over what is nearer.
fn vortex(key: u64) -> ParticleEmitter {
    ParticleEmitter {
        spawn_ring_radius_m: 0.6,
        spawn_ring_width_m: 0.1,
        vortex_pull_mps2: 4.0,
        vortex_swirl_mps2: 6.0,
        vortex_end_radius_m: 0.05,
        size_m: Vec2::new(0.12, 0.12),
        color_min: Vec4::new(0.2, 0.4, 1.0, 0.8),
        color_max: Vec4::new(0.2, 0.9, 1.0, 0.8),
        emissive_scale: 1.0,
        faces_effect: true,
        sort_priority: 1,
        ..emitter(key, WorldPosition::new(0.3, 0.1, 1.6))
    }
}

/// Glowing bodies that stand on their place.
fn flames(key: u64) -> ParticleEmitter {
    ParticleEmitter {
        spawn_sphere_radius_m: 0.3,
        size_m: Vec2::new(0.1, 0.2),
        color_min: Vec4::new(0.6, 1.0, 0.3, 0.7),
        color_max: Vec4::new(0.6, 1.0, 0.3, 0.7),
        emissive_scale: 1.0,
        standing_height_ratio: 2.5,
        ..emitter(key, WorldPosition::new(-0.4, 0.2, 1.6))
    }
}

#[test]
fn sprites_fly_collide_and_glow() {
    assert_frames_look_like([
        ("particles_sprites", 30, |scene, frame| {
            let once = u32::from(frame == 0);
            emit(
                scene,
                frame,
                vec![
                    (fire(1), 4),
                    (smoke(2), 1),
                    (sparks(3), 3),
                    (vortex(4), 2),
                    (flames(5), 6 * once),
                ],
            );
        }),
        ("particles_in_weather", 30, |scene, frame| {
            scene.volumetrics.enabled = true;
            scene.volumetrics.density_per_m = 0.15;
            scene.volumetrics.temporal_blend = 0.0;
            scene.weather.wind_velocity_mps = Vec3::new(4.0, 0.0, 0.0);
            let blown = ParticleEmitter {
                drag_per_sec: 3.0,
                ..smoke(12)
            };
            emit(scene, frame, vec![(fire(11), 4), (blown, 2)]);
        }),
    ]);
}

#[test]
fn ribbons_and_meshes_fly() {
    assert_frames_look_like([
        ("particles_ribbon", 24, |scene, frame| {
            let places = |frame: u32| {
                let turn = 0.25 * f64::from(frame);
                let high = turn.sin();
                [
                    WorldPosition::new(turn.cos(), 0.9 + 0.3 * high, 1.0 + 0.5 * high),
                    WorldPosition::new(-turn.cos(), 0.5, 1.2),
                ]
            };
            let [ribbon_at, lit_at] = places(frame);
            let ribbon = ParticleEmitter {
                shape: ParticleShape::Ribbon,
                axis: Vec3::Y,
                speed_mps: Vec2::new(0.1, 0.1),
                lifetime_sec: Vec2::new(0.35, 0.35),
                size_m: Vec2::new(0.2, 0.2),
                size_over_life: curve(&[(0.0, 1.0), (1.0, 0.2)]),
                color_over_life: curve(&[(0.0, grey(1.0, 1.0)), (1.0, grey(1.0, 0.0))]),
                color_min: Vec4::new(0.3, 0.6, 1.0, 1.0),
                color_max: Vec4::new(0.3, 0.6, 1.0, 1.0),
                emissive_scale: 2.0,
                ..emitter(21, ribbon_at)
            };
            let lit = ParticleEmitter {
                key: 22,
                effect_key: 22,
                origin: lit_at,
                emissive_scale: 0.0,
                lit: true,
                ..ribbon.clone()
            };
            emit(scene, frame, vec![(ribbon, 2), (lit, 1)]);
            let spawns = &mut scene.particle_steps[0].spawns;
            for (spawn, before) in spawns.iter_mut().zip(places(frame.saturating_sub(1))) {
                spawn.previous_origin = before;
            }
        }),
        ("particles_meshes", 24, |scene, frame| {
            let once = u32::from(frame == 0);
            let debris = ParticleEmitter {
                shape: ParticleShape::Mesh(MeshPath::from_text("engine://primitives/box")),
                cone_half_angle_radians: 0.6,
                speed_mps: Vec2::new(2.0, 3.5),
                lifetime_sec: Vec2::new(0.3, 3.0),
                size_m: Vec2::new(0.08, 0.18),
                color_min: Vec4::new(0.45, 0.32, 0.22, 1.0),
                color_max: Vec4::new(0.65, 0.55, 0.45, 1.0),
                acceleration_mps2: Vec3::new(0.0, -9.8, 0.0),
                rotation_speed_radians_per_sec: Vec2::new(3.0, 9.0),
                ..emitter(31, WorldPosition::new(-0.5, 0.3, 1.0))
            };
            emit(scene, frame, vec![(debris, 24 * once), (smoke(32), 1)]);
        }),
    ]);
}

/// Patterns instead of the engine's textures, as the tests have no cooked files.
struct Patterns {
    folder: std::path::PathBuf,
}

impl Patterns {
    const SIZE: u32 = 128;

    fn write(&self, name: &str, format: PixelFormat, texel: impl Fn(f32, f32) -> [f32; 4]) {
        let mut pixels = Vec::new();
        for place in 0..Self::SIZE * Self::SIZE {
            let part = |cell: u32| (cell as f32 + 0.5) / Self::SIZE as f32;
            let color = texel(part(place % Self::SIZE), part(place / Self::SIZE));
            pixels.extend(color.map(|value| (value.clamp(0.0, 1.0) * 255.0).round() as u8));
        }
        let header = TextureHeader {
            width: Self::SIZE,
            height: Self::SIZE,
            array_layers: 1,
            mip_levels: 1,
            pixel_format: format,
            is_cubemap: 0,
            is_normal_map: 0,
            is_srgb: u8::from(format == PixelFormat::Rgba8Srgb),
            is_opaque: 0,
            reserved: [0; 2],
        };
        let chunks = [
            Chunk::new(chunk::TEXTURE_HEADER, bytemuck::bytes_of(&header)),
            Chunk::new(chunk::TEXTURE_MIP, &pixels),
        ];
        let cooked = serialize_container(AssetKind::Texture, Uuid::NIL, &chunks).unwrap();
        std::fs::write(self.folder.join(name), cooked.bytes).unwrap();
    }

    fn noise(u: f32, v: f32) -> f32 {
        let wave = |x: f32, y: f32| (TAU * x).sin() * (TAU * y).cos();
        0.5 + 0.25 * wave(3.0 * u + v, 2.0 * v) + 0.2 * wave(5.0 * v - 2.0 * u, 7.0 * u)
    }

    /// A ball of smoke in each of 2x2 frames, larger from frame to frame: how it stands to the light, and its thickness.
    fn smoke(u: f32, v: f32) -> (Vec3, f32) {
        let frame = (2.0 * u).floor() + 2.0 * (2.0 * v).floor();
        let at = Vec2::new((2.0 * u).fract() * 2.0 - 1.0, 1.0 - (2.0 * v).fract() * 2.0);
        let radius = 0.55 + 0.1 * frame;
        let depth = 1.0 - at.dot(at) / (radius * radius);
        let normal = Vec3::new(at.x / radius, at.y / radius, depth.max(0.0).sqrt());
        (normal, depth.max(0.0) * (0.7 + 0.5 * Self::noise(u, v)))
    }

    fn assets() -> AssetManager {
        let folder = Path::new(env!("CARGO_TARGET_TMPDIR")).join("particle_patterns");
        std::fs::create_dir_all(&folder).unwrap();
        let patterns = Self { folder };
        let (data, color) = (PixelFormat::Rgba8Unorm, PixelFormat::Rgba8Srgb);
        let lit = |side: Vec3, thickness: f32| {
            [side.x, side.y, side.z, thickness].map(|share| 0.15 + 0.85 * share.max(0.0))
        };
        patterns.write("smoke_positive", data, |u, v| {
            let (normal, thickness) = Self::smoke(u, v);
            let [x, y, z, _] = lit(normal, 0.0);
            [x, y, z, thickness]
        });
        patterns.write("smoke_negative", data, |u, v| {
            let (normal, thickness) = Self::smoke(u, v);
            let [x, y, z, _] = lit(-normal, 0.0);
            [x, y, z, thickness]
        });
        patterns.write("smoke_motion", data, |u, v| {
            let (normal, _) = Self::smoke(u, v);
            [0.5 + 0.3 * normal.x, 0.5 - 0.3 * normal.y, 0.0, 1.0]
        });
        patterns.write("noise", data, |u, v| {
            let noise = Self::noise(u, v);
            [noise, noise, noise, 1.0]
        });
        patterns.write("disc", color, |u, v| {
            let from_middle = Vec2::new(u - 0.5, v - 0.5);
            let edge = 1.0 - 2.0 * from_middle.dot(from_middle).sqrt();
            [1.0, 0.5 + 0.5 * u, 0.5 + 0.5 * v, 6.0 * edge]
        });
        let mut files = FileSystem::default();
        files.mount_folder("game", &patterns.folder, 0, Access::ReadOnly);
        AssetManager::new(Arc::new(files))
    }
}

fn pattern(name: &str) -> TexturePath {
    TexturePath::from_text(format!("game://{name}"))
}

/// Few large sprites that stay.
fn still(key: u64, x: f64) -> ParticleEmitter {
    ParticleEmitter {
        lifetime_sec: Vec2::new(2.0, 2.0),
        size_m: Vec2::new(0.8, 0.8),
        ..emitter(key, WorldPosition::new(x, 0.8, 1.4))
    }
}

#[test]
#[expect(clippy::too_many_lines)]
fn textures_give_sprites_their_look() {
    assert_frames_with_assets_look_like(
        &Patterns::assets(),
        [
            ("particles_smoke", 30, |scene, frame| {
                let flipbook = ParticleFlipbook {
                    columns: 2,
                    rows: 2,
                    motion_texture: Some(pattern("smoke_motion")),
                    frames_per_sec: 9.0,
                    random_start_frame: true,
                    skip_frames: 1,
                };
                let puffs = ParticleEmitter {
                    texture: Some(pattern("smoke_positive")),
                    six_way_negative_texture: Some(pattern("smoke_negative")),
                    flipbook,
                    color_min: grey(0.7, 0.9),
                    color_max: grey(0.9, 1.0),
                    self_shadow: 1.0,
                    shades_effect: true,
                    ..smoke(41)
                };
                let torn = ParticleEmitter {
                    effect_key: puffs.effect_key,
                    origin: WorldPosition::new(0.0, 0.5, 1.2),
                    dissolve: Some(ParticleDissolve {
                        texture: pattern("noise"),
                        amount: curve(&[(0.0, 0.2), (1.0, 0.9)]),
                        edge_width: 0.0,
                        aligned: false,
                        edge_radiance: Vec3::ZERO,
                    }),
                    key: 42,
                    ..puffs.clone()
                };
                emit(scene, frame, vec![(puffs, 1), (torn, 1)]);
            }),
            ("particles_textured", 20, |scene, frame| {
                let once = u32::from(frame == 0);
                let dissolving = ParticleEmitter {
                    texture: Some(pattern("disc")),
                    emissive_scale: 0.6,
                    dissolve: Some(ParticleDissolve {
                        texture: pattern("noise"),
                        amount: curve(&[(0.0, 0.3), (0.5, 0.7)]),
                        edge_width: 0.15,
                        aligned: true,
                        edge_radiance: Vec3::new(4.0, 1.6, 0.2),
                    }),
                    ..still(51, -1.0)
                };
                let flowing = ParticleEmitter {
                    texture: Some(pattern("noise")),
                    emissive_scale: 0.8,
                    uv_scroll_per_sec: Vec2::new(0.0, 0.5),
                    alpha_mask: Some(pattern("disc")),
                    distortion_texture: Some(pattern("noise")),
                    distortion_strength: 0.2,
                    distortion_scroll_per_sec: Vec2::new(0.3, 0.0),
                    ..still(52, 0.0)
                };
                let burning = ParticleEmitter {
                    texture: Some(pattern("disc")),
                    emission_texture: Some(pattern("smoke_positive")),
                    emissive_scale: 3.0,
                    lit: true,
                    ..still(53, 1.0)
                };
                let of_each = vec![(dissolving, once), (flowing, once), (burning, once)];
                emit(scene, frame, of_each);
            }),
            ("particles_by_lamps", 24, |scene, frame| {
                scene.post_process.anti_aliasing = AntiAliasingMode::Taa;
                scene.environment.sun_intensity = 0.1;
                scene.environment.sky_intensity = 0.1;
                let beside_the_puffs = LocalLight {
                    direction: Vec3::new(0.0, -1.0, 0.0),
                    color: Vec3::new(1.0, 0.7, 0.4),
                    intensity: 20.0,
                    cast_shadows: true,
                    ..LocalLight::new(
                        LocalLightShape::Spot(SpotLight {
                            inner_cone_radians: 0.3,
                            outer_cone_radians: 0.32,
                            ..Default::default()
                        }),
                        WorldPosition::new(1.4, 2.6, 1.0),
                    )
                };
                let near_the_ball = LocalLight {
                    color: Vec3::new(0.3, 0.5, 1.0),
                    intensity: 3.0,
                    ..LocalLight::new(LocalLightShape::Point, WorldPosition::new(-1.4, 0.8, 1.4))
                };
                scene.local_lights = vec![beside_the_puffs, near_the_ball];
                let puffs = ParticleEmitter {
                    texture: Some(pattern("smoke_positive")),
                    six_way_negative_texture: Some(pattern("smoke_negative")),
                    ..smoke(71)
                };
                let plain = ParticleEmitter {
                    origin: WorldPosition::new(-1.0, 0.3, 1.2),
                    ..smoke(72)
                };
                let hollow = ParticleEmitter {
                    cone_half_angle_radians: 0.7,
                    cone_inner_half_angle_radians: 0.6,
                    collision: None,
                    ..sparks(73)
                };
                emit(scene, frame, vec![(puffs, 1), (plain, 1), (hollow, 4)]);
            }),
            ("particles_refraction", 16, |scene, frame| {
                scene.post_process.anti_aliasing = AntiAliasingMode::Taa;
                let once = u32::from(frame == 0);
                let heat = ParticleEmitter {
                    texture: Some(pattern("noise")),
                    refraction_strength: 0.08,
                    size_m: Vec2::new(1.6, 1.6),
                    ..still(61, 0.4)
                };
                emit(scene, frame, vec![(heat, once), (fire(62), 3)]);
            }),
        ],
    );
}

#[test]
fn living_particles_are_counted_and_stay_when_others_come_and_go() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let lasting = ParticleEmitter {
        lifetime_sec: Vec2::new(100.0, 100.0),
        max_particles: 16,
        ..emitter(1, WorldPosition::new(0.0, 1.0, 0.0))
    };
    let short = ParticleEmitter {
        lifetime_sec: Vec2::new(0.02, 0.02),
        shape: ParticleShape::Mesh(MeshPath::from_text("engine://primitives/box")),
        ..emitter(2, WorldPosition::new(0.0, 1.0, 0.0))
    };
    let crowd = |key, max_particles| ParticleEmitter {
        max_particles,
        ..emitter(key, WorldPosition::default())
    };
    let mut frame = 0;
    let mut counts_after = |emitters: &[(&ParticleEmitter, u32)]| {
        for step in 0..4 {
            let mut scene = sunlit_shapes();
            let spawned = |&(emitter, count): &(&ParticleEmitter, u32)| {
                (emitter.clone(), if step == 0 { count } else { 0 })
            };
            emit(&mut scene, frame, emitters.iter().map(spawned).collect());
            frame += 1;
            renderer.draw(&scene, &assets, (64, 36)).unwrap();
            renderer.read_picture().unwrap();
        }
        // The counts of the frame before arrive with the next one.
        renderer
            .draw(&sunlit_shapes_with(emitters, frame), &assets, (64, 36))
            .unwrap();
        let counts = renderer.live_particle_counts().unwrap();
        emitters
            .iter()
            .map(|(emitter, _)| counts.get(&emitter.key).copied())
            .collect::<Vec<_>>()
    };
    // Of 20, only the last 16 have a place.
    assert_eq!(
        counts_after(&[(&lasting, 20), (&short, 5)]),
        [Some(16), Some(0)]
    );
    // They need more room than there was.
    let many = crowd(3, 20_000);
    assert_eq!(
        counts_after(&[(&many, 15_000), (&lasting, 0)]),
        [Some(15_000), Some(16)]
    );
    assert_eq!(
        counts_after(&[(&lasting, 0), (&short, 0)]),
        [Some(16), Some(0)]
    );
    let too_many = crowd(4, 1 << 23);
    counts_after(&[(&too_many, 10), (&lasting, 0)]);
    assert_no_complaints();
}

/// Shows the same step again.
fn sunlit_shapes_with(emitters: &[(&ParticleEmitter, u32)], frame: u32) -> RenderScene {
    let mut scene = sunlit_shapes();
    let emitters = emitters.iter().map(|(emitter, _)| ((*emitter).clone(), 0));
    emit(&mut scene, frame - 1, emitters.collect());
    scene
}

#[test]
fn a_loading_scene_brings_the_textures_of_its_particles_to_the_gpu() {
    const PATH: &str = "engine://tests/texture_of_particles";
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let _texture = assets.add_made(PATH, made_texture(4, 4, vec![vec![255; 64]]));
    let sprite = ParticleEmitter {
        texture: Some(TexturePath::from_text(PATH)),
        ..fire(1)
    };
    let mut scene = sunlit_shapes();
    // Its picture shows no step, which the next test would take for its own.
    scene.particle_emitters = vec![sprite];
    while !renderer.prepare_assets(&scene, &assets).unwrap() {}
    let loaded = renderer.asset_counts().uploads;
    renderer.draw(&scene, &assets, (64, 64)).unwrap();
    assert_eq!(renderer.asset_counts().uploads, loaded);
    assert_no_complaints();
}

#[test]
fn an_effect_that_may_start_has_its_textures_on_the_gpu_before() {
    const PATH: &str = "engine://tests/texture_of_coming_particles";
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let _texture = assets.add_made(PATH, made_texture(4, 4, vec![vec![255; 64]]));
    let mut scene = sunlit_shapes();
    renderer.draw(&scene, &assets, (64, 64)).unwrap();
    let before = renderer.asset_counts().uploads;
    scene.coming_textures.insert(StringId::new(PATH));
    renderer.draw(&scene, &assets, (64, 64)).unwrap();
    let ahead = renderer.asset_counts().uploads;
    assert_eq!(ahead, before + 1);
    scene.particle_emitters = vec![ParticleEmitter {
        texture: Some(TexturePath::from_text(PATH)),
        ..fire(1)
    }];
    renderer.draw(&scene, &assets, (64, 64)).unwrap();
    assert_eq!(renderer.asset_counts().uploads, ahead);
    assert_no_complaints();
}
