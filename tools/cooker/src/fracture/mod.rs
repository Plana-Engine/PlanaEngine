//! Cuts a model into the pieces it breaks into, when its cook sidecar says what it breaks like.

mod cut;
mod pattern;
mod skin;
mod solid;
mod winding;

use std::collections::BTreeMap;

use plana_asset::fracture::{FractureHeader, FractureMaterial, PieceRecord, fracture_key};
use plana_asset::material::Material;
use plana_core::error::{Result, ResultContext};
use plana_core::json_object;
use plana_core::math::{DVec3, Mat3, Mat4, Vec3, Vec4, safe_normalize};
use plana_core::uuid::Uuid;
use plana_core::{bail, json::Json};
use rayon::prelude::*;

use crate::format::{
    self, AssetKind, Chunk, Cooked, ExtraVertex, MaterialRecord, TextureSlot, chunk, vertex_flag,
};
use crate::gltf_cook::GltfCookJob;
use crate::material::cook_material_data;
use crate::mesh::{RawMesh, RawVertex, Submesh, cook_mesh_data};
use crate::sidecar::FractureRule;
use crate::srgb;
use crate::texture::Pixels;
use cut::{CutModel, CutPiece, InnerTriangle, cut_model};
use skin::{SkinTriangle, SkinVertex};

/// A mesh of the model before it was cooked.
pub struct SourceMesh {
    pub key: String,
    pub mesh: RawMesh,
}

/// The triangles of the model with one material.
struct ModelPart {
    material: String,
    needs_tangents: bool,
}

struct WholeModel {
    parts: Vec<ModelPart>,
    skin: Vec<SkinTriangle>,
    vertex_flags: u32,
}

const FLAGS_KEPT: u32 =
    vertex_flag::HAS_COLOR0 | vertex_flag::HAS_TEXTURE_COORDINATE1 | vertex_flag::HAS_EXTRA_STREAM;

impl WholeModel {
    fn add(&mut self, mesh: &RawMesh, to_model: &Mat4) {
        let linear = Mat3::from_mat4(*to_model);
        let for_normals = linear.inverse().transpose();
        let is_mirrored = linear.determinant() < 0.0;
        self.vertex_flags |= mesh.vertex_flags & FLAGS_KEPT;
        let vertex = |index: u32| {
            let raw = &mesh.vertices[index as usize];
            let extra = mesh
                .extra_vertices
                .get(index as usize)
                .copied()
                .unwrap_or_default();
            let position = to_model.transform_point3(raw.position.into());
            let normal = safe_normalize(for_normals * Vec3::from(raw.normal), Vec3::Y);
            let [x, y, z, side] = raw.tangent;
            let tangent = safe_normalize(linear * Vec3::new(x, y, z), Vec3::X);
            let side = if is_mirrored { -side } else { side };
            SkinVertex {
                bent: DVec3::ZERO,
                raw: RawVertex {
                    position: position.to_array(),
                    normal: normal.to_array(),
                    tangent: [tangent.x, tangent.y, tangent.z, side],
                    uv0: raw.uv0,
                },
                color: Vec4::from_array(extra.color0_rgba8.to_le_bytes().map(f32::from)),
                uv1: extra.uv1.into(),
            }
        };
        for submesh in &mesh.submeshes {
            let part = self.parts.len();
            self.parts.push(ModelPart {
                material: mesh.material_paths[submesh.material_slot as usize].clone(),
                needs_tangents: submesh.needs_tangents,
            });
            let first = submesh.first_index as usize;
            let indices = &mesh.indices[first..first + submesh.index_count as usize];
            for &[a, b, c] in indices.as_chunks::<3>().0 {
                let corners = if is_mirrored { [a, c, b] } else { [a, b, c] };
                let count = mesh.vertices.len();
                if corners.iter().all(|&corner| (corner as usize) < count) {
                    self.skin.push(SkinTriangle {
                        corners: corners.map(vertex),
                        part,
                    });
                }
            }
        }
    }

    /// The material that covers the most of the model.
    fn main_material(&self) -> Option<&str> {
        let mut areas: BTreeMap<&str, f32> = BTreeMap::new();
        for triangle in &self.skin {
            let [a, b, c] = triangle
                .corners
                .map(|corner| Vec3::from(corner.raw.position));
            let area = areas
                .entry(&self.parts[triangle.part].material)
                .or_default();
            *area += (b - a).cross(c - a).length();
        }
        let largest = areas.into_iter().max_by(|(_, a), (_, b)| a.total_cmp(b));
        largest.map(|(material, _)| material)
    }
}

