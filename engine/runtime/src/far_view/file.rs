//! The far view of a level as its file holds it.

use plana_core::asset_path::TexturePath;
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{DVec3, Vec2, Vec3, Vec4, WorldPosition};
use plana_core::string_id::StringId;
use plana_render::scene::{
    LightGlow, LocalLight, LocalLightShape, ObjectShape, SceneObject, ShadingOverride, SpotLight,
};

use super::{Block, Cell, FarView, Tile, far_object, mesh_of};
use crate::entity_bounds::Bounds;

const SHADINGS: [ShadingOverride; 4] = [
    ShadingOverride::FromMaterial,
    ShadingOverride::LitPbr,
    ShadingOverride::Unlit,
    ShadingOverride::Toon,
];

fn broken() -> Error {
    Error::invalid("the far view of the level file is broken")
}

pub(crate) fn numbers(values: impl IntoIterator<Item = f64>) -> Json {
    Json::Array(values.into_iter().map(Json::from).collect())
}
fn small_numbers(values: impl IntoIterator<Item = f32>) -> Json {
    numbers(values.into_iter().map(f64::from))
}

/// As many numbers as the caller has names for.
pub(crate) fn read_numbers<const N: usize>(json: &Json) -> Result<[f64; N]> {
    let values: Option<Vec<_>> = json.elements().iter().map(Json::as_f64).collect();
    let values = values.and_then(|values| values.try_into().ok());
    values.ok_or_else(broken)
}
fn read_small_numbers<const N: usize>(json: &Json) -> Result<[f32; N]> {
    Ok(read_numbers(json)?.map(|value| value as f32))
}

pub(crate) fn position_to_json(position: WorldPosition) -> Json {
    numbers(position.offset_from(WorldPosition::default()).to_array())
}
fn read_position(json: &Json) -> Result<WorldPosition> {
    Ok(WorldPosition::default() + DVec3::from_array(read_numbers(json)?))
}

pub(crate) fn bounds_to_json(bounds: &Bounds) -> Json {
    numbers(
        bounds
            .min
            .to_array()
            .into_iter()
            .chain(bounds.max.to_array()),
    )
}
pub(crate) fn read_bounds(json: &Json) -> Result<Bounds> {
    let [a, b, c, d, e, f] = read_numbers(json)?;
    Ok(Bounds {
        min: DVec3::new(a, b, c),
        max: DVec3::new(d, e, f),
    })
}

fn object_to_json(object: &SceneObject) -> Json {
    let mesh = mesh_of(object).expect("a merged mesh is a cooked one");
    let shading = SHADINGS.iter().position(|it| *it == object.shading);
    json_object! {
        "mesh": mesh.text(),
        "number": u64::MAX - object.entity_id,
        "position": position_to_json(object.placement.position),
        "shader_params": small_numbers(object.shader_params.to_array()),
        "uv_scale": small_numbers(object.uv_scale.to_array()),
        "shading": shading.unwrap_or(0),
        "cast_shadows": object.cast_shadows,
    }
}
fn read_object(json: &Json) -> Result<SceneObject> {
    let mesh = json["mesh"].as_str().ok_or_else(broken)?;
    let number = json["number"].as_u64().ok_or_else(broken)?;
    let shape = ObjectShape::Cooked(StringId::new(mesh));
    let mut object = far_object(number, shape, read_position(&json["position"])?);
    object.shader_params = Vec4::from_array(read_small_numbers(&json["shader_params"])?);
    object.uv_scale = Vec2::from_array(read_small_numbers(&json["uv_scale"])?);
    let shading = json["shading"].as_usize().and_then(|it| SHADINGS.get(it));
    object.shading = *shading.ok_or_else(broken)?;
    object.cast_shadows = json["cast_shadows"].as_bool().ok_or_else(broken)?;
    Ok(object)
}

fn tile_to_json(tile: &Tile) -> Json {
    json_object! {
        "bounds": bounds_to_json(&tile.bounds),
        "objects": Json::Array(tile.objects.iter().map(object_to_json).collect()),
    }
}
fn read_tile(json: &Json) -> Result<Tile> {
    let objects = json["objects"].elements().iter().map(read_object);
    Ok(Tile {
        bounds: read_bounds(&json["bounds"])?,
        objects: objects.collect::<Result<_>>()?,
    })
}

