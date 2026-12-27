//! The scene both programs draw: one file from tools/bake_scene.py, and the numbers of one frame.
use bytemuck::{Pod, Zeroable};
use glam::{Mat4, Vec3, Vec4};
use serde::Deserialize;

pub const SHADOW_SIZE: u32 = 4096;
pub const NEAR: f32 = 0.1;
/// How many animated characters `Rays::Skinned` stands for: each one is a copy of the first mesh, 29,353 triangles.
pub const SKINNED: usize = 20;

/// Times the GPU writes in a frame, two without rays: start, end, structures built, light pass started, light pass
/// ended, the ends of culling, shadow map, depth and surfaces, and of moving the particles.
pub const TIMES: usize = 10;
/// Pairs of `TIMES` to print: the whole frame, the structures with the particles, the light pass, the other passes in
/// order, then the particles alone.
pub const SPANS: [(usize, usize); 9] = [(0, 1), (0, 2), (3, 4), (2, 5), (5, 6), (6, 7), (4, 8), (8, 1), (0, 9)];

/// What of the ray tracing structures is made anew in every frame.
#[derive(Clone, Copy, PartialEq, PartialOrd, Debug)]
pub enum Rays {
    Off,
    Nothing,
    /// The list of all objects, as in a scene where things move.
    Objects,
    /// That and the triangles of the characters, fitted to the new pose where the API can.
    Skinned,
    /// The same, but built from nothing.
    SkinnedRebuilt,
}

#[derive(Deserialize)]
struct MeshJson {
    first_index: u32,
    index_count: u32,
    base_vertex: i32,
    center: [f32; 3],
    radius: f32,
}
#[derive(Deserialize)]
struct Header {
    vertices: usize,
    indices: usize,
    instances: usize,
    base_instances: usize,
    meshes: Vec<MeshJson>,
    materials: Vec<serde_json::Value>,
    image_size: u32,
    image_bytes: Vec<usize>,
    env: [u32; 3],
    sun: [f32; 3],
    sun_light: [f32; 3],
    sh: Vec<[f32; 3]>,
}

#[repr(C)]
#[derive(Clone, Copy, Pod, Zeroable)]
pub struct Instance {
    pub rows: [[f32; 4]; 3],
    pub mesh: u32,
    pub material: u32,
    pub tint: f32,
    pub metallic: f32,
}
#[repr(C)]
#[derive(Clone, Copy, Pod, Zeroable)]
pub struct Mesh {
    pub sphere: [f32; 4],
    pub first_index: u32,
    pub index_count: u32,
    pub base_vertex: i32,
    pub first_visible: u32,
}
#[repr(C)]
#[derive(Clone, Copy, Pod, Zeroable, Default)]
pub struct DrawCommand {
    pub index_count: u32,
    pub instance_count: u32,
    pub first_index: u32,
    pub base_vertex: i32,
    pub first_instance: u32,
}
#[repr(C)]
#[derive(Clone, Copy, Pod, Zeroable)]
pub struct Frame {
    view_clip: Mat4,
    light_clip: Mat4,
    clip_to_view: Mat4,
    right: Vec4,
    up: Vec4,
    forward: Vec4,
    position: Vec4,
    sun: Vec4,
    sun_light: Vec4,
    harmonics: [Vec4; 9],
    camera_planes: [Vec4; 6],
    light_planes: [Vec4; 6],
    size: Vec4,
    counts: Vec4,
}

/// One particle in the shader: position, age, velocity, lifetime, size, angle, turn rate, lives.
pub const PARTICLE_BYTES: usize = 48;

#[repr(C)]
#[derive(Clone, Copy, Pod, Zeroable)]
pub struct ParticleSetup {
    pub source: [f32; 3],
    pub delta_sec: f32,
    pub count: u32,
    pub first_instance: u32,
    pub unused: [u32; 2],
}

pub struct Scene {
    pub vertices: Vec<u8>, // 48 bytes each: position, normal, tangent, uv
    pub indices: Vec<u8>,
    /// The particles are the last of them.
    pub instances: Vec<Instance>,
    pub particles: usize,
    pub base_instances: usize,
    pub meshes: Vec<Mesh>,
    pub anisotropy: u16,
    pub image_size: u32,
    /// Three per material (color, normal, surface), each a full mip chain of RGBA8.
    pub images: Vec<Vec<Vec<u8>>>,
    pub env: [u32; 3],
    pub env_mips: Vec<Vec<u8>>,
    sun: Vec3,
    sun_light: Vec3,
    harmonics: [Vec4; 9],
}