/// The map of a broken face repeats after so many meters.
const INNER_TILE_M: f64 = 0.8;

/// A flat projection of a point on a broken face, U along the grain where the face runs along it.
fn uv_on_face(point: DVec3, normal: DVec3, grain: DVec3) -> [f32; 2] {
    let across = if normal.dot(grain).abs() < 0.8 {
        grain
    } else if grain == DVec3::Y {
        DVec3::X
    } else {
        DVec3::Y
    };
    let u = (across - normal * across.dot(normal)).normalize();
    let v = normal.cross(u);
    (DVec3::new(point.dot(u), point.dot(v), 0.0) / INNER_TILE_M)
        .as_vec3()
        .truncate()
        .to_array()
}

/// Smooth along each broken face, with an edge where two of them meet.
fn inner_vertices(piece: &CutPiece, grain: DVec3) -> Vec<RawVertex> {
    const STEPS_PER_METER: f64 = 1.0e5;
    let key = |face: Option<usize>, point: DVec3| {
        let point = (point * STEPS_PER_METER)
            .round()
            .to_array()
            .map(|side| side as i64);
        (face, point)
    };
    let normal_of = |triangle: &InnerTriangle| {
        let [a, b, c] = triangle.corners;
        (b - a).cross(c - a)
    };
    let mut normals: BTreeMap<_, DVec3> = BTreeMap::new();
    let mut faces: BTreeMap<Option<usize>, DVec3> = BTreeMap::new();
    for triangle in &piece.inner {
        let normal = normal_of(triangle);
        *faces.entry(triangle.face).or_default() += normal;
        for corner in triangle.corners {
            *normals.entry(key(triangle.face, corner)).or_default() += normal;
        }
    }
    let triangles = piece.inner.iter();
    triangles
        .flat_map(|triangle| {
            // The inner side of a wall bends round, so one direction does not fit all of it.
            let of_face = triangle
                .face
                .map_or_else(|| normal_of(triangle), |_| faces[&triangle.face]);
            let of_face = of_face.normalize_or(DVec3::Y);
            triangle.corners.map(|corner| {
                let normal = normals[&key(triangle.face, corner)].normalize_or(of_face);
                RawVertex {
                    position: (corner - piece.center).as_vec3().to_array(),
                    normal: normal.as_vec3().to_array(),
                    uv0: uv_on_face(corner, of_face, grain),
                    ..RawVertex::default()
                }
            })
        })
        .collect()
}

fn mesh_of(piece: &CutPiece, model: &WholeModel, inner_material: &str, grain: DVec3) -> RawMesh {
    let mut mesh = RawMesh {
        vertex_flags: model.vertex_flags,
        ..RawMesh::default()
    };
    let has_extra = model.vertex_flags & vertex_flag::HAS_EXTRA_STREAM != 0;
    let mut add =
        |vertices: Vec<(RawVertex, ExtraVertex)>, material: &str, needs_tangents: bool| {
            if vertices.is_empty() {
                return;
            }
            let first = mesh.vertices.len() as u32;
            let known = mesh.material_paths.iter().position(|path| path == material);
            let material_slot = known.unwrap_or(mesh.material_paths.len());
            if known.is_none() {
                mesh.material_paths.push(material.to_owned());
            }
            mesh.submeshes.push(Submesh {
                first_index: first,
                index_count: vertices.len() as u32,
                material_slot: material_slot as u32,
                needs_tangents,
            });
            mesh.indices.extend(first..first + vertices.len() as u32);
            for (vertex, extra) in vertices {
                mesh.vertices.push(vertex);
                if has_extra {
                    mesh.extra_vertices.push(extra);
                }
            }
        };
    let center = piece.center.as_vec3();
    for (index, part) in model.parts.iter().enumerate() {
        let of_part = piece.skin.iter().filter(|triangle| triangle.part == index);
        let vertices = of_part.flat_map(|triangle| triangle.corners).map(|corner| {
            let position = (Vec3::from(corner.raw.position) - center).to_array();
            let color = corner.color.to_array().map(|channel| channel.round() as u8);
            let extra = ExtraVertex {
                color0_rgba8: u32::from_le_bytes(color),
                uv1: corner.uv1.to_array(),
                ..ExtraVertex::default()
            };
            (
                RawVertex {
                    position,
                    ..corner.raw
                },
                extra,
            )
        });
        add(vertices.collect(), &part.material, part.needs_tangents);
    }
    let inner = inner_vertices(piece, grain).into_iter();
    let inner = inner.map(|vertex| (vertex, ExtraVertex::default()));
    add(inner.collect(), inner_material, true);
    mesh
}

