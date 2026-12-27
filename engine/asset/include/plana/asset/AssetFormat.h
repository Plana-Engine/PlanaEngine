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

inline constexpr u32 AssetContainerMagic = 0x54534150u;
inline constexpr u32 AssetSchemaVersion = 13u;
inline constexpr u32 AssetManifestSchemaVersion = 3u;
inline constexpr u32 MaxMeshLods = 4u;

[[nodiscard]] constexpr u32 MakeFourCC(char C0, char C1, char C2, char C3) noexcept {
    return static_cast<u32>(static_cast<u8>(C0)) | (static_cast<u32>(static_cast<u8>(C1)) << 8u) |
        (static_cast<u32>(static_cast<u8>(C2)) << 16u) | (static_cast<u32>(static_cast<u8>(C3)) << 24u);
}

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
inline constexpr u32 ChunkMeshEmission = MakeFourCC('E', 'M', 'I', 'T');

inline constexpr u32 ChunkTextureHeader = MakeFourCC('T', 'X', 'H', 'D');
inline constexpr u32 ChunkTextureMip = MakeFourCC('M', 'I', 'P', 'S');

inline constexpr u32 ChunkMaterialHeader = MakeFourCC('M', 'T', 'H', 'D');
inline constexpr u32 ChunkJsonMetadata = MakeFourCC('M', 'E', 'T', 'A');

inline constexpr u32 ChunkSkeletonHeader = MakeFourCC('S', 'K', 'H', 'D');
inline constexpr u32 ChunkSkeletonJoints = MakeFourCC('S', 'K', 'J', 'T');
inline constexpr u32 ChunkSkeletonNames = MakeFourCC('S', 'K', 'N', 'M');
inline constexpr u32 ChunkSkeletonMmdRig = MakeFourCC('S', 'K', 'M', 'R');
inline constexpr u32 ChunkClothVertices = MakeFourCC('C', 'L', 'V', 'T');
inline constexpr u32 ChunkClothIndices = MakeFourCC('C', 'L', 'I', 'X');
inline constexpr u32 ChunkClothUnderlay = MakeFourCC('C', 'L', 'U', 'L');
inline constexpr u32 ChunkAnimationHeader = MakeFourCC('A', 'N', 'H', 'D');
inline constexpr u32 ChunkAnimationChannels = MakeFourCC('A', 'N', 'C', 'H');
inline constexpr u32 ChunkAnimationTimes = MakeFourCC('A', 'N', 'T', 'M');
inline constexpr u32 ChunkAnimationValues = MakeFourCC('A', 'N', 'V', 'L');
inline constexpr u32 ChunkAnimationJointNames = MakeFourCC('A', 'N', 'J', 'N');
inline constexpr u32 ChunkAnimationCuts = MakeFourCC('A', 'N', 'C', 'T');
inline constexpr u32 ChunkAudioHeader = MakeFourCC('A', 'U', 'H', 'D');
inline constexpr u32 ChunkAudioPackets = MakeFourCC('A', 'P', 'K', 'T');
inline constexpr u32 ChunkVideoHeader = MakeFourCC('V', 'D', 'H', 'D');
inline constexpr u32 ChunkVideoFrames = MakeFourCC('V', 'F', 'R', 'M');
inline constexpr u32 ChunkVideoData = MakeFourCC('V', 'D', 'A', 'T');
inline constexpr u32 ChunkVideoSound = MakeFourCC('V', 'S', 'N', 'D');
inline constexpr u32 ChunkWaterFlowHeader = MakeFourCC('W', 'F', 'H', 'D');
inline constexpr u32 ChunkWaterFlowCells = MakeFourCC('W', 'F', 'C', 'L');
inline constexpr u32 ChunkSeaShoreHeader = MakeFourCC('S', 'S', 'H', 'D');
inline constexpr u32 ChunkSeaShoreGround = MakeFourCC('S', 'S', 'G', 'R');
inline constexpr u32 ChunkSeaShoreArrivals = MakeFourCC('S', 'S', 'A', 'R');
inline constexpr u32 ChunkTerrainHeader = MakeFourCC('T', 'R', 'H', 'D');
inline constexpr u32 ChunkTerrainHeights = MakeFourCC('T', 'R', 'H', 'T');
inline constexpr u32 ChunkTerrainLayers = MakeFourCC('T', 'R', 'L', 'W');

enum class AssetKind : u8 {
    Unknown = 0,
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
};

enum class CookedPixelFormat : u8 {
    Undefined = 0,
    RGBA8Unorm = 1,
    RGBA8Srgb = 2,
    RG16Float = 3,
    RGBA16Float = 4,
    RGBA32Float = 5,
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
    static constexpr u32 FabricSheen = 1u << 4u;
    static constexpr u32 FaceFeatureMap = 1u << 5u;
    static constexpr u32 PaintedEyeHighlights = 1u << 6u;
};