fn mip_chain(size: u32, top: Vec<u8>) -> Vec<Vec<u8>> {
    let mut chain = vec![top];
    let mut width = size as usize;
    while width > 1 {
        let (from, half) = (chain.last().unwrap(), width / 2);
        let mut to = vec![0u8; half * half * 4];
        for y in 0..half {
            for x in 0..half {
                for c in 0..4 {
                    let at = |dx: usize, dy: usize| from[((y * 2 + dy) * width + x * 2 + dx) * 4 + c] as u32;
                    to[(y * half + x) * 4 + c] = ((at(0, 0) + at(1, 0) + at(0, 1) + at(1, 1) + 2) / 4) as u8;
                }
            }
        }
        chain.push(to);
        width = half;
    }
    chain
}

impl Scene {
    /// `bricks` limits how many of the bricks are drawn; the rest of the scene is always there.
    pub fn read(bytes: &[u8], bricks: usize) -> Scene {
        let length = u32::from_le_bytes(bytes[..4].try_into().unwrap()) as usize;
        let header: Header = serde_json::from_slice(&bytes[4..4 + length]).unwrap();
        let mut at = 4 + length;
        let mut take = |n: usize| {
            at += n;
            &bytes[at - n..at]
        };
        let vertices = take(header.vertices * 48).to_vec();
        let indices = take(header.indices * 4).to_vec();
        let raw = take(header.instances * 64);
        let mut instances: Vec<Instance> = raw.chunks_exact(64).map(bytemuck::pod_read_unaligned).collect();
        instances.truncate((header.base_instances + bricks).min(header.instances));
        let env_mips = (0..header.env[2])
            .map(|m| take(((header.env[0] >> m) * (header.env[1] >> m) * 8) as usize).to_vec())
            .collect();
        let jpegs: Vec<&[u8]> = header.image_bytes.iter().map(|&n| take(n)).collect();
        let decode = |jpeg: &&[u8]| {
            let image = image::load_from_memory_with_format(jpeg, image::ImageFormat::Jpeg).unwrap();
            mip_chain(header.image_size, image.into_rgba8().into_raw())
        };
        #[cfg(not(target_arch = "wasm32"))]
        let images = std::thread::scope(|scope| {
            let work: Vec<_> = jpegs.iter().map(|j| scope.spawn(move || decode(j))).collect();
            work.into_iter().map(|w| w.join().unwrap()).collect()
        });
        #[cfg(target_arch = "wasm32")]
        let images = jpegs.iter().map(decode).collect();
        assert_eq!(jpegs.len(), header.materials.len() * 3);

        let mut per_mesh = vec![0u32; header.meshes.len()];
        instances.iter().for_each(|i| per_mesh[i.mesh as usize] += 1);
        let mut first_visible = 0;
        let meshes = header
            .meshes
            .iter()
            .zip(per_mesh)
            .map(|(m, count)| {
                first_visible += count;
                Mesh {
                    sphere: [m.center[0], m.center[1], m.center[2], m.radius],
                    first_index: m.first_index,
                    index_count: m.index_count,
                    base_vertex: m.base_vertex,
                    first_visible: first_visible - count,
                }
            })
            .collect();
        let mut harmonics = [Vec4::ZERO; 9];
        for (to, from) in harmonics.iter_mut().zip(&header.sh) {
            *to = Vec3::from_array(*from).extend(0.0);
        }
        Scene {
            vertices,
            indices,
            instances,
            particles: 0,
            base_instances: header.base_instances,
            meshes,
            anisotropy: 8,
            image_size: header.image_size,
            images,
            env: header.env,
            env_mips,
            sun: Vec3::from_array(header.sun),
            sun_light: Vec3::from_array(header.sun_light),
            harmonics,
        }
    }

    /// Adds bricks that only the GPU moves.
    pub fn add_particles(&mut self, count: usize) {
        let mesh = self.meshes.len() as u32 - 1;
        let brick = *self.instances.iter().find(|i| i.mesh == mesh).expect("a brick");
        self.instances.resize(self.instances.len() + count, Instance { rows: Default::default(), ..brick });
        self.particles = count;
    }

    pub fn particle_setup(&self) -> ParticleSetup {
        ParticleSetup {
            source: [-2.5, 0.3, 8.0],
            delta_sec: 1.0 / 60.0,
            count: self.particles as u32,
            first_instance: (self.instances.len() - self.particles) as u32,
            unused: [0; 2],
        }
    }

    /// What the CPU writes into the list of all objects. No ray meets a particle until the GPU writes its transform:
    /// NaN switches it off. Lavapipe loses other instances then, so there it lies far below, as in the engine's
    /// AccelerationStructures.cpp.
    pub fn ray_transforms(&self, software: bool) -> Vec<[f32; 12]> {
        let hidden = if software {
            [1e-3, 0.0, 0.0, 0.0, 0.0, 1e-3, 0.0, -1e5, 0.0, 0.0, 1e-3, 0.0]
        } else {
            let mut off = [0.0; 12];
            off[0] = f32::NAN;
            off
        };
        let still = self.instances.len() - self.particles;
        let of_object = |i: &Instance| *bytemuck::cast_ref::<_, [f32; 12]>(&i.rows);
        let objects = self.instances[..still].iter().map(of_object);
        objects.chain(std::iter::repeat_n(hidden, self.particles)).collect()
    }

