//! Merges the things of a part of a level into one mesh, as simple as the distance allows from which it is seen.
//!
//! It keeps the materials of the things, one submesh for each, so that they look the same as near.

use std::collections::{BTreeMap, HashMap, HashSet};
use std::path::Path;

use plana_asset::builtin_primitives::{
    CHECKER_MATERIAL_PATH, GRID_MATERIAL_PATH, PrimitiveVertex, build_builtin_mesh,
};
use plana_asset::far_mesh::{FarMeshDescription, FarMeshOrder, FarPart};
use plana_asset::mesh::Mesh;
use plana_core::error::{Error, Result, ResultContext};
use plana_core::math::{Mat3, Mat4, Vec2, Vec3, Vec4};
use plana_platform::disk::read_file;
use rayon::prelude::*;

use crate::before_simplified::face_of;
use crate::files::{
    cooked_path_of, load_manifest, manifest_asset_entry, manifest_path_in, update_manifest,
    write_cooked_file,
};
use crate::format::{
    AssetKind, Cooked, ExtraVertex, LodSlice, StaticVertex, SubmeshRecord, content_hash,
    vertex_flag,
};
use crate::mesh::{
    RawMesh, RawVertex, Submesh, cook_mesh_data, simplify_to_count, simplify_to_error,
};

/// With fewer no level is worth it: a box stays a box, however thin it is.
const LEAST_INDICES_TO_SIMPLIFY: u32 = 37;

/// A builtin shape as if it had been cooked.
fn read_builtin(path: &str) -> Option<Mesh> {
    let shape = build_builtin_mesh(path)?;
    let points = shape.vertices.iter().map(|it| it.position);
    let mut submesh = SubmeshRecord {
        bounds_min: points.clone().reduce(Vec3::min)?.to_array(),
        bounds_max: points.reduce(Vec3::max)?.to_array(),
        vertex_count: shape.vertices.len() as u32,
        lod_count: 1,
        ..SubmeshRecord::default()
    };
    submesh.lods[0].index_count = shape.indices.len() as u32;
    Some(Mesh {
        vertices: shape.vertices.iter().map(PrimitiveVertex::packed).collect(),
        indices: shape.indices,
        submeshes: vec![submesh],
        ..Mesh::default()
    })
}

/// The coarsest level that strays no further than that.
fn choose_level(submesh: &SubmeshRecord, allowed_m: f32) -> LodSlice {
    let sides = Vec3::from(submesh.bounds_max) - Vec3::from(submesh.bounds_min);
    let levels = &submesh.lods[..submesh.lod_count.max(1) as usize];
    let coarser = levels.iter().rev().find(|level| {
        level.simplify_error_relative * sides.max_element() <= allowed_m && level.index_count > 0
    });
    *coarser.unwrap_or(&levels[0])
}

fn unpack_color(color: u32) -> Vec4 {
    Vec4::from_array(color.to_le_bytes().map(|byte| f32::from(byte) / 255.0))
}
fn pack_color(color: Vec4) -> u32 {
    let byte = |value: f32| (value.clamp(0.0, 1.0) * 255.0).round() as u8;
    u32::from_le_bytes(color.to_array().map(byte))
}

/// Where a part stands, for its vertices.
struct Placer {
    place: Mat4,
    normals: Mat3,
    is_mirrored: bool,
}

impl Placer {
    fn new(place: Mat4) -> Self {
        let turn = Mat3::from_mat4(place);
        let is_mirrored = turn.determinant() < 0.0;
        Self {
            place,
            // Of a flat thing no inverse exists.
            normals: if turn.determinant() == 0.0 {
                turn
            } else {
                turn.inverse().transpose()
            },
            is_mirrored,
        }
    }

