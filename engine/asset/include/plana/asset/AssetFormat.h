#pragma once

#include <array>
#include <bit>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/EngineRates.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

static_assert(
    std::endian::native == std::endian::little,
    "PlanaEngine .passet binary containers require a little-endian target architecture"
);

namespace plana::asset {

// Shared Content-Addressed binary asset container format between `plana::asset` (CPU runtime
// async loader) and `tools/cooker` (offline glTF 2.0 / texture / audio cooker).
// Zero GPU/RHI headers are included here so Dedicated Servers and headless tools share 1:1 binary
// schemas (Mesh/Texture/Material/Environment, Skeleton/Animation, .paudio).

inline constexpr u32 AssetContainerMagic = 0x54534150u;  // 'P','A','S','T' (little-endian)
inline constexpr u32 AssetSchemaVersion = 1u;
// cooked/asset_manifest.json format. 2: every key names its content root ("engine://models/<model>/mesh_0").
// The cooker starts a new manifest over one of another version, and the engine does not load one.
inline constexpr u32 AssetManifestSchemaVersion = 2u;
inline constexpr u32 MaxMeshLods = 4u;

[[nodiscard]] constexpr u32 MakeFourCC(char C0, char C1, char C2, char C3) noexcept {
    return static_cast<u32>(static_cast<u8>(C0)) | (static_cast<u32>(static_cast<u8>(C1)) << 8u) |
        (static_cast<u32>(static_cast<u8>(C2)) << 16u) | (static_cast<u32>(static_cast<u8>(C3)) << 24u);
}

// The four characters of a MakeFourCC chunk id ("MSHD"), for messages.
[[nodiscard]] std::string FourCCText(u32 FourCC);

inline constexpr u32 ChunkMeshHeader = MakeFourCC('M', 'S', 'H', 'D');
inline constexpr u32 ChunkSubmeshTable = MakeFourCC('S', 'U', 'B', 'M');
inline constexpr u32 ChunkMaterialRefTable = MakeFourCC('M', 'R', 'E', 'F');
inline constexpr u32 ChunkVertexBase = MakeFourCC('V', 'T', 'X', '0');
inline constexpr u32 ChunkVertexExtra = MakeFourCC('V', 'T', 'X', '1');
inline constexpr u32 ChunkVertexSkin = MakeFourCC('S', 'K', 'N', '0');
inline constexpr u32 ChunkMorphTargetTable = MakeFourCC('M', 'R', 'H', 'D');
inline constexpr u32 ChunkMorphTargetNames = MakeFourCC('M', 'R', 'N', 'M');
inline constexpr u32 ChunkVertexMorph = MakeFourCC('M', 'R', 'P', '0');
inline constexpr u32 ChunkIndexU32 = MakeFourCC('I', 'D', 'X', '0');

inline constexpr u32 ChunkTextureHeader = MakeFourCC('T', 'X', 'H', 'D');
inline constexpr u32 ChunkTextureMip = MakeFourCC('M', 'I', 'P', 'S');

inline constexpr u32 ChunkMaterialHeader = MakeFourCC('M', 'T', 'H', 'D');
inline constexpr u32 ChunkJsonMetadata = MakeFourCC('M', 'E', 'T', 'A');

// Skeletal animation and .paudio chunk IDs.
inline constexpr u32 ChunkSkeletonHeader = MakeFourCC('S', 'K', 'H', 'D');
inline constexpr u32 ChunkSkeletonJoints = MakeFourCC('S', 'K', 'J', 'T');
inline constexpr u32 ChunkSkeletonNames = MakeFourCC('S', 'K', 'N', 'M');
// MMD rig (MmdRigData) as canonical JSON, see plana/asset/MmdRig.h.
inline constexpr u32 ChunkSkeletonMmdRig = MakeFourCC('S', 'K', 'M', 'R');
inline constexpr u32 ChunkAnimationHeader = MakeFourCC('A', 'N', 'H', 'D');
inline constexpr u32 ChunkAnimationChannels = MakeFourCC('A', 'N', 'C', 'H');
inline constexpr u32 ChunkAnimationTimes = MakeFourCC('A', 'N', 'T', 'M');
inline constexpr u32 ChunkAnimationValues = MakeFourCC('A', 'N', 'V', 'L');
inline constexpr u32 ChunkAnimationJointNames = MakeFourCC('A', 'N', 'J', 'N');
inline constexpr u32 ChunkAnimationCuts = MakeFourCC('A', 'N', 'C', 'T');
inline constexpr u32 ChunkAudioHeader = MakeFourCC('A', 'U', 'H', 'D');
inline constexpr u32 ChunkAudioSeekTable = MakeFourCC('A', 'S', 'E', 'K');
inline constexpr u32 ChunkAudioPreloadHead = MakeFourCC('A', 'H', 'E', 'D');
inline constexpr u32 ChunkAudioPackets = MakeFourCC('A', 'P', 'K', 'T');

enum class AssetKind : u8 {
    Unknown = 0,
    Mesh = 1,
    Texture = 2,
    Material = 3,
    Environment = 4,
    Skeleton = 5,
    Animation = 6,
    Audio = 7,  // .paudio
};

enum class CookedPixelFormat : u8 {
    Undefined = 0,
    RGBA8Unorm = 1,
    RGBA8Srgb = 2,
    RG16Float = 3,
    RGBA16Float = 4,
    RGBA32Float = 5,
    // Block-compressed: 16 bytes for each 4x4 texel block. BC5 holds a normal map's X and Y, BC7 color or linear data.
    BC5Unorm = 10,
    BC7Unorm = 11,
    BC7Srgb = 12,
};

enum class ShadingModelId : u8 {
    LitPbr = 0,
    Unlit = 1,
    Toon = 2,
};

enum class MaterialAlphaMode : u8 {
    Opaque = 0,
    Mask = 1,
    Blend = 2,
};

// Which part of a Toon character a material is: picks its shading in ToonShading.slang (face, hair, eye, or the ramp
// for the rest) plus skin SSS, eyebrow see-through, and outline behaviour. Inferred by tools/cooker from VRM /
// glTF material names and overridable through the `<model>.cook.json` sidecar.
enum class MaterialPartRole : u8 {
    None = 0,
    Face = 1,
    Skin = 2,
    Hair = 3,
    Eye = 4,
    Brow = 5,
    Cloth = 6,
    Metal = 7,
};

struct MaterialToonFlags {
    static constexpr u32 None = 0u;
    static constexpr u32 DisableOutline = 1u << 0u;
    static constexpr u32 HasShadeColor = 1u << 1u;
    static constexpr u32 DisableSeeThrough = 1u << 2u;
    static constexpr u32 EyeParallax = 1u << 3u;
};

struct MeshVertexFlags {
    static constexpr u32 None = 0u;
    static constexpr u32 HasExtraStream = 1u << 0u;
    static constexpr u32 HasColor0 = 1u << 1u;
    static constexpr u32 HasTextureCoordinate1 = 1u << 2u;
    static constexpr u32 HasSkinning = 1u << 3u;
    static constexpr u32 HasMorphTargets = 1u << 4u;
    // ExtraMeshVertex::CustomFlags holds an octahedral-encoded (2x unorm16) smoothed outline normal.
    static constexpr u32 HasOutlineNormal = 1u << 5u;
};

struct AssetContainerHeader {
    u32 Magic = AssetContainerMagic;
    u32 SchemaVersion = AssetSchemaVersion;
    AssetKind Kind = AssetKind::Unknown;
    u8 HeaderFlags = 0;
    u16 Reserved0 = 0;
    u32 ChunkCount = 0;
    u64 ContentHashHigh = 0;
    u64 ContentHashLow = 0;
    u64 SourceHashHigh = 0;
    u64 SourceHashLow = 0;
    u64 TotalFileBytes = 0;
    u64 Reserved1 = 0;
};
static_assert(sizeof(AssetContainerHeader) == 64, "AssetContainerHeader must be exactly 64 bytes");

struct AssetChunkEntry {
    u32 ChunkId = 0;
    u32 Flags = 0;
    u64 OffsetBytes = 0;
    u64 SizeBytes = 0;
    u32 Param0 = 0;
    u32 Param1 = 0;
};
static_assert(sizeof(AssetChunkEntry) == 32, "AssetChunkEntry must be exactly 32 bytes");

struct PbrStaticVertex {
    std::array<f32, 3> Position{0.0f, 0.0f, 0.0f};
    std::array<f32, 3> Normal{0.0f, 1.0f, 0.0f};
    std::array<f32, 4> Tangent{1.0f, 0.0f, 0.0f, 1.0f};
    std::array<f32, 2> Uv0{0.0f, 0.0f};
};
static_assert(sizeof(PbrStaticVertex) == 48, "PbrStaticVertex must be 48 bytes");

// Optional secondary vertex attributes preserved during cooking for cartoon outlines, vertex paint,
// lightmaps, and stylized NPR shaders (COLOR_0 + TEXCOORD_1).
struct ExtraMeshVertex {
    u32 Color0Rgba8 = 0xFFFFFFFFu;
    std::array<f32, 2> Uv1{0.0f, 0.0f};
    u32 CustomFlags = 0;
};
static_assert(sizeof(ExtraMeshVertex) == 16, "ExtraMeshVertex must be 16 bytes");

// 4-joint linear blend skinning stream (4x u16 joint indices + 4x unorm16 weights summing to
// 65535). Exact 16-byte layout matching GpuSkinVertex in PbrCommon.slang.
struct SkinnedVertexBinary {
    std::array<u16, 4> JointIndices{0u, 0u, 0u, 0u};
    std::array<u16, 4> WeightsUnorm16{65535u, 0u, 0u, 0u};
};
static_assert(sizeof(SkinnedVertexBinary) == 16, "SkinnedVertexBinary must be 16 bytes");

struct MorphTargetBinaryDescription {
    u32 NameOffset = 0;
    u32 NameLength = 0;
    f32 DefaultWeight = 0.0f;
    u32 Flags = 0;
};
static_assert(sizeof(MorphTargetBinaryDescription) == 16, "MorphTargetBinaryDescription must be 16 bytes");

// 32-byte GPU-friendly morph target vertex delta (target-major: TargetIndex * TotalVertexCount + V).
struct MorphDeltaVertexBinary {
    std::array<f32, 3> DeltaPosition{0.0f, 0.0f, 0.0f};
    f32 Pad0 = 0.0f;
    std::array<f32, 3> DeltaNormal{0.0f, 0.0f, 0.0f};
    f32 Pad1 = 0.0f;
};
static_assert(sizeof(MorphDeltaVertexBinary) == 32, "MorphDeltaVertexBinary must be 32 bytes");

struct MeshLodSliceBinary {
    u32 FirstIndex = 0;
    u32 IndexCount = 0;
    f32 ScreenError = 0.0f;
    u32 Reserved = 0;
};
static_assert(sizeof(MeshLodSliceBinary) == 16, "MeshLodSliceBinary must be 16 bytes");

struct SubmeshBinaryDescription {
    u32 BaseVertex = 0;
    u32 VertexCount = 0;
    u32 LodCount = 1;
    u32 MaterialSlot = 0;
    std::array<f32, 3> BoundsMin{0.0f, 0.0f, 0.0f};
    f32 Padding0 = 0.0f;
    std::array<f32, 3> BoundsMax{0.0f, 0.0f, 0.0f};
    f32 Padding1 = 0.0f;
    std::array<f32, 4> BoundingSphere{0.0f, 0.0f, 0.0f, 0.5f};
    std::array<MeshLodSliceBinary, MaxMeshLods> Lods{};
};
static_assert(sizeof(SubmeshBinaryDescription) == 128, "SubmeshBinaryDescription must be 128 bytes");

struct MeshHeaderBinaryDescription {
    u32 TotalVertexCount = 0;
    u32 TotalIndexCount = 0;
    u32 SubmeshCount = 0;
    u32 MaterialSlotCount = 0;
    u32 VertexFlags = MeshVertexFlags::None;
    u32 MorphTargetCount = 0;
    std::array<u32, 2> Reserved{0, 0};
    std::array<f32, 3> BoundsMin{0.0f, 0.0f, 0.0f};
    f32 Padding0 = 0.0f;
    std::array<f32, 3> BoundsMax{0.0f, 0.0f, 0.0f};
    f32 Padding1 = 0.0f;
    std::array<f32, 4> BoundingSphere{0.0f, 0.0f, 0.0f, 0.5f};
};
static_assert(sizeof(MeshHeaderBinaryDescription) == 80, "MeshHeaderBinaryDescription must be 80 bytes");

struct TextureHeaderBinaryDescription {
    u32 Width = 1;
    u32 Height = 1;
    u32 ArrayLayers = 1;
    u32 MipLevels = 1;
    CookedPixelFormat PixelFormat = CookedPixelFormat::RGBA8Srgb;
    u8 IsCubemap = 0;
    u8 IsNormalMap = 0;
    u8 IsSrgb = 1;
    std::array<u32, 3> Reserved{0, 0, 0};
};
static_assert(sizeof(TextureHeaderBinaryDescription) == 32, "TextureHeaderBinaryDescription must be 32 bytes");

struct MaterialBinaryDescription {
    std::array<f32, 4> BaseColorFactor{1.0f, 1.0f, 1.0f, 1.0f};
    std::array<f32, 3> EmissiveFactor{0.0f, 0.0f, 0.0f};
    f32 NormalScale = 1.0f;
    f32 MetallicFactor = 0.0f;
    f32 RoughnessFactor = 1.0f;
    f32 OcclusionStrength = 1.0f;
    f32 AlphaCutoff = 0.5f;
    ShadingModelId ShadingModel = ShadingModelId::LitPbr;
    MaterialAlphaMode AlphaMode = MaterialAlphaMode::Opaque;
    u8 DoubleSided = 0;
    MaterialPartRole PartRole = MaterialPartRole::None;
    // Toon: x=ShadingShift, y=ShadingToony, z=ShadeColor luminance, w=reserved.
    std::array<f32, 4> CustomParams{0.0f, 0.0f, 0.0f, 0.0f};
    u32 ToonFlags = MaterialToonFlags::None;
    std::array<u64, 2> AlbedoTextureHash{0, 0};
    std::array<u64, 2> NormalTextureHash{0, 0};
    std::array<u64, 2> OrmTextureHash{0, 0};
    std::array<u64, 2> EmissiveTextureHash{0, 0};
    // Toon: MToon shade-multiply texture.
    std::array<u64, 2> CustomTextureHash{0, 0};
    // Toon: x=OutlineWidthScale, y=RimScale, z=SpecularScale, w=ShadowScale.
    std::array<f32, 4> ToonParams{1.0f, 1.0f, 1.0f, 1.0f};
    // Toon: rgb = MToon shade color (valid when MaterialToonFlags::HasShadeColor), a = reserved.
    std::array<f32, 4> ShadeColorFactor{1.0f, 1.0f, 1.0f, 1.0f};
    // Toon: rgb = outline tint multiplied over albedo, a = blend toward this tint (0 = global default).
    std::array<f32, 4> OutlineColor{0.0f, 0.0f, 0.0f, 0.0f};
    std::array<u64, 2> RampTextureHash{0, 0};
    std::array<u64, 2> FaceSdfTextureHash{0, 0};
    std::array<u64, 2> MatCapTextureHash{0, 0};
    // Lit PBR, glTF KHR_materials_ior: dielectric F0 = ((Ior - 1) / (Ior + 1))^2 (1.5 gives the usual 0.04).
    f32 Ior = 1.5f;
    // Lit PBR, glTF KHR_materials_specular: scales the dielectric F0 (and F90) by SpecularFactor and tints F0 by
    // SpecularColorFactor.
    f32 SpecularFactor = 1.0f;
    std::array<f32, 3> SpecularColorFactor{1.0f, 1.0f, 1.0f};
    // Lit PBR, glTF KHR_materials_clearcoat: a thin dielectric (IOR 1.5) coat over the base layer.
    f32 ClearcoatFactor = 0.0f;
    f32 ClearcoatRoughnessFactor = 0.0f;
    f32 Reserved0 = 0.0f;
    // Lit PBR: a tiling detail normal map (cook.json "detail_normal") blended over the base normal map, sampled at
    // UV * DetailUvScale with its xy scaled by DetailNormalScale. A zero hash means none.
    std::array<u64, 2> DetailNormalTextureHash{0, 0};
    f32 DetailUvScale = 8.0f;
    f32 DetailNormalScale = 1.0f;
};
static_assert(sizeof(MaterialBinaryDescription) == 304, "MaterialBinaryDescription must be 304 bytes");

// The material header chunk (ChunkMaterialHeader) may only grow by fields appended at the end of
// MaterialBinaryDescription; never reorder, remove or resize an existing field. DecodeMaterialBinaryDescription reads
// any chunk from MaterialBinaryDescriptionMinBytes (the first cooked layout) up to sizeof(MaterialBinaryDescription)
// and leaves the fields past the chunk at their defaults, so materials cooked before a new field still load without
// recooking. A chunk larger than this build's struct (cooked by a newer engine) is rejected.
inline constexpr u32 MaterialBinaryDescriptionMinBytes = 248u;
static_assert(sizeof(MaterialBinaryDescription) >= MaterialBinaryDescriptionMinBytes);

// Most joints a cooked skeleton may hold (vertex joint indices are u16). MMD models with many physics bones exceed
// 1024 (one MMD dance model has 1118 skin joints); the cooker, loader and VMD target indices all use this limit.
inline constexpr u32 MaxSkeletonJoints = 4096;

// Skeleton, animation and .paudio header extension contracts.
struct SkeletonHeaderBinaryDescription {
    u32 JointCount = 0;
    u32 RootJointIndex = 0;
    std::array<u32, 2> Reserved{0, 0};
};
static_assert(sizeof(SkeletonHeaderBinaryDescription) == 16, "SkeletonHeaderBinaryDescription must be 16 bytes");

struct SkeletonJointBinaryDescription {
    i32 ParentIndex = -1;
    u32 NameOffset = 0;
    u32 NameLength = 0;
    u32 Reserved = 0;
    std::array<f32, 3> BindTranslation{0.0f, 0.0f, 0.0f};
    f32 Padding0 = 0.0f;
    // Stored as [x, y, z, w] in binary container.
    std::array<f32, 4> BindRotationXyzw{0.0f, 0.0f, 0.0f, 1.0f};
    std::array<f32, 3> BindScale{1.0f, 1.0f, 1.0f};
    f32 Padding1 = 0.0f;
    std::array<f32, 16> InverseBindColumnMajor{
        1.0f,
        0.0f,
        0.0f,
        0.0f,
        0.0f,
        1.0f,
        0.0f,
        0.0f,
        0.0f,
        0.0f,
        1.0f,
        0.0f,
        0.0f,
        0.0f,
        0.0f,
        1.0f,
    };
};
static_assert(sizeof(SkeletonJointBinaryDescription) == 128, "SkeletonJointBinaryDescription must be 128 bytes");

// Joint TRS (TargetJointIndex = skeleton joint, stride 3 / 4 / 3) and MorphWeights (TargetJointIndex = mesh index,
// TargetName = cooked mesh path, stride ValueArity) drive a skinned model. Value channels (below) are what a timeline
// binds to entities; the pose sampler skips them:
// - CameraOrbit: stride 8 = target (x, y, z) m, Euler (x, y, z) rad with R = Ry * Rx * Rz, distance D m, FOV Y deg.
//   The camera sits at target + R * (0, 0, D) and looks at the target. TargetName names the camera ("camera").
// - EntityField: stride ValueArity (1..16); TargetName is "<Component>.<field>" by reflection name
//   ("DirectionalLight.color").
// - IkEnabled: stride 1 (0 / 1, Step); TargetJointIndex / TargetName = the IK bone.
enum class AnimationTargetProperty : u8 {
    Translation = 0,
    Rotation = 1,
    Scale = 2,
    MorphWeights = 3,
    CameraOrbit = 4,
    EntityField = 5,
    IkEnabled = 6,
};

inline constexpr u16 AnimationCameraOrbitArity = 8;
inline constexpr u16 AnimationEntityFieldMaxArity = 16;

[[nodiscard]] constexpr bool IsJointPoseProperty(AnimationTargetProperty Property) noexcept {
    return Property == AnimationTargetProperty::Translation || Property == AnimationTargetProperty::Rotation ||
        Property == AnimationTargetProperty::Scale;
}

enum class AnimationInterpolation : u8 {
    Step = 0,
    Linear = 1,
};

struct AnimationChannelFlags {
    static constexpr u8 None = 0u;
    static constexpr u8 HasHumanoidBone = 1u << 0u;
    static constexpr u8 HasTargetName = 1u << 1u;
};

// Optional ChunkAnimationCuts: ascending f32 times (seconds) where the clip jumps instead of moving (MMD camera
// cuts). A channel that cuts at time T stores two samples at T (before, after); the timeline raises a camera cut on
// the tick that crosses T. Clips without the chunk have no cuts.
struct AnimationHeaderBinaryDescription {
    f32 DurationSec = 0.0f;
    u32 ChannelCount = 0;
    u32 TotalTimeFloatCount = 0;
    u32 TotalValueFloatCount = 0;
};
static_assert(sizeof(AnimationHeaderBinaryDescription) == 16, "AnimationHeaderBinaryDescription must be 16 bytes");

struct AnimationChannelBinaryDescription {
    u32 TargetJointIndex = 0;
    AnimationTargetProperty TargetProperty = AnimationTargetProperty::Translation;
    AnimationInterpolation Interpolation = AnimationInterpolation::Linear;
    u8 ChannelFlags = AnimationChannelFlags::None;
    u8 HumanoidBone = 0xFFu;
    u32 SampleCount = 0;
    u32 FirstTimeIndex = 0;
    u32 FirstValueIndex = 0;
    u16 ValueArity = 0;
    u16 TargetNameIndex = 0xFFFFu;
};
static_assert(sizeof(AnimationChannelBinaryDescription) == 24, "AnimationChannelBinaryDescription must be 24 bytes");

struct AudioHeaderBinaryDescription {
    u32 SampleRateHz = core::AudioSampleRateHz;
    u16 ChannelCount = 1;
    u8 EncodingKind = 0;  // AudioEncodingKind: 0=PCM16, 1=ADPCM, 2=RawOpus
    u8 IsStreaming = 0;
    u64 TotalFrames = 0;
    u32 PreSkipSamples = 0;
    u32 PreRollMs = 0;
    u32 SeekTableEntryCount = 0;
    u32 PreloadHeadBytes = 0;
};
static_assert(sizeof(AudioHeaderBinaryDescription) == 32, "AudioHeaderBinaryDescription must be 32 bytes");

// .paudio (AssetKind::Audio) with EncodingKind RawOpus:
// - ChunkAudioHeader: one AudioHeaderBinaryDescription. TotalFrames counts output frames (48 kHz) after PreSkipSamples
//   (the encoder lookahead) are dropped; PreRollMs is how much audio a seek decodes and discards
//   before its target so the decoder state has converged.
// - ChunkAudioPackets: Param0 = frames per packet, Param1 = packet count. Packets back to back, each a u16
//   little-endian byte length followed by that many bytes of one Opus packet. Packet p decodes the encoded frames
//   [p * FramesPerPacket, (p + 1) * FramesPerPacket); output frame f is encoded frame f + PreSkipSamples.
// - ChunkAudioSeekTable: AudioSeekEntryBinaryDescription entries every PaudioSeekIntervalPackets packets, so a streamed
//   read can jump to a packet without scanning. PreloadHeadBytes is the packet byte count of the first second.
//   The seek table, IsStreaming and PreloadHeadBytes are written for a future streaming reader; the runtime loads
//   whole files and reads none of them, and no separate ChunkAudioPreloadHead is written.
enum class AudioEncodingKind : u8 {
    // Reserved values, never written or read.
    Pcm16 = 0,
    Adpcm = 1,
    // The only encoding the cooker writes and the runtime plays.
    RawOpus = 2,
};

inline constexpr u32 PaudioOpusFramesPerPacket = 960u;  // 20 ms at 48 kHz
inline constexpr u32 PaudioSeekIntervalPackets = 50u;  // one seek entry per second
inline constexpr u32 PaudioPreRollMs = 80u;

struct AudioSeekEntryBinaryDescription {
    // First encoded frame of the packet (PacketIndex * FramesPerPacket).
    u64 EncodedFrame = 0;
    u32 PacketIndex = 0;
    // Offset of the packet's length prefix inside ChunkAudioPackets.
    u32 ByteOffset = 0;
};
static_assert(sizeof(AudioSeekEntryBinaryDescription) == 16, "AudioSeekEntryBinaryDescription must be 16 bytes");

struct AssetChunkWriteInput {
    u32 ChunkId = 0;
    u32 Flags = 0;
    u32 Param0 = 0;
    u32 Param1 = 0;
    std::span<const u8> Payload;
};

[[nodiscard]] core::Uuid ComputeContentHash128(std::span<const u8> Bytes) noexcept;
// Bytes of one Width x Height mip in PixelFormat (partial edge blocks count whole); 0 for Undefined.
[[nodiscard]] u64 GetCookedMipBytes(CookedPixelFormat PixelFormat, u32 Width, u32 Height) noexcept;

// Most chunks one container holds; the reader refuses a directory claiming more.
inline constexpr u32 MaxAssetContainerChunks = 4096;

// The packed bytes of a container and their deterministic 128-bit ContentHash (also written in its header).
struct SerializedAssetContainer {
    std::vector<u8> Bytes;
    core::Uuid ContentHash;
};

// Packs header, 16-byte aligned chunk payloads, and deterministic 128-bit ContentHash. Fails for AssetKind::Unknown
// and for more than MaxAssetContainerChunks chunks.
[[nodiscard]] core::Result<SerializedAssetContainer> SerializeAssetContainer(
    AssetKind Kind,
    const core::Uuid& SourceHash,
    std::span<const AssetChunkWriteInput> Chunks
);

// Fills OutDescription from a material header chunk payload (see MaterialBinaryDescriptionMinBytes). Returns false,
// leaving OutDescription untouched, when the payload size is outside [MaterialBinaryDescriptionMinBytes,
// sizeof(MaterialBinaryDescription)].
[[nodiscard]] bool DecodeMaterialBinaryDescription(
    std::span<const u8> Payload,
    MaterialBinaryDescription& OutDescription
) noexcept;

// A container's header and chunk table.
struct AssetContainerDirectory {
    AssetContainerHeader Header;
    std::vector<AssetChunkEntry> Chunks;
};

// Validates magic, schema and kind and parses the chunk table from header+directory prefix bytes; the error says
// which check failed.
[[nodiscard]] core::Result<AssetContainerDirectory> ParseAssetContainerDirectory(std::span<const u8> PrefixBytes);

[[nodiscard]] const AssetChunkEntry* FindChunkEntry(
    std::span<const AssetChunkEntry> Chunks,
    u32 ChunkId,
    u32 OptionalParam0 = 0xFFFFFFFFu
) noexcept;

}  // namespace plana::asset