fn dust_of(material: FractureMaterial) -> &'static str {
    match material {
        FractureMaterial::Stone => "engine://prefabs/effects/break_stone.prefab.json",
        FractureMaterial::Wood => "engine://prefabs/effects/break_wood.prefab.json",
        FractureMaterial::Glass => "engine://prefabs/effects/break_glass.prefab.json",
        FractureMaterial::Metal => "engine://prefabs/effects/break_metal.prefab.json",
    }
}

fn cook_fracture_data(
    material: FractureMaterial,
    cut: &CutModel,
    mesh_paths: Vec<String>,
    source_hash: Uuid,
) -> Result<Cooked> {
    let mut pieces = Vec::new();
    let mut corners: Vec<[f32; 3]> = Vec::new();
    let mut triangles: Vec<[u32; 3]> = Vec::new();
    for piece in &cut.pieces {
        pieces.push(PieceRecord {
            center_m: piece.center.as_vec3().to_array(),
            volume_m3: piece.volume_m3 as f32,
            first_corner: format::count_u32(corners.len())?,
            corner_count: format::count_u32(piece.hull.corners.len())?,
            first_index: format::count_u32(triangles.len() * 3)?,
            index_count: format::count_u32(piece.hull.triangles.len() * 3)?,
        });
        corners.extend(
            piece
                .hull
                .corners
                .iter()
                .map(|corner| corner.as_vec3().to_array()),
        );
        triangles.extend(&piece.hull.triangles);
    }
    let header = FractureHeader {
        material,
        piece_count: format::count_u32(pieces.len())?,
        bond_count: format::count_u32(cut.bonds.len())?,
        corner_count: format::count_u32(corners.len())?,
        index_count: format::count_u32(triangles.len() * 3)?,
    };
    let names: Json = json_object! {"mesh_paths": mesh_paths, "dust": dust_of(material)};
    let names = names.to_compact_text();
    let chunks = [
        Chunk::new(chunk::FRACTURE_HEADER, bytemuck::bytes_of(&header)),
        Chunk::new(chunk::FRACTURE_PIECES, bytemuck::cast_slice(&pieces)),
        Chunk::new(chunk::FRACTURE_BONDS, bytemuck::cast_slice(&cut.bonds)),
        Chunk::new(chunk::FRACTURE_CORNERS, bytemuck::cast_slice(&corners)),
        Chunk::new(chunk::FRACTURE_INDICES, bytemuck::cast_slice(&triangles)),
        Chunk::new(chunk::JSON_METADATA, names.as_bytes()),
    ];
    format::serialize_container(AssetKind::Fracture, source_hash, &chunks)
}

