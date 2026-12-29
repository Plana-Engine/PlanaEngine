//! The pieces that a model breaks into, cut by the cooker.

use bytemuck::{CheckedBitPattern, NoUninit, Pod, Zeroable};
use plana_core::asset_path::PrefabPath;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::reflect::NamedEnum;
use plana_core::uuid::Uuid;

use crate::format::{AssetKind, Container, chunk};
use crate::metadata::{all_finite, read_metadata};

/// How a model breaks: the form of its pieces, what they weigh and what their inside looks like.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum, NoUninit, CheckedBitPattern)]
#[repr(u32)]
pub enum FractureMaterial {
    #[default]
    /// Chunks with rough faces.
    Stone = 1,
    /// Long splinters along the longest side of the model.
    Wood = 2,
    /// Many small shards with smooth faces.
    Glass = 3,
    /// A few large torn parts.
    Metal = 4,
}

impl FractureMaterial {
    pub fn density_kg_m3(self) -> f32 {
        match self {
            Self::Stone => 2400.0,
            Self::Wood => 700.0,
            Self::Glass => 2500.0,
            Self::Metal => 7800.0,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, NoUninit, CheckedBitPattern)]
#[repr(C)]
pub struct FractureHeader {
    pub material: FractureMaterial,
    pub piece_count: u32,
    pub bond_count: u32,
    pub corner_count: u32,
    pub index_count: u32,
}

/// Its mesh and its hull count from its center of mass.
#[derive(Clone, Copy, Debug, PartialEq, Pod, Zeroable)]
#[repr(C)]
pub struct PieceRecord {
    /// In the space of the model.
    pub center_m: [f32; 3],
    pub volume_m3: f32,
    pub first_corner: u32,
    pub corner_count: u32,
    pub first_index: u32,
    pub index_count: u32,
}

/// Two pieces that hold on to each other until one of them comes loose. The lower number first.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Pod, Zeroable)]
#[repr(C)]
pub struct Bond {
    pub pieces: [u32; 2],
}

#[derive(Clone, Copy, Debug)]
pub struct Piece<'a> {
    pub center_m: [f32; 3],
    pub volume_m3: f32,
    /// The mesh that draws it.
    pub mesh_path: &'a str,
    /// A closed convex hull, from the center.
    pub hull_corners: &'a [[f32; 3]],
    pub hull_triangles: &'a [[u32; 3]],
}

#[derive(Clone, Debug)]
pub struct Fracture {
    pub logical_path: String,
    pub content_hash: Uuid,
    pub material: FractureMaterial,
    pub bonds: Vec<Bond>,
    /// The dust and crumbs where pieces come loose.
    pub dust: PrefabPath,
    pieces: Vec<PieceRecord>,
    mesh_paths: Vec<String>,
    corners: Vec<[f32; 3]>,
    triangles: Vec<[u32; 3]>,
}

/// Where the cooker puts the pieces of a model.
pub fn fracture_key(model: &str) -> String {
    format!("{model}/fracture")
}

impl Fracture {
    pub const MOST_PIECES: u32 = 256;

    pub fn read(logical_path: &str, bytes: &[u8]) -> Result<Self> {
        const MOST_NUMBERS: u32 = 1 << 20;
        let container = Container::open(bytes, &[AssetKind::Fracture])?;
        let header: FractureHeader = container.record(chunk::FRACTURE_HEADER)?;
        if !(2..=Self::MOST_PIECES).contains(&header.piece_count)
            || header.bond_count > header.piece_count * header.piece_count
            || header.corner_count > MOST_NUMBERS
            || header.index_count > MOST_NUMBERS
            || !header.index_count.is_multiple_of(3)
        {
            bail!("a bad count of pieces, bonds or hull corners");
        }
        let pieces: Vec<PieceRecord> =
            container.array(chunk::FRACTURE_PIECES, header.piece_count.into())?;
        let bonds: Vec<Bond> = container.array(chunk::FRACTURE_BONDS, header.bond_count.into())?;
        let corners: Vec<[f32; 3]> =
            container.array(chunk::FRACTURE_CORNERS, header.corner_count.into())?;
        let triangles: Vec<[u32; 3]> =
            container.array(chunk::FRACTURE_INDICES, u64::from(header.index_count / 3))?;
        let names = container.chunk(chunk::JSON_METADATA).unwrap_or(b"{}");
        let (mesh_paths, dust): (Vec<String>, PrefabPath) = read_metadata(names, |names| {
            Ok((names.required("mesh_paths")?, names.required("dust")?))
        })?;
        if mesh_paths.len() != pieces.len() {
            bail!("a piece without a mesh");
        }
        if !all_finite(corners.as_flattened()) {
            bail!("a hull corner that is nowhere");
        }
        for piece in &pieces {
            let fits = |first: u32, count: u32, all: u32| {
                first.checked_add(count).is_some_and(|end| end <= all)
            };
            if !fits(piece.first_corner, piece.corner_count, header.corner_count)
                || !fits(piece.first_index, piece.index_count, header.index_count)
                || !piece.first_index.is_multiple_of(3)
                || !piece.index_count.is_multiple_of(3)
                || !all_finite(&piece.center_m)
                || !(piece.volume_m3.is_finite() && piece.volume_m3 > 0.0)
            {
                bail!("a piece with a bad hull, place or volume");
            }
            let first = piece.first_index as usize / 3;
            let of_piece = &triangles[first..first + piece.index_count as usize / 3];
            if of_piece
                .as_flattened()
                .iter()
                .any(|&index| index >= piece.corner_count)
            {
                bail!("a hull names a corner that is not there");
            }
        }
        let is_known =
            |bond: &Bond| bond.pieces[0] < bond.pieces[1] && bond.pieces[1] < header.piece_count;
        if !bonds.iter().all(is_known) {
            bail!("a bond names a piece that is not there");
        }
        Ok(Self {
            logical_path: logical_path.to_owned(),
            content_hash: container.content_hash(),
            material: header.material,
            bonds,
            dust,
            pieces,
            mesh_paths,
            corners,
            triangles,
        })
    }

    pub fn piece_count(&self) -> usize {
        self.pieces.len()
    }
    pub fn piece(&self, index: usize) -> Piece<'_> {
        let record = &self.pieces[index];
        let corner = record.first_corner as usize;
        let triangle = record.first_index as usize / 3;
        Piece {
            center_m: record.center_m,
            volume_m3: record.volume_m3,
            mesh_path: &self.mesh_paths[index],
            hull_corners: &self.corners[corner..corner + record.corner_count as usize],
            hull_triangles: &self.triangles[triangle..triangle + record.index_count as usize / 3],
        }
    }
    pub fn pieces(&self) -> impl Iterator<Item = Piece<'_>> {
        (0..self.pieces.len()).map(|index| self.piece(index))
    }
    pub fn mesh_paths(&self) -> &[String] {
        &self.mesh_paths
    }
}
