//! A `.terrain.json` with its height image and its image of layer weights, both beside it.

use std::path::Path;

use stb_image_nrp::{Channels, LoadError, LoadOptions};

use crate::files::{self, CookedFile};
use crate::format::{self, AssetKind, Chunk, Cooked, TerrainHeader, chunk};
use plana_asset::manifest::check_asset_key;
use plana_asset::terrain::Terrain;
use plana_core::bail;
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::reader::JsonObjectReader;
use plana_core::uuid::Uuid;
use plana_platform::disk::{path_text, read_file};

const FILE_SUFFIX: &str = ".terrain.json";
const HEIGHTS_SUFFIX: &str = ".terrain.heights.png";
const LAYERS_SUFFIX: &str = ".terrain.layers.png";
const ONLY_FIRST_LAYER: u32 = 0x0000_00FF;

#[derive(Clone, Copy, Debug, Default)]
pub struct TerrainDescription {
    pub cell_size_m: f32,
    /// Where the height image is black.
    pub lowest_m: f32,
    /// Where the height image is white.
    pub highest_m: f32,
}

pub fn parse_description(text: &[u8]) -> Result<TerrainDescription> {
    let root = Json::parse(text)?;
    let mut description = TerrainDescription::default();
    let mut reader = JsonObjectReader::new(&root, "terrain");
    reader.read_required("CellSizeM", &mut description.cell_size_m);
    reader.read_required("LowestM", &mut description.lowest_m);
    reader.read_required("HighestM", &mut description.highest_m);
    reader.finish()?;
    Ok(description)
}

fn image_error(suffix: &str, error: LoadError) -> Error {
    Error::invalid(format!("{suffix}: {error}"))
}

fn read_layers(png: &[u8], header: &TerrainHeader) -> Result<Vec<u32>> {
    let image = stb_image_nrp::load(png, Some(Channels::Rgba), &LoadOptions::default())
        .map_err(|error| image_error(LAYERS_SUFFIX, error))?;
    if (image.width, image.height) != (header.sample_count_x, header.sample_count_z) {
        bail!(
            "{LAYERS_SUFFIX} is {} x {}, but {HEIGHTS_SUFFIX} is {} x {}",
            image.width,
            image.height,
            header.sample_count_x,
            header.sample_count_z
        );
    }
    // The reader makes images without alpha opaque, which would fill the fourth layer.
    let kept = if image.channels_in_file == Channels::Rgba {
        u32::MAX
    } else {
        0x00FF_FFFF
    };
    let (pixels, _) = image.data.as_chunks();
    Ok(pixels
        .iter()
        .map(|&rgba| u32::from_le_bytes(rgba) & kept)
        .collect())
}

/// Without an image of layers, the first layer covers everything.
pub fn make_terrain(
    description: &TerrainDescription,
    heights_png: &[u8],
    layers_png: Option<&[u8]>,
) -> Result<Terrain> {
    if !stb_image_nrp::is_16_bit(heights_png) {
        bail!(
            "{HEIGHTS_SUFFIX}: it needs 16 bits per pixel; with 8 the ground would climb in steps"
        );
    }
    let image = stb_image_nrp::load_16(heights_png, Some(Channels::Grey), &LoadOptions::default())
        .map_err(|error| image_error(HEIGHTS_SUFFIX, error))?;
    let header = TerrainHeader {
        sample_count_x: image.width,
        sample_count_z: image.height,
        cell_size_m: description.cell_size_m,
        lowest_m: description.lowest_m,
        highest_m: description.highest_m,
    };
    header.check()?;
    let layer_weights_rgba8 = match layers_png {
        Some(png) => read_layers(png, &header)?,
        None => vec![ONLY_FIRST_LAYER; image.data.len()],
    };
    Ok(Terrain {
        header,
        heights: image.data,
        layer_weights_rgba8,
        ..Terrain::default()
    })
}

fn pack(terrain: &Terrain, source_hash: Uuid) -> Result<Cooked> {
    let chunks = [
        Chunk::new(chunk::TERRAIN_HEADER, bytemuck::bytes_of(&terrain.header)),
        Chunk::new(
            chunk::TERRAIN_HEIGHTS,
            bytemuck::cast_slice(&terrain.heights),
        ),
        Chunk::new(
            chunk::TERRAIN_LAYERS,
            bytemuck::cast_slice(&terrain.layer_weights_rgba8),
        ),
    ];
    format::serialize_container(AssetKind::Terrain, source_hash, &chunks)
}

pub fn is_terrain_file_name(name: &str) -> bool {
    name.len() > FILE_SUFFIX.len() && name.to_ascii_lowercase().ends_with(FILE_SUFFIX)
}

pub struct TerrainCookSummary {
    pub key: String,
    pub header: TerrainHeader,
    pub file: CookedFile,
    /// The images that the cook read beside the file.
    pub companion_files: Vec<String>,
}

/// The name of the input ends in `.terrain.json`.
pub fn cook_terrain_file(
    input: &Path,
    output: &Path,
    key: &str,
    force: bool,
) -> Result<TerrainCookSummary> {
    let name = files::file_name_text(input);
    let key = if key.is_empty() {
        format!("engine://terrain/{name}")
    } else {
        key.to_owned()
    };
    check_asset_key(&key)?;
    let description = parse_description(&read_file(input)?)?;
    let stem = &name[..name.len() - FILE_SUFFIX.len()];
    let beside = |suffix| input.with_file_name(format!("{stem}{suffix}"));
    let heights_file = beside(HEIGHTS_SUFFIX);
    let heights_png = read_file(&heights_file)?;
    let mut companion_files = vec![path_text(&heights_file)];
    let layers_file = beside(LAYERS_SUFFIX);
    let layers_png = if layers_file.exists() {
        companion_files.push(path_text(&layers_file));
        Some(read_file(&layers_file)?)
    } else {
        None
    };

    let terrain = make_terrain(&description, &heights_png, layers_png.as_deref())?;
    let cooked = pack(&terrain, format::content_hash(&heights_png))?;
    let file = files::write_cooked_asset(output, &key, AssetKind::Terrain, &cooked, force)?;
    Ok(TerrainCookSummary {
        key,
        header: terrain.header,
        file,
        companion_files,
    })
}
