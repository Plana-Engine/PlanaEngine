//! The folds of a garment in example poses, which the renderer mixes for the pose of the moment.

use bytemuck::{CheckedBitPattern, NoUninit, Pod, Zeroable};
use plana_core::bail;
use plana_core::error::Result;
use plana_core::math::{Quat, Vec3};
use plana_core::reflect::NamedEnum;
use plana_core::uuid::Uuid;

use crate::fold_poses::{
    ArmTurns, BodySide, FoldExample, FoldParts, LegTurns, PoseWeights, fold_examples,
};
use crate::format::{AssetKind, Container, chunk};
use crate::metadata::all_finite;

/// Texels along a side of the folds of a garment.
pub const FOLD_MAP_TEXELS: u32 = 384;
/// Only tiles with folds are stored. Whole blocks of 4.
pub const FOLD_TILE_TEXELS: u32 = 12;
pub const FOLD_TILES_PER_ROW: u32 = FOLD_MAP_TEXELS / FOLD_TILE_TEXELS;
pub const FOLD_ATLAS_TILES_PER_ROW: u32 = 128;

#[derive(Clone, Copy, Debug, PartialEq, Eq, NamedEnum, NoUninit, CheckedBitPattern)]
#[repr(u32)]
pub enum Fabric {
    Cotton = 1,
    Knit = 2,
    Leather = 3,
    /// Lies close to the legs; folds only behind the knee.
    Stocking = 4,
}

#[derive(Clone, Copy, Debug, PartialEq, Pod, Zeroable)]
#[repr(C)]
pub struct FoldArmBones {
    pub upper: u32,
    pub lower: u32,
    /// Where the bones point in the mesh.
    pub upper_direction: [f32; 3],
    pub lower_direction: [f32; 3],
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Pod, Zeroable)]
#[repr(C)]
pub struct FoldLegBones {
    pub upper: u32,
    pub lower: u32,
}

/// The joints whose turns choose the examples. Left before right.
#[derive(Clone, Copy, Debug, PartialEq, Pod, Zeroable)]
#[repr(C)]
pub struct FoldBones {
    pub hips: u32,
    pub chest: u32,
    pub arms: [FoldArmBones; 2],
    pub legs: [FoldLegBones; 2],
}

#[derive(Clone, Copy, Debug, PartialEq, NoUninit, CheckedBitPattern)]
#[repr(C)]
pub struct ClothFoldsHeader {
    pub fabric: Fabric,
    pub covers_arms_and_waist: u32,
    pub covers_legs: u32,
    /// 2 where the left and the right half of the garment share their texels: first those whose texture is mirrored.
    pub layer_count: u32,
    /// In the atlas, with those that fill its last row.
    pub tile_count: u32,
    /// The map covers only the square of the texture that has folds.
    pub first_uv: [f32; 2],
    pub uv_size: f32,
    pub bones: FoldBones,
}

#[derive(Clone, Debug)]
pub struct ClothFolds {
    pub logical_path: String,
    pub content_hash: Uuid,
    pub header: ClothFoldsHeader,
    pub examples: Vec<FoldExample>,
    /// For each tile of each layer the place of its first entry in `entries`, then the end.
    pub entry_starts: Vec<u32>,
    /// The example in the upper 8 bits and its tile of the atlas in the lower 24.
    pub entries: Vec<u32>,
    /// BC7. The slope of the folds along the tangent and the bitangent, how deep in a fold, and how strong the folds
    /// around are.
    pub atlas: Vec<u8>,
}

impl ClothFolds {
    pub fn read(logical_path: &str, bytes: &[u8]) -> Result<Self> {
        let container = Container::open(bytes, &[AssetKind::ClothFolds])?;
        let header: ClothFoldsHeader = container.record(chunk::CLOTH_FOLDS_HEADER)?;
        if !(1..=2).contains(&header.layer_count)
            || !header.tile_count.is_multiple_of(FOLD_ATLAS_TILES_PER_ROW)
            || header.tile_count == 0
        {
            bail!("a bad count of layers or tiles");
        }
        let [u, v] = header.first_uv;
        if !all_finite(&[u, v, header.uv_size]) || header.uv_size <= 0.0 {
            bail!("the folds cover no part of the texture");
        }
        let directions = header
            .bones
            .arms
            .map(|arm| [arm.upper_direction, arm.lower_direction]);
        if !all_finite(directions.as_flattened().as_flattened()) {
            bail!("an arm points nowhere");
        }
        let examples = fold_examples(FoldParts {
            arms_and_waist: header.covers_arms_and_waist != 0,
            legs: header.covers_legs != 0,
        });
        let map_tiles = FOLD_TILES_PER_ROW * FOLD_TILES_PER_ROW * header.layer_count;
        let entry_starts: Vec<u32> =
            container.array(chunk::CLOTH_FOLDS_TILES, u64::from(map_tiles) + 1)?;
        let entry_count = entry_starts.last().copied().unwrap_or(0);
        let entries: Vec<u32> =
            container.array(chunk::CLOTH_FOLDS_ENTRIES, u64::from(entry_count))?;
        let is_known = |&entry: &u32| {
            entry & 0x00FF_FFFF < header.tile_count && ((entry >> 24) as usize) < examples.len()
        };
        if !entry_starts.is_sorted() || !entries.iter().all(is_known) {
            bail!("a tile names folds that are not there");
        }
        let atlas_bytes = u64::from(header.tile_count) * u64::from(FOLD_TILE_TEXELS).pow(2);
        Ok(Self {
            logical_path: logical_path.to_owned(),
            content_hash: container.content_hash(),
            header,
            examples,
            entry_starts,
            entries,
            atlas: container.array(chunk::CLOTH_FOLDS_ATLAS, atlas_bytes)?,
        })
    }

    /// How much of each example the pose is. `turn_of` says how far a joint is turned from where the mesh rests.
    pub fn weigh_examples(&self, turn_of: impl Fn(u32) -> Quat) -> Vec<f32> {
        let bones = &self.header.bones;
        let mut found = PoseWeights::new(&self.examples);
        if self.header.covers_arms_and_waist != 0 {
            let chest = turn_of(bones.chest);
            found.add_waist(chest, turn_of(bones.hips));
            for (side, arm) in BodySide::BOTH.into_iter().zip(&bones.arms) {
                let turns = ArmTurns {
                    chest,
                    upper: turn_of(arm.upper),
                    lower: turn_of(arm.lower),
                    rest_upper_direction: Vec3::from(arm.upper_direction),
                    rest_lower_direction: Vec3::from(arm.lower_direction),
                };
                found.add_arm(side, &turns);
            }
        }
        if self.header.covers_legs != 0 {
            for (side, leg) in BodySide::BOTH.into_iter().zip(&bones.legs) {
                let turns = LegTurns {
                    upper: turn_of(leg.upper),
                    lower: turn_of(leg.lower),
                };
                found.add_leg(side, &turns);
            }
        }
        found.weights
    }
}
