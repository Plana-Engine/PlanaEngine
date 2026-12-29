//! The `.passet` container and the records in it.

use bytemuck::{CheckedBitPattern, NoUninit, Pod, Zeroable};

use plana_core::NamedEnum;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::hash::mix_bits;
use plana_core::math::{Vec3, safe_normalize};
use plana_core::uuid::Uuid;

pub const CONTAINER_MAGIC: u32 = 0x5453_4150;
pub const SCHEMA_VERSION: u32 = 16;
pub const MANIFEST_SCHEMA_VERSION: u32 = 3;
pub const MAX_MESH_LODS: usize = 4;
pub const MAX_CONTAINER_CHUNKS: usize = 4096;
pub const MAX_SKELETON_JOINTS: usize = 4096;
pub const MAX_MORPH_TARGETS: u32 = 512;

pub mod chunk {
    macro_rules! chunks {
        ($($name:ident = $text:literal;)*) => { $(pub const $name: u32 = u32::from_le_bytes(*$text);)* };
    }
    chunks! {
        MESH_HEADER = b"MSHD"; SUBMESH_TABLE = b"SUBM"; MATERIAL_REF_TABLE = b"MREF"; VERTEX_BASE = b"VTX0";
        VERTEX_EXTRA = b"VTX1"; VERTEX_SKIN = b"SKN0"; MORPH_TARGET_TABLE = b"MRHD"; MORPH_TARGET_NAMES = b"MRNM";
        VERTEX_MORPH = b"MRP0"; INDICES = b"IDX0"; MESH_EMISSION = b"EMIT";
        TEXTURE_HEADER = b"TXHD"; TEXTURE_MIP = b"MIPS";
        MATERIAL_HEADER = b"MTHD"; JSON_METADATA = b"META";
        SKELETON_HEADER = b"SKHD"; SKELETON_JOINTS = b"SKJT"; SKELETON_NAMES = b"SKNM"; SKELETON_MMD_RIG = b"SKMR";
        ANIMATION_HEADER = b"ANHD"; ANIMATION_CHANNELS = b"ANCH"; ANIMATION_TIMES = b"ANTM";
        ANIMATION_VALUES = b"ANVL"; ANIMATION_JOINT_NAMES = b"ANJN"; ANIMATION_CUTS = b"ANCT";
        AUDIO_HEADER = b"AUHD"; AUDIO_PACKETS = b"APKT";
        VIDEO_HEADER = b"VDHD"; VIDEO_FRAMES = b"VFRM"; VIDEO_DATA = b"VDAT"; VIDEO_SOUND = b"VSND";
        WATER_FLOW_HEADER = b"WFHD"; WATER_FLOW_CELLS = b"WFCL";
        SEA_SHORE_HEADER = b"SSHD"; SEA_SHORE_GROUND = b"SSGR"; SEA_SHORE_ARRIVALS = b"SSAR";
        TERRAIN_HEADER = b"TRHD"; TERRAIN_HEIGHTS = b"TRHT"; TERRAIN_LAYERS = b"TRLW";
        CLOTH_FOLDS_HEADER = b"CFHD"; CLOTH_FOLDS_TILES = b"CFTL"; CLOTH_FOLDS_ENTRIES = b"CFEN";
        CLOTH_FOLDS_ATLAS = b"CFAT"; CLOTH_FOLDS_PLACES = b"CFPL";
        FRACTURE_HEADER = b"FRHD"; FRACTURE_PIECES = b"FRPC"; FRACTURE_BONDS = b"FRBD"; FRACTURE_CORNERS = b"FRCR";
        FRACTURE_INDICES = b"FRIX";
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, NamedEnum)]
#[repr(u8)]
pub enum AssetKind {
    Mesh = 1,
    Texture = 2,
    Material = 3,
    Environment = 4,
    Skeleton = 5,
    Animation = 6,
    Audio = 7,
    Video = 8,
    WaterFlow = 9,
    SeaShore = 10,
    Terrain = 11,
    ClothFolds = 12,
    Fracture = 13,
}

impl AssetKind {
    pub fn from_byte(byte: u8) -> Option<Self> {
        Self::ALL
            .iter()
            .map(|&(_, kind)| kind)
            .find(|&kind| kind as u8 == byte)
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, NoUninit, CheckedBitPattern)]
#[repr(u8)]
pub enum PixelFormat {
    Rgba8Unorm = 1,
    Rgba8Srgb = 2,
    Rg16Float = 3,
    Rgba16Float = 4,
    Rgba32Float = 5,
    Bc5Unorm = 10,
    Bc7Unorm = 11,
    Bc7Srgb = 12,
}