struct MeshVertexFlags {
    static constexpr u32 None = 0u;
    static constexpr u32 HasExtraStream = 1u << 0u;
    static constexpr u32 HasColor0 = 1u << 1u;
    static constexpr u32 HasTextureCoordinate1 = 1u << 2u;
    static constexpr u32 HasSkinning = 1u << 3u;
    static constexpr u32 HasMorphTargets = 1u << 4u;
    static constexpr u32 HasOutlineNormal = 1u << 5u;
};

struct AssetContainerHeader {
    u32 Magic = AssetContainerMagic;
    u32 SchemaVersion = AssetSchemaVersion;
    AssetKind Kind = AssetKind::Unknown;
    std::array<u8, 3> Reserved0{0, 0, 0};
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

struct ExtraMeshVertex {
    u32 Color0Rgba8 = 0xFFFFFFFFu;
    std::array<f32, 2> Uv1{0.0f, 0.0f};
    u32 OutlineNormalOctahedral = 0;
};
static_assert(sizeof(ExtraMeshVertex) == 16, "ExtraMeshVertex must be 16 bytes");

struct SkinnedVertexBinary {
    std::array<u16, 4> JointIndices{0u, 0u, 0u, 0u};
    std::array<u16, 4> WeightsUnorm16{65535u, 0u, 0u, 0u};
};
static_assert(sizeof(SkinnedVertexBinary) == 16, "SkinnedVertexBinary must be 16 bytes");

// A particle of the simulated cloth, in the skeleton's bind pose. The skin is where the bones hold it.
struct ClothVertexBinary {
    std::array<f32, 3> PositionM{0.0f, 0.0f, 0.0f};
    // The way along the cloth to where it is sewn on. 0 for a vertex that only follows the bones.
    f32 HangingLengthM = 0.0f;
    SkinnedVertexBinary Skin{};
};
static_assert(sizeof(ClothVertexBinary) == 32, "ClothVertexBinary must be 32 bytes");

// A point on the clothes or the skin under the cloth, in the skeleton's bind pose. The cloth stays outside it.
struct ClothUnderlayBinary {
    std::array<f32, 3> PositionM{0.0f, 0.0f, 0.0f};
    f32 GapM = 0.0f;
    std::array<f32, 3> Normal{0.0f, 1.0f, 0.0f};
    f32 Padding0 = 0.0f;
    SkinnedVertexBinary Skin{};
};
static_assert(sizeof(ClothUnderlayBinary) == 48, "ClothUnderlayBinary must be 48 bytes");

struct MorphTargetBinaryDescription {
    u32 NameOffset = 0;
    u32 NameLength = 0;
    f32 DefaultWeight = 0.0f;
};
static_assert(sizeof(MorphTargetBinaryDescription) == 12, "MorphTargetBinaryDescription must be 12 bytes");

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
    f32 SimplifyErrorRelative = 0.0f;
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

// What a mesh gives off, from its materials and their emission textures.
struct MeshEmissionBinary {
    // The nits of the whole surface added up over its area in square meters.
    std::array<f32, 3> NitsM2{0.0f, 0.0f, 0.0f};
    // The area that would give the same light at one even brightness.
    f32 AreaM2 = 0.0f;
};
static_assert(sizeof(MeshEmissionBinary) == 16, "MeshEmissionBinary must be 16 bytes");

struct MeshHeaderBinaryDescription {
    u32 TotalVertexCount = 0;
    u32 TotalIndexCount = 0;
    u32 SubmeshCount = 0;
    u32 VertexFlags = MeshVertexFlags::None;
    u32 MorphTargetCount = 0;
    std::array<u32, 3> Reserved{0, 0, 0};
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

enum class MaterialTextureSlot : u8 {
    Albedo,
    Normal,
    Orm,
    Emissive,
    Custom,
    CustomMask,
    Ramp,
    FaceSdf,
    MatCap,
    DetailNormal,
    ToonControl,
};

// The slot's key in a cooked material and in a model's cook sidecar; a material file writes "<name>_texture".
[[nodiscard]] std::string_view GetMaterialTextureSlotName(MaterialTextureSlot Slot) noexcept;
struct TerrainHeaderBinaryDescription {
    u32 SampleCountX = 0;
    u32 SampleCountZ = 0;
    f32 CellSizeM = 0.0f;
    f32 LowestM = 0.0f;
    f32 HighestM = 0.0f;

