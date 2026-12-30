//! A `.terrain.json` with its height image and its image of layer weights, both beside it. They become a model of
//! triangle meshes, one for each tile of the ground and one for the roads on it.

mod heights;
mod roads;
mod surface;
mod volume;

use std::collections::BTreeMap;
use std::path::Path;

use image::DynamicImage;
use plana_asset::material::{MAX_MATERIAL_LAYERS, Material};
use plana_asset::source_files::{TERRAIN_HEIGHTS_SUFFIX, TERRAIN_LAYERS_SUFFIX, TERRAIN_SUFFIX};
use plana_core::Reflect;
use plana_core::asset_path::MaterialPath;
use plana_core::bail;
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Mat4, Vec2, Vec3, Vec4};
use plana_core::reader::{JsonObjectReader, read_object};
use plana_core::reflect::NamedEnum;
use plana_core::uuid::Uuid;
use plana_platform::disk::{path_text, read_file};
use rayon::prelude::*;

use crate::files::{self, manifest_asset_entry, update_manifest};
use crate::format::{AssetKind, Cooked, ExtraVertex, content_hash, vertex_flag};
use crate::material::cook_material_data;
use crate::mesh::{RawMesh, RawVertex, cook_mesh_data};
use crate::texture::read_image;
use heights::Heights;
use roads::{RoadDescription, RoadMesh, lay_roads};
use surface::{GroundMesh, make_ground, split_into_tiles, tile_size_m};
use volume::{Piece, Section, ShapeChange, make_volume};

const MOST_CORNERS_PER_SIDE: u32 = 8193;

/// A ground material
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct TerrainLayer {
    /// Cooked material key, such as game://materials/grass. The alpha of its base color is the height that decides
    /// which material sticks out where two meet
    #[field(required)]
    pub material_asset_path: MaterialPath,
    /// Size of one repeat of the material's pictures
    #[field(default = 2.0, at_least = 0.01)]
    pub tile_size_m: f32,
    /// How deep feet sink into it when it is soaked: 0 is firm ground, 0.08 a muddy path. Dry, it hardly gives way, and
    /// snow melts on it
    #[field(range(0.0, 0.5))]
    pub mud_depth_m: f32,
}

/// A ball on the way of a shape
#[derive(Clone, Debug, PartialEq, Reflect)]
struct ShapePoint {
    /// From the middle of the terrain, with the height as the height image counts it
    #[field(required)]
    position_m: Vec3,
    #[field(required, at_least = 0.1)]
    radius_m: f32,
}

/// A cave, or a rock that hangs over
#[derive(Clone, Debug)]
struct ShapeDescription {
    change: ShapeChange,
    points: Vec<ShapePoint>,
    /// How far its walls stray from the round shape.
    roughness_m: f32,
    /// The number of the ground material on it.
    layer: usize,
}

#[derive(Clone, Debug, Default)]
struct TerrainDescription {
    cell_size_m: f32,
    /// Where the height image is black.
    lowest_m: f32,
    /// Where the height image is white.
    highest_m: f32,
    /// In the order of the red, green, blue and alpha of the image of layer weights.
    layers: Vec<TerrainLayer>,
    /// One changes what those before it left.
    shapes: Vec<ShapeDescription>,
    roads: Vec<RoadDescription>,
}

fn read_layer_number(reader: &JsonObjectReader, key: &str, layer_count: usize) -> Result<usize> {
    let layer: u32 = reader.get_or_default(key)?;
    let layer = layer as usize;
    if layer < layer_count {
        return Ok(layer);
    }
    let message = format_args!("the terrain has {layer_count} layers, counted from 0");
    Err(reader.error(key, message))
}

fn read_shape(shape: &JsonObjectReader, layer_count: usize) -> Result<ShapeDescription> {
    let change: String = shape.required("change")?;
    let Some(change) = ShapeChange::from_name(&change) else {
        return Err(shape.error("change", "must be Dig or Fill"));
    };
    let points = shape.array("points", JsonObjectReader::fields)?;
    if points.is_empty() {
        return Err(shape.error("points", "needs one point at least"));
    }
    Ok(ShapeDescription {
        change,
        points,
        roughness_m: shape.get_or("roughness_m", 0.0)?,
        layer: read_layer_number(shape, "layer", layer_count)?,
    })
}