    fn vertex(&self, vertex: &StaticVertex, mapping: &Mapping, uv_scale: Vec2) -> RawVertex {
        let [x, y, z, side] = vertex.tangent.direction_and_side();
        let normal = self.normals * vertex.normal.direction();
        let tangent = self.place.transform_vector3(Vec3::new(x, y, z));
        let side = if self.is_mirrored { -side } else { side };
        RawVertex {
            position: self
                .place
                .transform_point3(vertex.position.into())
                .to_array(),
            normal: normal.normalize_or(Vec3::Y).to_array(),
            tangent: tangent.normalize_or(Vec3::X).extend(side).to_array(),
            uv0: (mapping.uv(vertex) * uv_scale).to_array(),
        }
    }
}

/// What is left of a part of a mesh.
struct Simplified {
    indices: Vec<u32>,
    /// A corner takes the direction of its triangle where its own normal is of another side, which has collapsed.
    turns_normals: bool,
}

/// Whether the light falls on it as on the side of a triangle that faces there.
fn is_lit_as(normal: Vec3, face: Vec3) -> bool {
    const COS_60_DEG: f32 = 0.5;
    normal.dot(face) > COS_60_DEG
}

/// Not so for leaves, which are lit like the round crown that they are of.
fn is_lit_by_faces(mesh: &Mesh, submesh: &SubmeshRecord) -> bool {
    let finest = submesh.lods[0];
    let first = finest.first_index as usize;
    let indices = &mesh.indices[first..first + finest.index_count as usize];
    let triangles = indices.as_chunks::<3>().0;
    let fits = triangles.iter().filter(|corners| {
        let corners = corners.map(|index| &mesh.vertices[(submesh.base_vertex + index) as usize]);
        let face = face_of(corners.map(|corner| corner.position.into()));
        corners
            .iter()
            .all(|corner| is_lit_as(corner.normal.direction(), face))
    });
    10 * fits.count() >= 9 * triangles.len()
}

/// How much of a surface one unit of the texture coordinates covers, on most of it. 0 without a texture.
fn usual_uv_size_m(indices: &[u32], vertices: &[RawVertex]) -> f32 {
    let of_triangle = |corners: &[u32; 3]| {
        let [a, b, c] = corners.map(|index| &vertices[index as usize]);
        let area = {
            let [a, b, c] = [a, b, c].map(|corner| Vec3::from(corner.position));
            (b - a).cross(c - a).length()
        };
        let [a, b, c] = [a, b, c].map(|corner| Vec2::from(corner.uv0));
        let uv_area = (b - a).perp_dot(c - a).abs();
        // The sides of a hole often have no picture of their own.
        (area > 0.0 && uv_area > 1e-6 * area).then(|| ((area / uv_area).sqrt(), area))
    };
    let mut sizes: Vec<_> = indices
        .as_chunks()
        .0
        .iter()
        .filter_map(of_triangle)
        .collect();
    sizes.sort_by(|a, b| a.0.total_cmp(&b.0));
    let mut left = 0.5 * sizes.iter().map(|(_, area)| area).sum::<f32>();
    let middle = sizes.iter().find(|(_, area)| {
        left -= area;
        left <= 0.0
    });
    middle.map_or(0.0, |(size, _)| *size)
}