    bool operator==(const TerrainHeaderBinaryDescription&) const = default;
};
static_assert(sizeof(TerrainHeaderBinaryDescription) == 20, "TerrainHeaderBinaryDescription must be 20 bytes");

struct MaterialBinaryDescription {
    std::array<f32, 4> BaseColorFactor{1.0f, 1.0f, 1.0f, 1.0f};
    std::array<f32, 3> EmissiveNits{0.0f, 0.0f, 0.0f};
    f32 NormalScale = 1.0f;
    f32 MetallicFactor = 0.0f;
    f32 RoughnessFactor = 1.0f;
    f32 OcclusionStrength = 1.0f;
    f32 AlphaCutoff = 0.5f;
    ShadingModelId ShadingModel = ShadingModelId::LitPbr;
    MaterialAlphaMode AlphaMode = MaterialAlphaMode::Opaque;
    u8 DoubleSided = 0;
    MaterialPartRole PartRole = MaterialPartRole::None;
    std::array<f32, 4> CustomParams{0.0f, 0.0f, 0.0f, 0.0f};
    f32 ShadingShift = 0.0f;
    u32 ToonFlags = MaterialToonFlags::None;
    std::array<f32, 4> ToonParams{1.0f, 1.0f, 1.0f, 1.0f};
    std::array<f32, 4> ShadeColorFactor{1.0f, 1.0f, 1.0f, 1.0f};
    std::array<f32, 4> OutlineColor{0.0f, 0.0f, 0.0f, 0.0f};
    f32 Ior = 1.5f;
    f32 SpecularFactor = 1.0f;
    std::array<f32, 3> SpecularColorFactor{1.0f, 1.0f, 1.0f};
    f32 ClearcoatFactor = 0.0f;
    f32 ClearcoatRoughnessFactor = 0.0f;
    f32 ReliefDepthM = 0.0f;
    f32 DetailUvScale = 8.0f;
    f32 DetailNormalScale = 1.0f;
    f32 WindBend = 0.0f;
    f32 WindFlutterM = 0.0f;
    f32 Translucency = 0.0f;
    std::array<f32, 4> SkinUnderFabric{0.0f, 0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(MaterialBinaryDescription) == 192, "MaterialBinaryDescription must be 192 bytes");

inline constexpr u32 MaxSkeletonJoints = 4096;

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
    u8 EncodingKind = 0;
    u8 Reserved = 0;
    u64 TotalFrames = 0;
    u32 PreSkipSamples = 0;
    u32 PreRollMs = 0;
};
static_assert(sizeof(AudioHeaderBinaryDescription) == 24, "AudioHeaderBinaryDescription must be 24 bytes");

enum class AudioEncodingKind : u8 {
    RawOpus = 1,
};

inline constexpr u32 PaudioOpusFramesPerPacket = 960u;
inline constexpr u32 PaudioPreRollMs = 80u;

struct VideoHeaderBinaryDescription {
    u32 Width = 0;
    u32 Height = 0;
    u64 DurationMicroseconds = 0;
};
static_assert(sizeof(VideoHeaderBinaryDescription) == 16, "VideoHeaderBinaryDescription must be 16 bytes");

struct VideoFrameBinaryDescription {
    u64 OffsetBytes = 0;
    u64 TimeMicroseconds = 0;
    u32 SizeBytes = 0;
    u32 Reserved = 0;
};
static_assert(sizeof(VideoFrameBinaryDescription) == 24, "VideoFrameBinaryDescription must be 24 bytes");

struct AssetChunkWriteInput {
    u32 ChunkId = 0;
    u32 Flags = 0;
    u32 Param0 = 0;
    u32 Param1 = 0;
    std::span<const u8> Payload;
};

[[nodiscard]] core::Uuid ComputeContentHash128(std::span<const u8> Bytes) noexcept;
[[nodiscard]] u64 GetCookedMipBytes(CookedPixelFormat PixelFormat, u32 Width, u32 Height) noexcept;

inline constexpr u32 MaxAssetContainerChunks = 4096;

struct SerializedAssetContainer {
    std::vector<u8> Bytes;
    core::Uuid ContentHash;
};

[[nodiscard]] core::Result<SerializedAssetContainer> SerializeAssetContainer(
    AssetKind Kind,
    const core::Uuid& SourceHash,
    std::span<const AssetChunkWriteInput> Chunks
);

struct AssetContainerDirectory {
    AssetContainerHeader Header;
    std::vector<AssetChunkEntry> Chunks;
};

[[nodiscard]] core::Result<AssetContainerDirectory> ParseAssetContainerDirectory(std::span<const u8> PrefixBytes);

[[nodiscard]] const AssetChunkEntry* FindChunkEntry(std::span<const AssetChunkEntry> Chunks, u32 ChunkId) noexcept;

// Empty when the container has no such chunk or ends before it does.
[[nodiscard]] std::span<const u8> FindChunkBytes(
    std::span<const u8> ContainerBytes,
    const AssetContainerDirectory& Directory,
    u32 ChunkId
) noexcept;

}  // namespace plana::asset