fn parse_description(text: &[u8]) -> Result<TerrainDescription> {
    let root = Json::parse(text)?;
    read_object(&root, "terrain", |terrain| {
        let layers: Vec<TerrainLayer> = terrain.array("layers", JsonObjectReader::fields)?;
        let count = layers.len();
        if count == 0 || count > MAX_MATERIAL_LAYERS {
            let message = format_args!("needs 1 to {MAX_MATERIAL_LAYERS} ground materials");
            return Err(terrain.error("layers", message));
        }
        let shapes = terrain.array("shapes", |shape| read_shape(shape, count))?;
        let roads = terrain.array("roads", |road| {
            let tunnel_layer = read_layer_number(road, "tunnel_layer", count)?;
            RoadDescription::read(road, tunnel_layer)
        })?;
        Ok(TerrainDescription {
            cell_size_m: terrain.required("cell_size_m")?,
            lowest_m: terrain.required("lowest_m")?,
            highest_m: terrain.required("highest_m")?,
            layers,
            shapes,
            roads,
        })
    })
}

fn read_layer_weights(png: &[u8], corner_counts: [u32; 2]) -> Result<Vec<u32>> {
    let image = read_image(png).context(TERRAIN_LAYERS_SUFFIX)?;
    let size = [image.width(), image.height()];
    if size != corner_counts {
        bail!(
            "{TERRAIN_LAYERS_SUFFIX} is {} x {}, but {TERRAIN_HEIGHTS_SUFFIX} is {} x {}",
            size[0],
            size[1],
            corner_counts[0],
            corner_counts[1]
        );
    }
    // An image without alpha becomes opaque below, which would fill the fourth layer.
    let kept = if image.color().has_alpha() { 4 } else { 3 };
    let normalized = |weights: [u8; 4]| {
        let weights = [0, 1, 2, 3].map(|it| if it < kept { weights[it] } else { 0 });
        let weights = Vec4::from_array(weights.map(f32::from));
        let sum = weights.element_sum();
        let weights = if sum > 0.0 { weights / sum } else { Vec4::X };
        pack_weights(weights)
    };
    let pixels = image.into_rgba8();
    Ok(pixels.pixels().map(|pixel| normalized(pixel.0)).collect())
}

fn pack_weights(weights: Vec4) -> u32 {
    let byte = |weight: f32| (weight.clamp(0.0, 1.0) * 255.0).round() as u8;
    u32::from_le_bytes(weights.to_array().map(byte))
}

/// Without an image of layers, the first layer covers everything.
fn read_heights(
    description: &TerrainDescription,
    heights_png: &[u8],
    layers_png: Option<&[u8]>,
) -> Result<Heights> {
    let image = read_image(heights_png).context(TERRAIN_HEIGHTS_SUFFIX)?;
    let has_16_bits = matches!(
        image,
        DynamicImage::ImageLuma16(_)
            | DynamicImage::ImageLumaA16(_)
            | DynamicImage::ImageRgb16(_)
            | DynamicImage::ImageRgba16(_)
    );
    if !has_16_bits {
        bail!(
            "{TERRAIN_HEIGHTS_SUFFIX}: it needs 16 bits per pixel; with 8 the ground would climb in steps"
        );
    }
    let image = image.into_luma16();
    let corner_counts = [image.width(), image.height()];
    if corner_counts
        .iter()
        .any(|count| !(2..=MOST_CORNERS_PER_SIDE).contains(count))
    {
        bail!("{TERRAIN_HEIGHTS_SUFFIX} has 2 to {MOST_CORNERS_PER_SIDE} pixels along each side");
    }
    let TerrainDescription {
        cell_size_m,
        lowest_m,
        highest_m,
        ..
    } = *description;
    if !(cell_size_m.is_finite() && cell_size_m > 0.0) {
        bail!("cell_size_m must be above 0");
    }
    if !(lowest_m.is_finite() && highest_m.is_finite() && highest_m > lowest_m) {
        bail!("highest_m must be above lowest_m");
    }
    let layer_weights_rgba8 = match layers_png {
        Some(png) => read_layer_weights(png, corner_counts)?,
        None => vec![pack_weights(Vec4::X); image.len()],
    };
    let height_of = |value: u16| {
        let share = f32::from(value) / f32::from(u16::MAX);
        lowest_m * (1.0 - share) + highest_m * share
    };
    Ok(Heights {
        corner_counts,
        cell_size_m,
        of_corners_m: image.into_raw().into_iter().map(height_of).collect(),
        layer_weights_rgba8,
    })
}