impl GltfCookJob<'_> {
    /// The mean color of a material in linear light, its texture included.
    fn mean_color(&self, material: &str) -> Result<Vec3> {
        let Some(index) = self
            .materials
            .iter()
            .position(|known| known.key == material)
        else {
            return Ok(Vec3::splat(1.0));
        };
        let Some(source) = self.gltf.materials.get(index) else {
            return Ok(Vec3::splat(1.0));
        };
        let factor = Vec4::from(source.base_color).truncate();
        let image = match source.base_color_texture {
            Some(texture) => self.find_decoded_image(texture.texture)?,
            None => None,
        };
        let Some(Pixels::Rgba8(texels)) = image.map(|image| &image.pixels) else {
            return Ok(factor);
        };
        let mut sum = [0.0_f64; 3];
        let mut weight = 0.0;
        for &[r, g, b, alpha] in texels.as_chunks::<4>().0 {
            let alpha = f64::from(alpha);
            for (sum, channel) in sum.iter_mut().zip([r, g, b]) {
                *sum += alpha * f64::from(srgb::byte_to_linear(channel));
            }
            weight += alpha;
        }
        let mean = sum.map(|channel| (channel / f64::max(weight, 1.0)) as f32);
        Ok(factor * Vec3::from(mean))
    }

    /// What the broken faces look like. Metal is the same inside.
    fn cook_inner_material(&mut self, material: FractureMaterial, outside: &str) -> Result<String> {
        /// The mean of the color maps in linear light.
        const MAP_MEAN: f32 = 0.6;
        let (maps, roughness) = match material {
            FractureMaterial::Stone => (Some("engine://materials/fracture/stone.glb"), 1.0),
            FractureMaterial::Wood => (Some("engine://materials/fracture/wood.glb"), 1.0),
            FractureMaterial::Glass => (None, 0.25),
            FractureMaterial::Metal => return Ok(outside.to_owned()),
        };
        let outer = self.mean_color(outside)?;
        let color = match maps {
            Some(_) => (outer / MAP_MEAN).min(Vec3::ONE),
            // The edge of a pane is bright and lets nothing through: light that entered the pane leaves there.
            None => outer.lerp(Vec3::ONE, 0.5),
        };
        let mut inside = Material {
            logical_path: format!("{}/mat_inside", self.prefix),
            source_name: "inside".to_owned(),
            record: MaterialRecord {
                base_color: color.extend(1.0).to_array(),
                roughness,
                // Seen through the pane as well.
                double_sided: u8::from(material == FractureMaterial::Glass),
                ..MaterialRecord::default()
            },
            ..Material::default()
        };
        for (slot, map) in [
            (TextureSlot::Albedo, "tex_0_albedo"),
            (TextureSlot::Normal, "tex_1_normal"),
            (TextureSlot::Orm, "orm_mat_0"),
        ] {
            inside.textures[slot] = maps.map(|maps| format!("{maps}/{map}"));
        }
        let key = inside.logical_path.clone();
        let cooked = cook_material_data(&inside, Uuid::from_name(&key))?;
        self.save(&key, AssetKind::Material, &cooked)?;
        self.summary.materials += 1;
        Ok(key)
    }

    /// Runs once the nodes of the model are known.
    pub fn cook_fracture(&mut self) -> Result<()> {
        let Some(FractureRule {
            material,
            wall_thickness_m,
        }) = self.sidecar.fracture
        else {
            return Ok(());
        };
        if self.summary.model.skeleton.is_some() {
            bail!("the cook sidecar has a fracture, but a model with a skeleton cannot break");
        }
        let mut model = WholeModel {
            parts: Vec::new(),
            skin: Vec::new(),
            vertex_flags: 0,
        };
        let sources = std::mem::take(&mut self.source_meshes);
        for node in &self.summary.model.nodes {
            if let Some(source) = sources.iter().find(|source| source.key == node.mesh) {
                model.add(&source.mesh, &node.local_to_model);
            }
        }
        let Some(outside) = model.main_material().map(str::to_owned) else {
            bail!("the cook sidecar has a fracture, but the model has no triangles");
        };
        let skin = std::mem::take(&mut model.skin);
        let cut = cut_model(skin, material, wall_thickness_m.map(f64::from)).context("fracture")?;
        let inner_material = self.cook_inner_material(material, &outside)?;
        let mesh_paths: Vec<String> = (0..cut.pieces.len())
            .map(|index| format!("{}/piece_{index}", self.prefix))
            .collect();
        let cooked: Vec<Result<Cooked>> = (cut.pieces.par_iter().zip(&mesh_paths))
            .map(|(piece, path)| {
                let mesh = mesh_of(piece, &model, &inner_material, cut.grain);
                cook_mesh_data(&mesh, Uuid::from_name(path))
            })
            .collect();
        for (path, cooked) in mesh_paths.iter().zip(cooked) {
            self.save(path, AssetKind::Mesh, &cooked.context(path)?)?;
        }
        let key = fracture_key(&self.prefix);
        let cooked = cook_fracture_data(material, &cut, mesh_paths, Uuid::from_name(&key))?;
        self.save(&key, AssetKind::Fracture, &cooked)?;
        if let Some(mesh) = self.mesh_that_is_the_model() {
            self.save(&fracture_key(&mesh), AssetKind::Fracture, &cooked)?;
        }
        Ok(())
    }

    /// Scenes may name the only mesh of a model instead of the model.
    fn mesh_that_is_the_model(&self) -> Option<String> {
        let [node] = self.summary.model.nodes.as_slice() else {
            return None;
        };
        let stands_at_origin = node.local_to_model.abs_diff_eq(Mat4::IDENTITY, 1e-5);
        stands_at_origin.then(|| node.mesh.clone())
    }
}