/// The triangles of a part of a mesh, as few as `allowed_m` allows, for each thing alone: together a thin layer in front
/// of a wall would sink into it. Both lengths are in units of the mesh.
fn simplify(mesh: &Mesh, submesh: &SubmeshRecord, allowed_m: f32) -> Result<Vec<u32>> {
    let sides = Vec3::from(submesh.bounds_max) - Vec3::from(submesh.bounds_min);
    let size_m = sides.length();
    if size_m <= allowed_m {
        return Ok(Vec::new());
    }
    let level = choose_level(submesh, 0.5 * allowed_m);
    let [indices, finest] = [level, submesh.lods[0]].map(|level| {
        let first = level.first_index as usize;
        &mesh.indices[first..first + level.index_count as usize]
    });
    if level.index_count < LEAST_INDICES_TO_SIMPLIFY {
        return Ok(indices.to_vec());
    }
    let left_m = allowed_m - level.simplify_error_relative * sides.max_element();
    let first = submesh.base_vertex as usize;
    let of_submesh = first..first + submesh.vertex_count as usize;
    let vertices = &mesh.vertices[of_submesh.clone()];
    let colors: Vec<_> = if mesh.has_colors() {
        let extra = mesh.extra_vertices[of_submesh].iter();
        extra
            .map(|extra| unpack_color(extra.color0_rgba8))
            .collect()
    } else {
        Vec::new()
    };
    let as_it_is = Placer::new(Mat4::IDENTITY);
    let vertices = vertices
        .iter()
        .map(|it| as_it_is.vertex(it, &Mapping::Mesh, Vec2::ONE));
    let vertices: Vec<_> = vertices.collect();
    let uv_size_m = usual_uv_size_m(finest, &vertices);
    let fewer = simplify_to_error(indices, finest, &vertices, &colors, left_m, uv_size_m)?;
    // Many loose pieces, like leaves, either stay or vanish all together. Then only the rough shape is kept.
    let most = usize::max(12, (0.5 * size_m / allowed_m).powi(2) as usize);
    if fewer.is_empty() || fewer.len() > 3 * most {
        return simplify_to_count(indices, &vertices, most);
    }
    Ok(fewer)
}

enum Mapping {
    Mesh,
    LocalGrid(Vec3),
}

impl Mapping {
    fn uv(&self, vertex: &StaticVertex) -> Vec2 {
        let Self::LocalGrid(axis_lengths) = self else {
            return Vec2::from(vertex.uv0.map(|uv| if uv.is_finite() { uv } else { 0.0 }));
        };
        // Match SurfaceUv before the merge replaces each part's local axes with the tile's.
        let p = Vec3::from(vertex.position) * *axis_lengths;
        let facing = vertex.normal.direction().abs();
        if facing.y >= facing.x && facing.y >= facing.z {
            Vec2::new(-p.x, p.z)
        } else if facing.x >= facing.z {
            Vec2::new(p.z, -p.y)
        } else {
            Vec2::new(-p.x, -p.y)
        }
    }
}

/// All triangles with one material.
#[derive(Default)]
struct Surface {
    vertices: Vec<RawVertex>,
    extra: Vec<ExtraVertex>,
    indices: Vec<u32>,
}

impl Surface {
    /// The indices count from the first vertex of the submesh.
    fn add(
        &mut self,
        mesh: &Mesh,
        submesh: &SubmeshRecord,
        left: &Simplified,
        part: &FarPart,
        mapping: Mapping,
    ) {
        let placer = Placer::new(part.to_far_mesh);
        let flags = mesh.header.vertex_flags;
        let mut place_of = HashMap::new();
        let vertex_of = |corner: u32| &mesh.vertices[(submesh.base_vertex + corner) as usize];
        let mut take = |corner: u32, face: Option<Vec3>| {
            let key = (corner, face.map(|face| face.to_array().map(f32::to_bits)));
            *place_of.entry(key).or_insert_with(|| {
                let index = (submesh.base_vertex + corner) as usize;
                let mut vertex = placer.vertex(&mesh.vertices[index], &mapping, part.uv_scale);
                if let Some(face) = face {
                    let normal = placer.normals * face;
                    vertex.normal = normal.normalize_or(Vec3::Y).to_array();
                }
                let own = mesh.extra_vertices.get(index);
                let has = |flag| own.filter(|_| flags & flag != 0);
                let color = has(vertex_flag::HAS_COLOR0).map_or(Vec4::ONE, |own| {
                    let own = own.color0_rgba8;
                    unpack_color(own)
                });
                let uv1 =
                    has(vertex_flag::HAS_TEXTURE_COORDINATE1).map_or(vertex.uv0, |own| own.uv1);
                self.extra.push(ExtraVertex {
                    color0_rgba8: pack_color(color * part.tint),
                    uv1,
                    ..ExtraVertex::default()
                });
                self.vertices.push(vertex);
                self.vertices.len() as u32 - 1
            })
        };
        for &[a, b, c] in left.indices.as_chunks::<3>().0 {
            let face = face_of([a, b, c].map(|corner| vertex_of(corner).position.into()));
            if face == Vec3::ZERO {
                continue;
            }
            let turned = |corner: u32| {
                let normal = vertex_of(corner).normal.direction();
                let is_wrong = left.turns_normals && !is_lit_as(normal, face);
                is_wrong.then_some(face)
            };
            let corners = if placer.is_mirrored {
                [a, c, b]
            } else {
                [a, b, c]
            };
            self.indices
                .extend(corners.map(|corner| take(corner, turned(corner))));
        }
    }
}