impl PixelFormat {
    /// The bytes of one mip level.
    pub fn mip_bytes(self, width: u32, height: u32) -> u64 {
        let texels = u64::from(width) * u64::from(height);
        match self {
            Self::Rgba8Unorm | Self::Rgba8Srgb | Self::Rg16Float => texels * 4,
            Self::Rgba16Float => texels * 8,
            Self::Rgba32Float => texels * 16,
            Self::Bc5Unorm | Self::Bc7Unorm | Self::Bc7Srgb => {
                u64::from(width.div_ceil(4)) * u64::from(height.div_ceil(4)) * 16
            }
        }
    }
}

#[derive(
    Clone,
    Copy,
    Debug,
    Default,
    PartialEq,
    Eq,
    PartialOrd,
    Ord,
    NoUninit,
    CheckedBitPattern,
    NamedEnum,
)]
#[repr(u8)]
pub enum ShadingModel {
    #[default]
    LitPbr = 0,
    Unlit = 1,
    Toon = 2,
}

#[derive(
    Clone,
    Copy,
    Debug,
    Default,
    PartialEq,
    Eq,
    PartialOrd,
    Ord,
    NoUninit,
    CheckedBitPattern,
    NamedEnum,
)]
#[repr(u8)]
pub enum AlphaMode {
    #[default]
    Opaque = 0,
    Mask = 1,
    Blend = 2,
}

#[derive(
    Clone,
    Copy,
    Debug,
    Default,
    PartialEq,
    Eq,
    PartialOrd,
    Ord,
    NoUninit,
    CheckedBitPattern,
    NamedEnum,
)]
#[repr(u8)]
pub enum PartRole {
    #[default]
    None = 0,
    Face = 1,
    Skin = 2,
    Hair = 3,
    Eye = 4,
    Brow = 5,
    Cloth = 6,
    Metal = 7,
}

/// A texture slot of a material. Its name is its key in a cooked material and in a model's cook sidecar; a material file
/// writes "<name>_texture".
#[derive(
    Clone,
    Copy,
    Debug,
    Default,
    PartialEq,
    Eq,
    PartialOrd,
    Ord,
    NoUninit,
    CheckedBitPattern,
    NamedEnum,
)]
#[named_enum(snake_case)]
#[repr(u8)]
pub enum TextureSlot {
    #[default]
    Albedo = 0,
    Normal = 1,
    Orm = 2,
    Emissive = 3,
    Custom = 4,
    CustomMask = 5,
    Ramp = 6,
    FaceSdf = 7,
    MatCap = 8,
    DetailNormal = 9,
    ToonControl = 10,
}

pub mod toon_flag {
    pub const DISABLE_OUTLINE: u32 = 1 << 0;
    pub const HAS_SHADE_COLOR: u32 = 1 << 1;
    pub const DISABLE_SEE_THROUGH: u32 = 1 << 2;
    pub const EYE_PARALLAX: u32 = 1 << 3;
    pub const FABRIC_SHEEN: u32 = 1 << 4;
    pub const FACE_FEATURE_MAP: u32 = 1 << 5;
    pub const PAINTED_EYE_HIGHLIGHTS: u32 = 1 << 6;
}

pub mod vertex_flag {
    pub const HAS_EXTRA_STREAM: u32 = 1 << 0;
    pub const HAS_COLOR0: u32 = 1 << 1;
    pub const HAS_TEXTURE_COORDINATE1: u32 = 1 << 2;
    pub const HAS_SKINNING: u32 = 1 << 3;
    pub const HAS_MORPH_TARGETS: u32 = 1 << 4;
    pub const HAS_OUTLINE_NORMAL: u32 = 1 << 5;
}

#[derive(Clone, Copy, Debug, Pod, Zeroable)]
#[repr(C)]
pub struct ContainerHeader {
    pub magic: u32,
    pub schema_version: u32,
    pub kind: u8,
    pub reserved0: [u8; 3],
    pub chunk_count: u32,
    pub content_hash: [u64; 2],
    pub source_hash: [u64; 2],
    pub total_file_bytes: u64,
    pub reserved1: u64,
}
const _: () = assert!(size_of::<ContainerHeader>() == 64);