/// Short pieces, so that little ground around them is looked at.
fn cut_into_pieces(shapes: &[ShapeDescription], cell_size_m: f32) -> Vec<Piece> {
    const MOST_CELLS: f32 = 8.0;
    let mut pieces = Vec::new();
    for (number, shape) in shapes.iter().enumerate() {
        let ends = shape.points.iter().zip(shape.points.iter().skip(1));
        let alone = [(&shape.points[0], &shape.points[0])];
        let ways: Vec<_> = if shape.points.len() == 1 {
            alone.to_vec()
        } else {
            ends.collect()
        };
        for (from, to) in ways {
            let length_m = from.position_m.distance(to.position_m);
            let count = (length_m / (MOST_CELLS * cell_size_m)).ceil().max(1.0) as u32;
            let at = |step: u32| {
                let share = step as f32 / count as f32;
                let position = from.position_m.lerp(to.position_m, share);
                (
                    position,
                    from.radius_m + (to.radius_m - from.radius_m) * share,
                )
            };
            pieces.extend((0..count).map(|step| {
                let ((from, first_m), (to, second_m)) = (at(step), at(step + 1));
                Piece {
                    shape: number,
                    change: shape.change,
                    from,
                    to,
                    section: Section::Round {
                        radii_m: [first_m, second_m],
                    },
                    roughness_m: shape.roughness_m,
                    layer: shape.layer,
                }
            }));
        }
    }
    pieces
}

/// The vertex colors are the shares of the layers, Uv1 how deep feet sink into the mud there and which share is mud.
fn make_tile_mesh(tile: &GroundMesh, layers: &[TerrainLayer], material_path: &str) -> RawMesh {
    let value_of = |value: fn(&TerrainLayer) -> f32| {
        let values = [0, 1, 2, 3].map(|layer| layers.get(layer).map_or(0.0, value));
        Vec4::from_array(values)
    };
    let mud_depths_m = value_of(|layer| layer.mud_depth_m);
    let is_mud = value_of(|layer| f32::from(layer.mud_depth_m > 0.0));
    let vertices = tile.vertices.iter().map(|vertex| {
        let normal = vertex.normal;
        let tangent = Vec3::new(normal.y, -normal.x, 0.0).normalize_or(Vec3::X);
        RawVertex {
            position: vertex.position.to_array(),
            normal: normal.to_array(),
            tangent: tangent.extend(1.0).to_array(),
            uv0: [vertex.position.x, vertex.position.z],
        }
    });
    let extra_vertices = tile.vertices.iter().map(|vertex| ExtraVertex {
        color0_rgba8: pack_weights(vertex.layer_weights),
        uv1: [
            vertex.layer_weights.dot(mud_depths_m),
            vertex.layer_weights.dot(is_mud),
        ],
        ..ExtraVertex::default()
    });
    RawMesh {
        vertices: vertices.collect(),
        extra_vertices: extra_vertices.collect(),
        vertex_flags: vertex_flag::HAS_EXTRA_STREAM
            | vertex_flag::HAS_COLOR0
            | vertex_flag::HAS_TEXTURE_COORDINATE1,
        indices: tile.triangles.as_flattened().to_vec(),
        material_paths: vec![material_path.to_owned()],
        is_ground_tile: true,
        ..RawMesh::default()
    }
}

fn make_material(key: String, layers: &[TerrainLayer]) -> Material {
    // The shader tells places apart up to 1024 m and shows each picture at 3/4 of its rate as well.
    const PATTERN_PERIOD_M: f32 = 256.0;
    let mut material = Material {
        logical_path: key,
        custom_shader: Some("engine://shaders/TerrainSurface.slang".to_owned()),
        ..Material::default()
    };
    let slots = material.layer_materials.iter_mut();
    let sizes = material.record.custom_params.iter_mut();
    for ((path, size_m), layer) in slots.zip(sizes).zip(layers) {
        let repeats = (PATTERN_PERIOD_M / layer.tile_size_m).round();
        layer.material_asset_path.as_str().clone_into(path);
        *size_m = PATTERN_PERIOD_M / repeats.max(1.0);
    }
    material
}

/// A part of the model that a terrain becomes.
struct TerrainPart {
    name: String,
    /// What a road is made of; that of the ground is said by the `Collider` that uses the terrain.
    surface: Option<String>,
    mesh: RawMesh,
}