/// A submesh of a mesh at a size: the bits of how far it may stray, in units of the mesh.
type SizedPart<'a> = (&'a str, usize, u32);

fn sized_part<'a>(
    description: &'a FarMeshDescription,
    part: &FarPart,
    submesh: usize,
) -> SizedPart<'a> {
    let place = part.to_far_mesh;
    let axes = [place.x_axis, place.y_axis, place.z_axis];
    let scale = axes.map(|axis| axis.truncate().length());
    let scale = scale.into_iter().fold(1e-6, f32::max);
    let allowed_m = description.allowed_error_m / scale;
    (
        &description.meshes[part.mesh as usize],
        submesh,
        allowed_m.to_bits(),
    )
}

/// Each once: the same thing often stands in many places of many far meshes.
fn simplify_parts<'a>(
    descriptions: impl Iterator<Item = &'a FarMeshDescription>,
    meshes: &HashMap<String, Mesh>,
) -> Result<HashMap<SizedPart<'a>, Simplified>> {
    let of_part = |description: &'a FarMeshDescription, part: &'a FarPart| {
        let mesh = meshes.get(&description.meshes[part.mesh as usize]);
        let submeshes = mesh.map_or(0, |mesh| mesh.submeshes.len());
        (0..submeshes).map(move |submesh| sized_part(description, part, submesh))
    };
    let parts = descriptions.flat_map(|description| {
        let parts = description.parts.iter();
        parts.flat_map(move |part| of_part(description, part))
    });
    let parts: HashSet<SizedPart<'_>> = parts.collect();
    let simplified = parts.into_par_iter().map(|part| {
        let (path, submesh, allowed_m) = part;
        let mesh = &meshes[path];
        let submesh = &mesh.submeshes[submesh];
        let simplified = Simplified {
            indices: simplify(mesh, submesh, f32::from_bits(allowed_m)).context(path)?,
            turns_normals: is_lit_by_faces(mesh, submesh),
        };
        Ok((part, simplified))
    });
    simplified.collect()
}

fn gather_surfaces<'a>(
    description: &'a FarMeshDescription,
    meshes: &'a HashMap<String, Mesh>,
    simplified: &HashMap<SizedPart<'_>, Simplified>,
) -> BTreeMap<&'a str, Surface> {
    let mut surfaces: BTreeMap<&str, Surface> = BTreeMap::new();
    for part in &description.parts {
        let Some(mesh) = meshes.get(&description.meshes[part.mesh as usize]) else {
            continue;
        };
        for (index, submesh) in mesh.submeshes.iter().enumerate() {
            let left = &simplified[&sized_part(description, part, index)];
            if left.indices.is_empty() {
                continue;
            }
            let own = mesh.material_paths.get(submesh.material_slot as usize);
            let material = match part.material {
                Some(material) => description.materials[material as usize].as_str(),
                None => own.map_or("", String::as_str),
            };
            let (material, mapping) = if material == GRID_MATERIAL_PATH {
                let axes = Mat3::from_mat4(part.to_far_mesh);
                let lengths = Vec3::new(
                    axes.x_axis.length(),
                    axes.y_axis.length(),
                    axes.z_axis.length(),
                );
                (CHECKER_MATERIAL_PATH, Mapping::LocalGrid(lengths))
            } else {
                (material, Mapping::Mesh)
            };
            surfaces
                .entry(material)
                .or_default()
                .add(mesh, submesh, left, part, mapping);
        }
    }
    surfaces
}