#[derive(Clone, Copy, Debug, Pod, Zeroable)]
#[repr(C)]
pub struct ChunkEntry {
    pub chunk_id: u32,
    pub flags: u32,
    pub offset_bytes: u64,
    pub size_bytes: u64,
    pub param0: u32,
    pub param1: u32,
}
const _: () = assert!(size_of::<ChunkEntry>() == 32);

/// A direction as a point on an unfolded octahedron, 16 bits for each axis. The shaders do the same
/// (`EncodeOctahedralNormal` in PbrCommon.slang).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Pod, Zeroable)]
#[repr(transparent)]
pub struct OctahedralNormal(u32);

impl OctahedralNormal {
    /// Straight up for a normal without a length.
    pub fn new(normal: Vec3) -> Self {
        let mut n = safe_normalize(normal, Vec3::Y);
        let absolute_sum = n.x.abs() + n.y.abs() + n.z.abs();
        n /= absolute_sum.max(1e-8);
        let mut oct = [n.x, n.y];
        if n.z < 0.0 {
            let sign_x = if oct[0] >= 0.0 { 1.0 } else { -1.0 };
            let sign_y = if oct[1] >= 0.0 { 1.0 } else { -1.0 };
            oct = [(1.0 - n.y.abs()) * sign_x, (1.0 - n.x.abs()) * sign_y];
        }
        let to_unorm16 =
            |value: f32| ((value * 0.5 + 0.5).clamp(0.0, 1.0) * 65535.0).round() as u32 & 0xFFFF;
        Self(to_unorm16(oct[0]) | (to_unorm16(oct[1]) << 16))
    }

    pub fn direction(self) -> Vec3 {
        let x = ((self.0 & 0xFFFF) as f32 / 65535.0) * 2.0 - 1.0;
        let y = (((self.0 >> 16) & 0xFFFF) as f32 / 65535.0) * 2.0 - 1.0;
        let mut n = Vec3::new(x, y, 1.0 - x.abs() - y.abs());
        let fold = (x.abs() + y.abs() - 1.0).max(0.0);
        n.x += if n.x >= 0.0 { -fold } else { fold };
        n.y += if n.y >= 0.0 { -fold } else { fold };
        n.normalize()
    }
}

/// A direction like `OctahedralNormal`, whose lowest bit is set where the texture is mirrored.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Pod, Zeroable)]
#[repr(transparent)]
pub struct OctahedralTangent(u32);

impl OctahedralTangent {
    /// From a direction and the side of the bitangent, 1 or -1. Along +X for a direction without a length.
    pub fn new([x, y, z, side]: [f32; 4]) -> Self {
        let direction = safe_normalize(Vec3::new(x, y, z), Vec3::X);
        let OctahedralNormal(packed) = OctahedralNormal::new(direction);
        Self((packed & !1) | u32::from(side < 0.0))
    }

    pub fn direction_and_side(self) -> [f32; 4] {
        let side = if self.0 & 1 != 0 { -1.0 } else { 1.0 };
        let direction = OctahedralNormal(self.0).direction();
        direction.extend(side).to_array()
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Pod, Zeroable)]
#[repr(C)]
pub struct StaticVertex {
    pub position: [f32; 3],
    pub normal: OctahedralNormal,
    pub tangent: OctahedralTangent,
    pub uv0: [f32; 2],
}
const _: () = assert!(size_of::<StaticVertex>() == 28);