/// `None` for a shape that no far light has.
fn light_to_json(light: &LocalLight) -> Option<Json> {
    let mut json = json_object! {
        "position": position_to_json(light.position),
        "look": small_numbers(
            [light.direction, light.right, light.color].into_iter().flat_map(|it| it.to_array())
                .chain([light.intensity, light.range_m, light.volumetric_scale]),
        ),
    };
    match &light.shape {
        LocalLightShape::Point => {}
        LocalLightShape::Spot(spot) => {
            let cones = [spot.inner_cone_radians, spot.outer_cone_radians];
            json.set("spot", small_numbers(cones));
            let cookie = spot.cookie_texture.as_ref();
            json.set("cookie", cookie.map(|path| path.as_str().to_owned()));
        }
        LocalLightShape::Rect { .. } => return None,
    }
    Some(json)
}
fn read_light(json: &Json) -> Result<LocalLight> {
    let shape = match json.get("spot") {
        None => LocalLightShape::Point,
        Some(cones) => {
            let [inner_cone_radians, outer_cone_radians] = read_small_numbers(cones)?;
            LocalLightShape::Spot(SpotLight {
                inner_cone_radians,
                outer_cone_radians,
                cookie_texture: json["cookie"].as_str().map(TexturePath::from_text),
                ..SpotLight::default()
            })
        }
    };
    let [
        a,
        b,
        c,
        d,
        e,
        f,
        g,
        h,
        i,
        intensity,
        range_m,
        volumetric_scale,
    ] = read_small_numbers(&json["look"])?;
    Ok(LocalLight {
        direction: Vec3::new(a, b, c),
        right: Vec3::new(d, e, f),
        color: Vec3::new(g, h, i),
        intensity,
        range_m,
        volumetric_scale,
        ..LocalLight::new(shape, read_position(&json["position"])?)
    })
}

fn glow_to_json(glow: &LightGlow) -> Json {
    let look = glow.intensity.to_array().into_iter().chain([glow.size_m]);
    json_object! {
        "position": position_to_json(glow.position), "look": small_numbers(look),
    }
}
fn read_glow(json: &Json) -> Result<LightGlow> {
    let [r, g, b, size_m] = read_small_numbers(&json["look"])?;
    Ok(LightGlow {
        position: read_position(&json["position"])?,
        intensity: Vec3::new(r, g, b),
        size_m,
    })
}

fn cell_to_json(cell: &Cell) -> Option<Json> {
    let lights: Option<Vec<_>> = cell.lights.iter().map(light_to_json).collect();
    let meshes: Vec<_> = cell
        .meshes
        .iter()
        .map(|mesh| mesh.text().to_owned())
        .collect();
    Some(json_object! {
        "unit": cell.unit,
        "tile": tile_to_json(&cell.tile),
        "meshes": meshes,
        "lights": Json::Array(lights?),
        "glows": Json::Array(cell.glows.iter().map(glow_to_json).collect()),
    })
}
fn read_cell(json: &Json) -> Result<Cell> {
    let lights = json["lights"].elements().iter().map(read_light);
    let glows = json["glows"].elements().iter().map(read_glow);
    Ok(Cell {
        unit: json["unit"].as_usize().ok_or_else(broken)?,
        tile: read_tile(&json["tile"])?,
        meshes: json["meshes"].texts().map(StringId::new).collect(),
        lights: lights.collect::<Result<_>>()?,
        glows: glows.collect::<Result<_>>()?,
    })
}

fn block_to_json(block: &Block) -> Json {
    json_object! {
        "tile": tile_to_json(&block.tile),
        "from_m": block.from_m,
        "cells": block.cells.clone(),
        "blocks": Json::Array(block.blocks.iter().map(block_to_json).collect()),
    }
}
fn read_block(json: &Json) -> Result<Block> {
    let cells = json["cells"].elements().iter().map(Json::as_usize);
    let blocks = json["blocks"].elements().iter().map(read_block);
    Ok(Block {
        tile: read_tile(&json["tile"])?,
        from_m: json["from_m"].as_f64().ok_or_else(broken)?,
        cells: cells.collect::<Option<_>>().ok_or_else(broken)?,
        blocks: blocks.collect::<Result<_>>()?,
    })
}

impl FarView {
    /// `None` when it has something that `from_json` could not give back.
    pub fn to_json(&self) -> Option<Json> {
        let cells: Option<Vec<_>> = self.cells.iter().map(cell_to_json).collect();
        Some(json_object! {
            "cells": Json::Array(cells?),
            "blocks": Json::Array(self.blocks.iter().map(block_to_json).collect()),
        })
    }
    pub fn from_json(json: &Json) -> Result<Self> {
        let cells = json["cells"].elements().iter().map(read_cell);
        let blocks = json["blocks"].elements().iter().map(read_block);
        Ok(Self {
            cells: cells.collect::<Result<_>>()?,
            blocks: blocks.collect::<Result<_>>()?,
        })
    }
}