fn merge(
    key: &str,
    description: &FarMeshDescription,
    meshes: &HashMap<String, Mesh>,
    simplified: &HashMap<SizedPart<'_>, Simplified>,
) -> Result<Cooked> {
    let mut merged = RawMesh {
        is_for_one_distance: true,
        ..RawMesh::default()
    };
    for (material, surface) in gather_surfaces(description, meshes, simplified) {
        let base = merged.vertices.len() as u32;
        merged.submeshes.push(Submesh {
            first_index: merged.indices.len() as u32,
            index_count: surface.indices.len() as u32,
            material_slot: merged.material_paths.len() as u32,
            needs_tangents: false,
        });
        merged.material_paths.push(material.to_owned());
        merged.vertices.extend(surface.vertices);
        merged.extra_vertices.extend(surface.extra);
        let indices = surface.indices.into_iter();
        merged.indices.extend(indices.map(|index| base + index));
    }
    let white = ExtraVertex::default().color0_rgba8;
    let mut extra = merged.extra_vertices.iter().zip(&merged.vertices);
    if extra.any(|(extra, vertex)| extra.color0_rgba8 != white || extra.uv1 != vertex.uv0) {
        merged.vertex_flags = vertex_flag::HAS_EXTRA_STREAM
            | vertex_flag::HAS_COLOR0
            | vertex_flag::HAS_TEXTURE_COORDINATE1;
    }
    cook_mesh_data(&merged, content_hash(key.as_bytes()))
}

fn read_meshes(order: &FarMeshOrder) -> Result<HashMap<String, Mesh>> {
    let files = order.cooked_files.par_iter();
    let read = files.map(|(key, file)| {
        let mesh = read_file(Path::new(file)).and_then(|bytes| Mesh::read(key, &bytes));
        Ok((key.clone(), mesh.context(key)?))
    });
    let mut meshes: HashMap<String, Mesh> = read.collect::<Result<_>>()?;
    for (_, description) in &order.wanted {
        for path in &description.meshes {
            if !meshes.contains_key(path) {
                let builtin = read_builtin(path);
                let missing = || Error::not_found(format!("the mesh '{path}' is not cooked"));
                meshes.insert(path.clone(), builtin.ok_or_else(missing)?);
            }
        }
    }
    Ok(meshes)
}

/// Returns how many meshes were made.
pub fn cook_far_meshes(order: &FarMeshOrder, output: &Path) -> Result<usize> {
    let meshes = read_meshes(order)?;
    let manifest = load_manifest(&manifest_path_in(output))?;
    let is_new = |key: &str| {
        let known = manifest["assets"].get(key);
        known.is_none_or(|known| !output.join("..").join(cooked_path_of(known)).is_file())
    };
    let wanted: Vec<_> = order.wanted.iter().filter(|(key, _)| is_new(key)).collect();
    let descriptions = wanted.iter().map(|(_, description)| description);
    let simplified = simplify_parts(descriptions, &meshes)?;
    let cooked = wanted.par_iter().map(|(key, description)| {
        let cooked = merge(key, description, &meshes, &simplified).context(key)?;
        write_cooked_file(output, &cooked, false)?;
        Ok((key, cooked.hash))
    });
    let cooked: Vec<_> = cooked.collect::<Result<_>>()?;
    let stay: HashSet<&String> = order.all_keys.iter().collect();
    update_manifest(output, |manifest| {
        let assets = manifest["assets"].members_mut();
        assets.retain(|key, _| !key.starts_with(&order.key_start) || stay.contains(key));
        for (key, hash) in &cooked {
            manifest["assets"].set(key, manifest_asset_entry(*hash, AssetKind::Mesh));
        }
    })?;
    Ok(cooked.len())
}