    /// One empty draw command per mesh; the culling shader raises the instance counts.
    pub fn instanced_commands(&self) -> Vec<DrawCommand> {
        self.meshes
            .iter()
            .map(|m| DrawCommand {
                index_count: m.index_count,
                instance_count: 0,
                first_index: m.first_index,
                base_vertex: m.base_vertex,
                first_instance: m.first_visible,
            })
            .collect()
    }

    pub fn frame(&self, eye: Vec3, target: Vec3, width: u32, height: u32) -> Frame {
        let forward = (target - eye).normalize();
        let right = forward.cross(Vec3::Y).normalize();
        let up = right.cross(forward);
        let tan_y = (60f32.to_radians() * 0.5).tan();
        let tan_x = tan_y * width as f32 / height as f32;
        let view = Mat4::from_cols(
            Vec4::new(right.x, up.x, forward.x, 0.0),
            Vec4::new(right.y, up.y, forward.y, 0.0),
            Vec4::new(right.z, up.z, forward.z, 0.0),
            Vec4::new(-right.dot(eye), -up.dot(eye), -forward.dot(eye), 1.0),
        );
        // x right, y up, z ahead; depth is 1 at the near plane and 0 infinitely far away.
        let projection = Mat4::from_cols(
            Vec4::new(1.0 / tan_x, 0.0, 0.0, 0.0),
            Vec4::new(0.0, 1.0 / tan_y, 0.0, 0.0),
            Vec4::new(0.0, 0.0, 0.0, 1.0),
            Vec4::new(0.0, 0.0, NEAR, 0.0),
        );
        let view_clip = projection * view;

        // The sun's shadow map: a square around what the camera looks at.
        let (half, depth) = (22.0, 90.0);
        let center = eye + forward * 14.0;
        let ahead = -self.sun;
        let light_right = ahead.cross(Vec3::Y).normalize();
        let light_up = light_right.cross(ahead);
        let texel = half * 2.0 / SHADOW_SIZE as f32;
        let snap = |axis: Vec3| (center.dot(axis) / texel).round() * texel;
        let (cx, cy, cz) = (snap(light_right), snap(light_up), center.dot(ahead));
        let row = |axis: Vec3, scale: f32, offset: f32| (axis * scale).extend(offset);
        let rows = [
            row(light_right, 1.0 / half, -cx / half),
            row(light_up, 1.0 / half, -cy / half),
            row(ahead, 1.0 / depth, 0.5 - cz / depth), // 0 near the sun
            Vec4::W,
        ];
        let light_clip = Mat4::from_cols_array_2d(&rows.map(|r| r.to_array())).transpose();

        Frame {
            view_clip,
            light_clip,
            clip_to_view: view_clip.inverse(),
            right: right.extend(0.0),
            up: up.extend(0.0),
            forward: forward.extend(1.0),
            position: eye.extend(NEAR),
            sun: self.sun.extend(0.0),
            sun_light: self.sun_light.extend(1.7),
            harmonics: self.harmonics,
            camera_planes: planes(view_clip, [Vec4::W, Vec4::W]),
            light_planes: planes(light_clip, [Vec4::W, Vec4::W]),
            size: Vec4::new(width as f32, height as f32, tan_x, tan_y),
            counts: Vec4::new(
                self.instances.len() as f32,
                self.meshes.len() as f32,
                SHADOW_SIZE as f32,
                self.env[2] as f32,
            ),
        }
    }
}

/// The side planes of a view, normals pointing in. Depth is left to the caller: the camera sees infinitely far.
fn planes(clip: Mat4, depth: [Vec4; 2]) -> [Vec4; 6] {
    let (x, y, w) = (clip.row(0), clip.row(1), clip.row(3));
    [w + x, w - x, w + y, w - y, depth[0], depth[1]].map(|p| {
        let length = p.truncate().length();
        if length > 0.0 { p / length } else { Vec4::W }
    })
}

/// The camera's path, `at` from 0 to 1.
pub fn camera(at: f32) -> (Vec3, Vec3) {
    let turn = at * std::f32::consts::TAU;
    let eye = Vec3::new(-7.0 + 1.6 * turn.sin(), 2.1 + 0.3 * (1.0 - turn.cos()), 14.5 - 1.5 * (1.0 - turn.cos()));
    (eye, Vec3::new(3.0 + 1.5 * turn.sin(), 2.4, 0.0))
}