impl Default for StaticVertex {
    fn default() -> Self {
        Self {
            position: [0.0; 3],
            normal: OctahedralNormal::new(Vec3::Y),
            tangent: OctahedralTangent::new([1.0, 0.0, 0.0, 1.0]),
            uv0: [0.0; 2],
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Pod, Zeroable)]
#[repr(C)]
pub struct ExtraVertex {
    pub color0_rgba8: u32,
    pub uv1: [f32; 2],
    pub outline_normal: OctahedralNormal,
}
impl Default for ExtraVertex {
    fn default() -> Self {
        Self {
            color0_rgba8: 0xFFFF_FFFF,
            uv1: [0.0; 2],
            outline_normal: OctahedralNormal(0),
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Pod, Zeroable)]
#[repr(C)]
pub struct SkinnedVertex {
    pub joints: [u16; 4],
    pub weights: [u16; 4],
}
impl Default for SkinnedVertex {
    fn default() -> Self {
        Self {
            joints: [0; 4],
            weights: [65535, 0, 0, 0],
        }
    }
}

#[derive(Clone, Copy, Debug, Default, Pod, Zeroable)]
#[repr(C)]
pub struct MorphTargetRecord {
    pub name_offset: u32,
    pub name_length: u32,
    pub default_weight: f32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Pod, Zeroable)]
#[repr(C)]
pub struct MorphDelta {
    pub position: [f32; 3],
    pub pad0: f32,
    pub normal: [f32; 3],
    pub pad1: f32,
}

#[derive(Clone, Copy, Debug, Default, Pod, Zeroable)]
#[repr(C)]
pub struct LodSlice {
    pub first_index: u32,
    pub index_count: u32,
    pub simplify_error_relative: f32,
    pub reserved: u32,
}

#[derive(Clone, Copy, Debug, Pod, Zeroable)]
#[repr(C)]
pub struct SubmeshRecord {
    pub base_vertex: u32,
    pub vertex_count: u32,
    pub lod_count: u32,
    pub material_slot: u32,
    pub bounds_min: [f32; 3],
    pub padding0: f32,
    pub bounds_max: [f32; 3],
    pub padding1: f32,
    pub bounding_sphere: [f32; 4],
    pub lods: [LodSlice; MAX_MESH_LODS],
}
const _: () = assert!(size_of::<SubmeshRecord>() == 128);
impl Default for SubmeshRecord {
    fn default() -> Self {
        Self {
            lod_count: 1,
            bounding_sphere: [0.0, 0.0, 0.0, 0.5],
            ..Self::zeroed()
        }
    }
}

/// What a mesh gives off, from its materials and their emission textures.
#[derive(Clone, Copy, Debug, Default, Pod, Zeroable)]
#[repr(C)]
pub struct MeshEmission {
    /// The nits of the whole surface added up over its area in square meters.
    pub nits_m2: [f32; 3],
    /// The area that would give the same light at one even brightness.
    pub area_m2: f32,
}

#[derive(Clone, Copy, Debug, Default, Pod, Zeroable)]
#[repr(C)]
pub struct MeshHeader {
    pub total_vertex_count: u32,
    pub total_index_count: u32,
    pub submesh_count: u32,
    pub vertex_flags: u32,
    pub morph_target_count: u32,
    pub reserved: [u32; 3],
    pub bounds_min: [f32; 3],
    pub padding0: f32,
    pub bounds_max: [f32; 3],
    pub padding1: f32,
    pub bounding_sphere: [f32; 4],
}
const _: () = assert!(size_of::<MeshHeader>() == 80);

#[derive(Clone, Copy, Debug, NoUninit, CheckedBitPattern)]
#[repr(C)]
pub struct TextureHeader {
    pub width: u32,
    pub height: u32,
    pub array_layers: u32,
    pub mip_levels: u32,
    pub pixel_format: PixelFormat,
    pub is_cubemap: u8,
    pub is_normal_map: u8,
    pub is_srgb: u8,
    /// Alpha is 1 everywhere, so nothing behind the image shows. 0 also where nobody looked.
    pub is_opaque: u32,
    pub reserved: [u32; 2],
}
const _: () = assert!(size_of::<TextureHeader>() == 32);

#[derive(Clone, Copy, Debug, Default, PartialEq, Pod, Zeroable)]
#[repr(C)]
pub struct WaterFlowCell {
    /// The ground where the cell is dry.
    pub surface_height_m: f32,
    /// 0 where the cell is dry.
    pub depth_m: f32,
    pub velocity_x_mps: f32,
    pub velocity_z_mps: f32,
    /// Part of the surface that is white, 0 to 1.
    pub foam: f32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Pod, Zeroable)]
#[repr(C)]
pub struct WaterFlowHeader {
    pub cell_count_x: u32,
    pub cell_count_z: u32,
    pub cell_size_m: f32,
    pub min_x_m: f32,
    pub min_z_m: f32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Pod, Zeroable)]
#[repr(C)]
pub struct SeaShoreHeader {
    pub cell_count_x: u32,
    pub cell_count_z: u32,
    pub cell_size_m: f32,
    pub min_x_m: f32,
    pub min_z_m: f32,
    pub level_count: u32,
    pub lowest_level_m: f32,
    pub level_step_m: f32,
}

/// When a wave gets to a cell. Dry cells have the values of the shore below them, for the water that runs up to them.
#[derive(Clone, Copy, Debug, Default, PartialEq, Pod, Zeroable)]
#[repr(C)]
pub struct SeaShoreArrival {
    /// Against the earliest shore, so most of the sea is below 0.
    pub time_sec: f32,
    /// Where the wave goes; as long as the part of the open sea's waves that gets here, 0 to 1.
    pub travel_x: f32,
    pub travel_z: f32,
    /// Of the shore the wave ends at, height over length.
    pub beach_slope: f32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Pod, Zeroable)]