fn make_parts(
    description: &TerrainDescription,
    mut heights: Heights,
    material_key: &str,
) -> Result<Vec<TerrainPart>> {
    let cell_size_m = heights.cell_size_m;
    let tile_m = tile_size_m(cell_size_m);
    let mut pieces = cut_into_pieces(&description.shapes, cell_size_m);
    let roads = lay_roads(&description.roads, description.shapes.len(), &mut heights)?;
    pieces.extend(roads.tunnels);
    let volume = make_volume(&heights, &pieces);
    let ground = make_ground(&heights, &volume)?;
    let half_size_m = heights.half_size_m();
    let first_tile = (half_size_m / -tile_m).floor();
    let name_of = |kind: &str, tile: [i32; 2]| {
        let from_first = Vec2::new(tile[0] as f32, tile[1] as f32) - first_tile;
        format!("{kind}_{}_{}", from_first.x, from_first.y)
    };
    let tiles = split_into_tiles(&ground, tile_m).into_iter();
    let mut parts: Vec<TerrainPart> = tiles
        .map(|(tile, mesh)| TerrainPart {
            name: name_of("tile", tile),
            surface: None,
            mesh: make_tile_mesh(&mesh, &description.layers, material_key),
        })
        .collect();
    let mut of_tile: BTreeMap<([i32; 2], String), RoadMesh> = BTreeMap::new();
    for road in roads.meshes {
        road.split_into_tiles(tile_m, &mut of_tile);
    }
    parts.extend(of_tile.into_iter().map(|((tile, surface), road)| {
        let name = name_of("road", tile);
        TerrainPart {
            name: format!("{name}_{}", surface.to_ascii_lowercase()),
            surface: Some(surface),
            mesh: road.into_raw_mesh(),
        }
    }));
    Ok(parts)
}

#[derive(Default)]
pub struct TerrainCookSummary {
    pub key: String,
    pub part_count: usize,
    pub triangle_count: usize,
    pub skipped_up_to_date: usize,
    /// The images that the cook read beside the file.
    pub companion_files: Vec<String>,
}

/// The name of the input ends in `.terrain.json`.
pub fn cook_terrain_file(
    input: &Path,
    output: &Path,
    key: Option<&str>,
    force: bool,
) -> Result<TerrainCookSummary> {
    let name = files::file_name_text(input);
    let key = files::choose_key(key, "terrains", input)?;
    let text = read_file(input)?;
    let description = parse_description(&text)?;
    let stem = &name[..name.len() - TERRAIN_SUFFIX.len()];
    let beside = |suffix| input.with_file_name(format!("{stem}{suffix}"));
    let heights_file = beside(TERRAIN_HEIGHTS_SUFFIX);
    let heights_png = read_file(&heights_file)?;
    let mut companion_files = vec![path_text(&heights_file)];
    let layers_file = beside(TERRAIN_LAYERS_SUFFIX);
    let layers_png = if layers_file.exists() {
        companion_files.push(path_text(&layers_file));
        Some(read_file(&layers_file)?)
    } else {
        None
    };
    let heights = read_heights(&description, &heights_png, layers_png.as_deref())?;

    let material_key = format!("{key}/material");
    let material = make_material(material_key.clone(), &description.layers);
    let material = cook_material_data(&material, Uuid::from_name(&material_key))?;
    let parts = make_parts(&description, heights, &material_key)?;
    let cook_part = |part: &TerrainPart| {
        let vertices = bytemuck::cast_slice::<_, u8>(&part.mesh.vertices);
        cook_mesh_data(&part.mesh, content_hash(vertices)).context(&part.name)
    };
    let cooked: Vec<Cooked> = parts.par_iter().map(cook_part).collect::<Result<_>>()?;

    let mut summary = TerrainCookSummary {
        part_count: parts.len(),
        triangle_count: parts.iter().map(|part| part.mesh.indices.len() / 3).sum(),
        companion_files,
        ..TerrainCookSummary::default()
    };
    for cooked in cooked.iter().chain([&material]) {
        let is_there = files::write_cooked_file(output, cooked, force)?;
        summary.skipped_up_to_date += usize::from(is_there);
    }
    let mut nodes = Json::array();
    for part in &parts {
        let mut node = json_object! {
            "name": part.name.as_str(),
            "mesh": format!("{key}/{}", part.name),
            "matrix": Mat4::IDENTITY.to_cols_array().to_vec(),
        };
        if let Some(surface) = &part.surface {
            node.set("surface", surface.as_str());
        }
        nodes.push(node);
    }
    update_manifest(output, |manifest| {
        let assets = manifest["assets"].members_mut();
        assets.retain(|asset, _| !plana_asset::manifest::is_asset_of_source(asset, &key));
        assets.insert(
            material_key.clone(),
            manifest_asset_entry(material.hash, AssetKind::Material),
        );
        for (part, cooked) in parts.iter().zip(&cooked) {
            let entry = manifest_asset_entry(cooked.hash, AssetKind::Mesh);
            assets.insert(format!("{key}/{}", part.name), entry);
        }
        manifest["models"].set(&key, json_object! { "nodes": nodes });
    })?;
    summary.key = key;
    Ok(summary)
}