#[repr(C)]
pub struct TerrainHeader {
    pub sample_count_x: u32,
    pub sample_count_z: u32,
    pub cell_size_m: f32,
    pub lowest_m: f32,
    pub highest_m: f32,
}

#[derive(Clone, Copy, Debug, PartialEq, NoUninit, CheckedBitPattern)]
#[repr(C)]
pub struct MaterialRecord {
    pub base_color: [f32; 4],
    pub emissive_nits: [f32; 3],
    pub normal_scale: f32,
    pub metallic: f32,
    pub roughness: f32,
    pub occlusion_strength: f32,
    pub alpha_cutoff: f32,
    pub shading_model: ShadingModel,
    pub alpha_mode: AlphaMode,
    pub double_sided: u8,
    pub part_role: PartRole,
    pub custom_params: [f32; 4],
    pub shading_shift: f32,
    pub toon_flags: u32,
    pub toon_params: [f32; 4],
    pub shade_color: [f32; 4],
    pub outline_color: [f32; 4],
    pub ior: f32,
    pub specular_factor: f32,
    pub specular_color: [f32; 3],
    pub clearcoat: [f32; 2],
    pub relief_depth_m: f32,
    pub detail_uv_scale: f32,
    pub detail_normal_scale: f32,
    pub wind_bend: f32,
    pub wind_flutter_m: f32,
    pub translucency: f32,
    pub skin_under_fabric: [f32; 4],
}
const _: () = assert!(size_of::<MaterialRecord>() == 192);
impl Default for MaterialRecord {
    fn default() -> Self {
        Self {
            base_color: [1.0; 4],
            emissive_nits: [0.0; 3],
            normal_scale: 1.0,
            metallic: 0.0,
            roughness: 1.0,
            occlusion_strength: 1.0,
            alpha_cutoff: 0.5,
            shading_model: ShadingModel::LitPbr,
            alpha_mode: AlphaMode::Opaque,
            double_sided: 0,
            part_role: PartRole::None,
            custom_params: [0.0; 4],
            shading_shift: 0.0,
            toon_flags: 0,
            toon_params: [1.0; 4],
            shade_color: [1.0; 4],
            outline_color: [0.0; 4],
            ior: 1.5,
            specular_factor: 1.0,
            specular_color: [1.0; 3],
            clearcoat: [0.0; 2],
            relief_depth_m: 0.0,
            detail_uv_scale: 8.0,
            detail_normal_scale: 1.0,
            wind_bend: 0.0,
            wind_flutter_m: 0.0,
            translucency: 0.0,
            skin_under_fabric: [0.0; 4],
        }
    }
}

#[derive(Clone, Copy, Debug, Default, Pod, Zeroable)]
#[repr(C)]
pub struct SkeletonHeader {
    pub joint_count: u32,
    pub root_joint_index: u32,
    pub reserved: [u32; 2],
}

#[derive(Clone, Copy, Debug, Pod, Zeroable)]
#[repr(C)]
pub struct SkeletonJointRecord {
    pub parent_index: i32,
    pub name_offset: u32,
    pub name_length: u32,
    pub reserved: u32,
    pub bind_translation: [f32; 3],
    pub padding0: f32,
    pub bind_rotation_xyzw: [f32; 4],
    pub bind_scale: [f32; 3],
    pub padding1: f32,
    pub inverse_bind_column_major: [f32; 16],
}
const _: () = assert!(size_of::<SkeletonJointRecord>() == 128);

#[derive(Clone, Copy, Debug, PartialEq, Eq, NoUninit, CheckedBitPattern)]
#[repr(u8)]
pub enum TargetProperty {
    Translation = 0,
    Rotation = 1,
    Scale = 2,
    MorphWeights = 3,
    CameraOrbit = 4,
    EntityField = 5,
    IkEnabled = 6,
}
pub const CAMERA_ORBIT_ARITY: u16 = 8;
pub const ENTITY_FIELD_MAX_ARITY: u16 = 16;
/// Marks a channel without a target name.
pub const NO_TARGET_NAME: u16 = 0xFFFF;

#[derive(Clone, Copy, Debug, PartialEq, Eq, NoUninit, CheckedBitPattern)]
#[repr(u8)]
pub enum Interpolation {
    Step = 0,
    Linear = 1,
}

pub mod channel_flag {
    pub const HAS_HUMANOID_BONE: u8 = 1 << 0;
    pub const HAS_TARGET_NAME: u8 = 1 << 1;
}

#[derive(Clone, Copy, Debug, Default, Pod, Zeroable)]
#[repr(C)]
pub struct AnimationHeader {
    pub duration_sec: f32,
    pub channel_count: u32,
    pub total_time_float_count: u32,
    pub total_value_float_count: u32,
}

#[derive(Clone, Copy, Debug, PartialEq, NoUninit, CheckedBitPattern)]
#[repr(C)]
pub struct AnimationChannelRecord {
    pub target_joint_index: u32,
    pub target_property: TargetProperty,
    pub interpolation: Interpolation,
    pub channel_flags: u8,
    pub humanoid_bone: u8,
    pub sample_count: u32,
    pub first_time_index: u32,
    pub first_value_index: u32,
    pub value_arity: u16,
    pub target_name_index: u16,
}
const _: () = assert!(size_of::<AnimationChannelRecord>() == 24);
impl Default for AnimationChannelRecord {
    fn default() -> Self {
        Self {
            target_joint_index: 0,
            target_property: TargetProperty::Translation,
            interpolation: Interpolation::Linear,
            channel_flags: 0,
            humanoid_bone: 0xFF,
            sample_count: 0,
            first_time_index: 0,
            first_value_index: 0,
            value_arity: 0,
            target_name_index: NO_TARGET_NAME,
        }
    }
}

pub const AUDIO_SAMPLE_RATE_HZ: u32 = 48000;
pub const OPUS_FRAMES_PER_PACKET: u32 = 960;
pub const AUDIO_PRE_ROLL_MS: u32 = 80;
pub const AUDIO_ENCODING_RAW_OPUS: u8 = 1;

#[derive(Clone, Copy, Debug, Pod, Zeroable)]
#[repr(C)]
pub struct AudioHeader {
    pub sample_rate_hz: u32,
    pub channel_count: u16,
    pub encoding_kind: u8,
    pub reserved: u8,
    pub total_frames: u64,
    pub pre_skip_samples: u32,
    pub pre_roll_ms: u32,
}
const _: () = assert!(size_of::<AudioHeader>() == 24);

#[derive(Clone, Copy, Debug, Default, Pod, Zeroable)]
#[repr(C)]
pub struct VideoHeader {
    pub width: u32,
    pub height: u32,
    pub duration_us: u64,
}

#[derive(Clone, Copy, Debug, Default, Pod, Zeroable)]
#[repr(C)]
pub struct VideoFrame {
    pub offset_bytes: u64,
    pub time_us: u64,
    pub size_bytes: u32,
    pub reserved: u32,
}

#[derive(Clone, Copy)]
pub struct Chunk<'a> {
    pub id: u32,
    pub param0: u32,
    pub param1: u32,
    pub payload: &'a [u8],
}

impl<'a> Chunk<'a> {
    pub fn new(id: u32, payload: &'a [u8]) -> Self {
        Self {
            id,
            param0: 0,
            param1: 0,
            payload,
        }
    }
}

/// A cooked file: its bytes and the hash of its content that names it.
#[derive(Clone, Debug)]
pub struct Cooked {
    pub hash: Uuid,
    pub bytes: Vec<u8>,
}

/// A length or an index as the u32 of the file format.
pub fn count_u32(count: usize) -> Result<u32> {
    u32::try_from(count).ok().ok_or_else(|| {
        Error::new(
            ErrorCode::Unsupported,
            format!("{count} does not fit into the 32 bits of the format"),
        )
    })
}

pub fn content_hash(bytes: &[u8]) -> Uuid {
    const WORD_PRIME: u64 = 0xC2B2_AE3D_27D4_EB4F;
    const LANE_PRIME: u64 = 0x9E37_79B1_85EB_CA87;
    let mut lanes: [u64; 4] = [
        0x243F_6A88_85A3_08D3 ^ bytes.len() as u64,
        0x1319_8A2E_0370_7344,
        0xA409_3822_299F_31D0,
        0x082E_FA98_EC4E_6C89,
    ];
    for block in bytes.chunks(32) {
        let mut words = [0_u64; 4];
        bytemuck::bytes_of_mut(&mut words)[..block.len()].copy_from_slice(block);
        for (lane, word) in lanes.iter_mut().zip(words) {
            *lane = lane
                .wrapping_add(word.wrapping_mul(WORD_PRIME))
                .rotate_left(31)
                .wrapping_mul(LANE_PRIME);
        }
    }
    let (mut high, mut low) = (0_u64, 0_u64);
    for lane in lanes {
        high = mix_bits(high ^ lane);
        low = mix_bits(low.wrapping_add(lane).wrapping_mul(LANE_PRIME));
    }
    if high == 0 && low == 0 {
        low = 1;
    }
    Uuid { high, low }
}

pub fn serialize_container(kind: AssetKind, source_hash: Uuid, chunks: &[Chunk]) -> Result<Cooked> {
    if chunks.len() > MAX_CONTAINER_CHUNKS {
        bail!(
            "{} chunks; a container holds at most {MAX_CONTAINER_CHUNKS}",
            chunks.len()
        );
    }
    let header_bytes = size_of::<ContainerHeader>();
    let mut offset = (header_bytes + size_of::<ChunkEntry>() * chunks.len()).next_multiple_of(16);
    let mut directory = Vec::with_capacity(chunks.len());
    for chunk in chunks {
        offset = offset.next_multiple_of(16);
        directory.push(ChunkEntry {
            chunk_id: chunk.id,
            flags: 0,
            offset_bytes: offset as u64,
            size_bytes: chunk.payload.len() as u64,
            param0: chunk.param0,
            param1: chunk.param1,
        });
        offset += chunk.payload.len();
    }
    let total = offset.next_multiple_of(16);
    let mut header = ContainerHeader {
        magic: CONTAINER_MAGIC,
        schema_version: SCHEMA_VERSION,
        kind: kind as u8,
        chunk_count: count_u32(chunks.len())?,
        total_file_bytes: total as u64,
        ..ContainerHeader::zeroed()
    };
    let mut bytes = Vec::with_capacity(total);
    bytes.extend_from_slice(bytemuck::bytes_of(&header));
    bytes.extend_from_slice(bytemuck::cast_slice(&directory));
    for chunk in chunks {
        bytes.resize(bytes.len().next_multiple_of(16), 0);
        bytes.extend_from_slice(chunk.payload);
    }
    bytes.resize(total, 0);
    let hash = content_hash(&bytes);
    header.content_hash = [hash.high, hash.low];
    header.source_hash = [source_hash.high, source_hash.low];
    bytes[..header_bytes].copy_from_slice(bytemuck::bytes_of(&header));
    Ok(Cooked { hash, bytes })
}

/// The name of a chunk as text.
pub fn chunk_name(id: u32) -> String {
    String::from_utf8_lossy(&id.to_le_bytes()).into_owned()
}

fn read_unaligned<T: CheckedBitPattern>(bytes: &[u8]) -> Option<T> {
    bytemuck::checked::try_pod_read_unaligned(bytes.get(..size_of::<T>())?).ok()
}

/// A cooked file whose header and chunk table are sound. Damaged content is refused when it is read.
#[derive(Debug)]
pub struct Container<'a> {
    pub header: ContainerHeader,
    pub chunks: Vec<ChunkEntry>,
    bytes: &'a [u8],
}

impl<'a> Container<'a> {
    /// Also takes only the first bytes of a file, as long as they hold the whole chunk table.
    pub fn parse(bytes: &'a [u8]) -> Result<Self> {
        let Some(header) = read_unaligned::<ContainerHeader>(bytes) else {
            bail!("shorter than a container header")
        };
        if header.magic != CONTAINER_MAGIC {
            bail!("not an asset container (wrong magic)");
        }
        if header.schema_version != SCHEMA_VERSION {
            return Err(Error::new(
                ErrorCode::Unsupported,
                format!(
                    "schema {}, this build reads {SCHEMA_VERSION}; cook it again",
                    header.schema_version
                ),
            ));
        }
        let count = header.chunk_count as usize;
        let kind = AssetKind::from_byte(header.kind);
        if kind.is_none() || count > MAX_CONTAINER_CHUNKS {
            bail!(
                "kind '{}' with {count} chunks",
                kind.map_or("Unknown", AssetKind::name)
            );
        }
        let table_end = size_of::<ContainerHeader>() + count * size_of::<ChunkEntry>();
        let table = bytes.get(size_of::<ContainerHeader>()..table_end);
        let Some(table) = table.filter(|_| header.total_file_bytes >= table_end as u64) else {
            bail!("the chunk table is cut off");
        };
        let chunks: Vec<ChunkEntry> = table
            .as_chunks::<{ size_of::<ChunkEntry>() }>()
            .0
            .iter()
            .map(|entry| bytemuck::pod_read_unaligned(entry))
            .collect();
        for entry in &chunks {
            if entry
                .offset_bytes
                .checked_add(entry.size_bytes)
                .is_none_or(|end| end > header.total_file_bytes)
            {
                bail!(
                    "chunk '{}' lies past the end of the container",
                    chunk_name(entry.chunk_id)
                );
            }
        }
        Ok(Self {
            header,
            chunks,
            bytes,
        })
    }

    /// The whole file of an asset of one of the kinds.
    pub fn open(bytes: &'a [u8], kinds: &[AssetKind]) -> Result<Self> {
        let container = Self::parse(bytes)?;
        let total = container.header.total_file_bytes;
        if total > bytes.len() as u64 {
            bail!(
                "the header claims {total} bytes, the file has {}",
                bytes.len()
            );
        }
        let kind = AssetKind::from_byte(container.header.kind);
        if !kind.is_some_and(|kind| kinds.contains(&kind)) {
            bail!("a '{}' container", kind.map_or("Unknown", AssetKind::name));
        }
        Ok(container)
    }

    pub fn content_hash(&self) -> Uuid {
        let [high, low] = self.header.content_hash;
        Uuid { high, low }
    }

    /// Whether the bytes are those that were cooked. Reads the whole file.
    pub fn is_undamaged(&self) -> bool {
        let header = ContainerHeader {
            content_hash: [0; 2],
            source_hash: [0; 2],
            ..self.header
        };
        let mut hashed = self.bytes.to_vec();
        hashed[..size_of::<ContainerHeader>()].copy_from_slice(bytemuck::bytes_of(&header));
        content_hash(&hashed) == self.content_hash()
    }

    /// Nothing when the bytes end before the chunk does.
    pub fn payload(&self, entry: &ChunkEntry) -> Option<&'a [u8]> {
        let begin = usize::try_from(entry.offset_bytes).ok()?;
        self.bytes
            .get(begin..begin.checked_add(usize::try_from(entry.size_bytes).ok()?)?)
    }

    /// Nothing when the container has no such chunk or ends before it does.
    pub fn chunk(&self, id: u32) -> Option<&'a [u8]> {
        self.payload(self.chunks.iter().find(|entry| entry.chunk_id == id)?)
    }

    /// Fails when the container has no such chunk or ends before it does.
    pub fn required(&self, id: u32) -> Result<(&ChunkEntry, &'a [u8])> {
        let entry = self.chunks.iter().find(|entry| entry.chunk_id == id);
        entry
            .and_then(|entry| Some((entry, self.payload(entry)?)))
            .ok_or_else(|| Error::invalid(format!("chunk '{}' is missing", chunk_name(id))))
    }

    pub fn record<T: CheckedBitPattern>(&self, id: u32) -> Result<T> {
        let (_, bytes) = self.required(id)?;
        if bytes.len() < size_of::<T>() {
            bail!("chunk '{}' is shorter than its header", chunk_name(id));
        }
        let Some(record) = read_unaligned(bytes) else {
            bail!(
                "chunk '{}' holds a value that this build does not know",
                chunk_name(id)
            );
        };
        Ok(record)
    }

    pub fn array<T: CheckedBitPattern>(&self, id: u32, count: u64) -> Result<Vec<T>> {
        let (_, bytes) = self.required(id)?;
        if Some(bytes.len() as u64) != count.checked_mul(size_of::<T>() as u64) {
            bail!(
                "chunk '{}' holds {} bytes, not {count} entries",
                chunk_name(id),
                bytes.len()
            );
        }
        read_entries(id, bytes)
    }

    /// Empty for a chunk that the container does not have.
    pub fn optional_array<T: CheckedBitPattern>(&self, id: u32) -> Result<Vec<T>> {
        let bytes = self.chunk(id).unwrap_or_default();
        if !bytes.len().is_multiple_of(size_of::<T>()) {
            bail!(
                "a chunk of {} bytes is not whole {}-byte entries",
                bytes.len(),
                size_of::<T>()
            );
        }
        read_entries(id, bytes)
    }
}

fn read_entries<T: CheckedBitPattern>(id: u32, bytes: &[u8]) -> Result<Vec<T>> {
    let entries = bytes
        .chunks_exact(size_of::<T>())
        .map(read_unaligned)
        .collect::<Option<_>>();
    entries.ok_or_else(|| {
        Error::invalid(format!(
            "chunk '{}' holds a value that this build does not know",
            chunk_name(id)
        ))
    })
}
