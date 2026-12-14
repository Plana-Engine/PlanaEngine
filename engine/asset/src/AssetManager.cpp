#include "plana/asset/AssetManager.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <format>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "AssetTable.h"
#include "plana/asset/MmdRig.h"
#include "plana/core/ByteIo.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/core/Result.h"

namespace plana::asset {

namespace {

// An asset key names its content root: "engine://models/pbr_test_kit/mesh_0" or "game://models/<name>/mesh_0".
// Every other spelling (a bare "pbr_test_kit/mesh_0", a content hash, backslashes) is refused and logged once, so
// each asset has exactly one name. Returns Key, or an empty string when Key is empty or refused.
std::string CheckAssetKey(std::string_view Key) {
    if (Key.empty()) {
        return {};
    }
    const bool HasRoot =
        (Key.starts_with("engine://") && Key.size() > 9u) || (Key.starts_with("game://") && Key.size() > 7u);
    if (HasRoot && Key.find('\\') == std::string_view::npos) {
        return std::string(Key);
    }
    static std::mutex WarnedMutex;
    static std::unordered_set<std::string> Warned;
    {
        std::scoped_lock Lock(WarnedMutex);
        if (Warned.size() < 256u && Warned.emplace(Key).second) {
            PLANA_LOG_ERROR(
                Asset,
                "Asset key '{}' does not name its content root; write it as 'engine://models/<model>/...' "
                "or 'game://...' (python scripts/migrate_scenes.py converts old scenes)",
                Key
            );
        }
    }
    return {};
}

// Cooked name tables (mesh material slots, animation channel targets) are a top-level JSON array of strings.
[[nodiscard]] core::Result<void> ReadCookedStringArray(
    std::span<const u8> Bytes,
    std::string_view What,
    std::vector<std::string>& Out
) {
    core::Json Root = core::Json::MakeObject();
    Root[What] = core::Json::Parse(core::AsText(Bytes)).value_or(core::Json());
    core::JsonObjectReader Reader(Root, "");
    Reader.Read(What, Out);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return {};
}

// Cooked JSON metadata chunks are one object the cooker writes; ReadFields reads every key it holds.
template <typename ReadFunction>
[[nodiscard]] core::Result<void> ReadCookedMetadata(std::span<const u8> Bytes, ReadFunction&& ReadFields) {
    const core::Json Root = core::Json::Parse(core::AsText(Bytes)).value_or(core::Json());
    core::JsonObjectReader Reader(Root, "metadata");
    std::forward<ReadFunction>(ReadFields)(Reader);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return {};
}

// A cooked container that breaks the format, with what is wrong.
core::Unexpected Malformed(std::string Message) {
    return core::Fail(core::ErrorCode::InvalidData, std::move(Message));
}

template <typename RangeType>
bool AllFinite(const RangeType& Values) {
    return std::ranges::all_of(Values, [](f32 Value) {
        return std::isfinite(Value);
    });
}

// The header and chunk table of the cooked container at CookedPath, checked against the file's size and against the
// kinds the caller reads.
core::Result<AssetContainerDirectory> ReadContainerDirectory(
    const platform::VirtualFileSystem& Vfs,
    std::string_view CookedPath,
    std::initializer_list<AssetKind> ReadKinds
) {
    u64 ActualFileBytes = 0;
    if (!Vfs.GetFileSize(CookedPath, ActualFileBytes)) {
        return core::Fail(core::ErrorCode::NotFound, "no such cooked file");
    }

    // Step 1: the fixed 64-byte header, whose chunk count sizes the second read. The count is capped, so a forged one
    // never allocates more than a full directory; ParseAssetContainerDirectory checks the header itself.
    std::array<u8, sizeof(AssetContainerHeader)> HeaderBuffer{};
    usize BytesRead = 0;
    if (!Vfs.ReadRange(CookedPath, 0, HeaderBuffer.size(), HeaderBuffer, BytesRead) ||
        BytesRead != HeaderBuffer.size()) {
        return Malformed("shorter than a container header");
    }
    const u32 ProbeChunkCount =
        core::ReadPod<AssetContainerHeader>(HeaderBuffer).value_or(AssetContainerHeader{}).ChunkCount;
    const u64 PrefixSize = sizeof(AssetContainerHeader) +
        static_cast<u64>(std::min(ProbeChunkCount, MaxAssetContainerChunks)) * sizeof(AssetChunkEntry);

    // Step 2: header + chunk directory prefix.
    std::vector<u8> PrefixBytes(static_cast<usize>(std::min(PrefixSize, ActualFileBytes)));
    if (!Vfs.ReadRange(CookedPath, 0, PrefixBytes.size(), PrefixBytes, BytesRead) || BytesRead != PrefixBytes.size()) {
        return core::Fail(core::ErrorCode::IoFailed, "the chunk table could not be read");
    }
    core::Result<AssetContainerDirectory> Directory = ParseAssetContainerDirectory(PrefixBytes);
    if (!Directory) {
        return Directory;
    }
    const AssetContainerHeader& Header = Directory->Header;
    if (Header.TotalFileBytes > ActualFileBytes) {
        return Malformed(
            std::format("the header claims {} bytes, the file has {}", Header.TotalFileBytes, ActualFileBytes)
        );
    }
    if (std::ranges::find(ReadKinds, Header.Kind) == ReadKinds.end()) {
        return Malformed(std::format("a '{}' container", core::EnumName(Header.Kind)));
    }
    return Directory;
}

// Reads the chunks of one container and keeps the first failure, so a parser reads every table it needs and checks
// once (Finish), like core::JsonObjectReader. After a failure every read returns an empty value.
class ContainerChunkReader final {
public:
    ContainerChunkReader(
        const platform::VirtualFileSystem& InVfs,
        std::string_view InCookedPath,
        std::span<const AssetChunkEntry> InChunks
    )
        : Vfs(InVfs)
        , CookedPath(InCookedPath)
        , Chunks(InChunks) {}

    // The fixed-size struct at the start of the required chunk ChunkId.
    template <typename PodType>
    [[nodiscard]] PodType Header(u32 ChunkId) {
        const std::vector<u8> Bytes = RequiredBytes(ChunkId);
        const std::optional<PodType> Pod = core::ReadPod<PodType>(Bytes);
        if (!Pod) {
            Refuse(std::format("chunk '{}' is shorter than its header", FourCCText(ChunkId)));
            return PodType{};
        }
        return *Pod;
    }

    // The required chunk ChunkId as exactly Count entries of ElementType.
    template <typename ElementType>
    [[nodiscard]] std::vector<ElementType> Array(u32 ChunkId, u64 Count) {
        const AssetChunkEntry* Entry = Require(ChunkId);
        if (Entry == nullptr) {
            return {};
        }
        if (Entry->SizeBytes != Count * sizeof(ElementType)) {
            Refuse(
                std::format("chunk '{}' holds {} bytes, not {} entries", FourCCText(ChunkId), Entry->SizeBytes, Count)
            );
            return {};
        }
        return Entries<ElementType>(Payload(*Entry));
    }

    // The whole chunk ChunkId as entries of ElementType; empty when the container has no such chunk.
    template <typename ElementType>
    [[nodiscard]] std::vector<ElementType> OptionalArray(u32 ChunkId) {
        return Entries<ElementType>(OptionalBytes(ChunkId));
    }

    // The payload of the required chunk ChunkId.
    [[nodiscard]] std::vector<u8> RequiredBytes(u32 ChunkId) {
        const AssetChunkEntry* Entry = Require(ChunkId);
        return Entry == nullptr ? std::vector<u8>{} : Payload(*Entry);
    }

    // The payload of the chunk ChunkId; empty when the container has no such chunk.
    [[nodiscard]] std::vector<u8> OptionalBytes(u32 ChunkId) {
        const AssetChunkEntry* Entry = FindChunkEntry(Chunks, ChunkId);
        return Entry == nullptr ? std::vector<u8>{} : Payload(*Entry);
    }

    // The payload of Entry, one of this container's chunks (its range lies inside the file: ReadContainerDirectory
    // checked it).
    [[nodiscard]] std::vector<u8> Payload(const AssetChunkEntry& Entry) {
        std::vector<u8> Bytes(Failure ? 0u : static_cast<usize>(Entry.SizeBytes), 0u);
        usize BytesRead = 0;
        if (!Bytes.empty() &&
            (!Vfs.ReadRange(CookedPath, Entry.OffsetBytes, Bytes.size(), Bytes, BytesRead) ||
             BytesRead != Bytes.size())) {
            Failure = core::Error{
                .Code = core::ErrorCode::IoFailed,
                .Message = std::format("chunk '{}' could not be read", FourCCText(Entry.ChunkId)),
            };
            return {};
        }
        return Bytes;
    }

    // Records Message as the failure when Condition is false (only the first failure is kept).
    void Check(bool Condition, std::string_view Message) {
        if (!Condition) {
            Refuse(std::string(Message));
        }
    }

    [[nodiscard]] core::Result<void> Finish() const {
        if (Failure) {
            return core::Fail(*Failure);
        }
        return {};
    }

private:
    const AssetChunkEntry* Require(u32 ChunkId) {
        if (Failure) {
            return nullptr;
        }
        const AssetChunkEntry* Entry = FindChunkEntry(Chunks, ChunkId);
        if (Entry == nullptr) {
            Refuse(std::format("chunk '{}' is missing", FourCCText(ChunkId)));
        }
        return Entry;
    }

    template <typename ElementType>
    std::vector<ElementType> Entries(std::span<const u8> Bytes) {
        std::vector<ElementType> Elements;
        if (!core::ReadPodArray(Bytes, Elements)) {
            Refuse(std::format("a chunk of {} bytes is not whole {}-byte entries", Bytes.size(), sizeof(ElementType)));
        }
        return Elements;
    }

    void Refuse(std::string Message) {
        if (!Failure) {
            Failure = core::Error{.Code = core::ErrorCode::InvalidData, .Message = std::move(Message)};
        }
    }

    const platform::VirtualFileSystem& Vfs;
    std::string_view CookedPath;
    std::span<const AssetChunkEntry> Chunks;
    std::optional<core::Error> Failure;
};

// Every submesh's LODs index only its own vertices.
core::Result<void> CheckSubmeshes(const MeshAssetData& Mesh) {
    for (const SubmeshBinaryDescription& Sub : Mesh.Submeshes) {
        if (Sub.LodCount == 0 || Sub.LodCount > MaxMeshLods ||
            static_cast<u64>(Sub.BaseVertex) + Sub.VertexCount > Mesh.Header.TotalVertexCount ||
            !AllFinite(Sub.BoundingSphere)) {
            return Malformed("a submesh has a bad LOD count, vertex range or bounds");
        }
        for (u32 LodIndex = 0; LodIndex < Sub.LodCount; ++LodIndex) {
            const MeshLodSliceBinary& Slice = Sub.Lods[LodIndex];
            if ((Slice.IndexCount % 3u) != 0u ||
                static_cast<u64>(Slice.FirstIndex) + Slice.IndexCount > Mesh.Header.TotalIndexCount) {
                return Malformed(std::format("submesh LOD {} has a bad index range", LodIndex));
            }
            for (u32 Offset = 0; Offset < Slice.IndexCount; ++Offset) {
                if (const u32 Index = Mesh.Indices[Slice.FirstIndex + Offset]; Index >= Sub.VertexCount) {
                    return Malformed(std::format("index {} is past its submesh's {} vertices", Index, Sub.VertexCount));
                }
            }
        }
    }
    return {};
}

// The morph target tables of a mesh whose header has HasMorphTargets.
core::Result<void> ReadMorphTargets(ContainerChunkReader& Reader, MeshAssetData& Mesh) {
    const MeshHeaderBinaryDescription& MeshHdr = Mesh.Header;
    Reader.Check(MeshHdr.MorphTargetCount > 0 && MeshHdr.MorphTargetCount <= 512u, "morph target count is not 1..512");
    const std::vector<MorphTargetBinaryDescription> RawTargets =
        Reader.Array<MorphTargetBinaryDescription>(ChunkMorphTargetTable, MeshHdr.MorphTargetCount);
    Mesh.MorphDeltas = Reader.Array<MorphDeltaVertexBinary>(
        ChunkVertexMorph,
        static_cast<u64>(MeshHdr.MorphTargetCount) * static_cast<u64>(MeshHdr.TotalVertexCount)
    );
    const std::vector<u8> NameBytes = Reader.OptionalBytes(ChunkMorphTargetNames);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return Read;
    }

    Mesh.MorphTargetNames.resize(MeshHdr.MorphTargetCount);
    Mesh.DefaultMorphWeights.resize(MeshHdr.MorphTargetCount, 0.0f);
    for (u32 TIndex = 0; TIndex < MeshHdr.MorphTargetCount; ++TIndex) {
        const MorphTargetBinaryDescription& Description = RawTargets[TIndex];
        Mesh.DefaultMorphWeights[TIndex] = Description.DefaultWeight;
        if (Description.NameLength > 0 &&
            static_cast<u64>(Description.NameOffset) + Description.NameLength <= NameBytes.size()) {
            Mesh.MorphTargetNames[TIndex] =
                core::AsText(std::span<const u8>(NameBytes).subspan(Description.NameOffset, Description.NameLength));
        }
    }
    const bool DeltasFinite = std::ranges::all_of(Mesh.MorphDeltas, [](const MorphDeltaVertexBinary& Delta) {
        return AllFinite(Delta.DeltaPosition) && AllFinite(Delta.DeltaNormal);
    });
    if (!AllFinite(Mesh.DefaultMorphWeights) || !DeltasFinite) {
        return Malformed("a morph target weight or delta is not finite");
    }
    return {};
}

core::Result<MeshAssetData> ParseMeshContainerFromVfs(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath
) {
    PLANA_PROFILE_SCOPE("Asset::ParseMeshContainer");
    const core::Result<AssetContainerDirectory> Directory = ReadContainerDirectory(Vfs, CookedPath, {AssetKind::Mesh});
    if (!Directory) {
        return core::Fail(Directory.error());
    }

    MeshAssetData Mesh{};
    Mesh.LogicalPath = std::string(LogicalKey);
    Mesh.ContentHash = core::Uuid{Directory->Header.ContentHashHigh, Directory->Header.ContentHashLow};
    ContainerChunkReader Reader(Vfs, CookedPath, Directory->Chunks);
    Mesh.Header = Reader.Header<MeshHeaderBinaryDescription>(ChunkMeshHeader);
    const MeshHeaderBinaryDescription& MeshHdr = Mesh.Header;
    Mesh.Submeshes = Reader.Array<SubmeshBinaryDescription>(ChunkSubmeshTable, MeshHdr.SubmeshCount);
    Mesh.Vertices = Reader.Array<PbrStaticVertex>(ChunkVertexBase, MeshHdr.TotalVertexCount);
    Mesh.Indices = Reader.Array<u32>(ChunkIndexU32, MeshHdr.TotalIndexCount);
    if ((MeshHdr.VertexFlags & MeshVertexFlags::HasExtraStream) != 0) {
        Mesh.ExtraVertices = Reader.Array<ExtraMeshVertex>(ChunkVertexExtra, MeshHdr.TotalVertexCount);
    }
    if ((MeshHdr.VertexFlags & MeshVertexFlags::HasSkinning) != 0) {
        Mesh.SkinVertices = Reader.Array<SkinnedVertexBinary>(ChunkVertexSkin, MeshHdr.TotalVertexCount);
    }
    const std::vector<u8> MaterialJsonBytes = Reader.OptionalBytes(ChunkMaterialRefTable);
    Reader.Check(AllFinite(MeshHdr.BoundingSphere), "the mesh bounds are not finite");
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(Read.error());
    }
    if (core::Result<void> Checked = CheckSubmeshes(Mesh); !Checked) {
        return core::Fail(Checked.error());
    }

    for (SkinnedVertexBinary& Sv : Mesh.SkinVertices) {
        const u32 WeightSum = static_cast<u32>(Sv.WeightsUnorm16[0]) + static_cast<u32>(Sv.WeightsUnorm16[1]) +
            static_cast<u32>(Sv.WeightsUnorm16[2]) + static_cast<u32>(Sv.WeightsUnorm16[3]);
        if (WeightSum == 0u) {
            Sv.JointIndices = {0u, 0u, 0u, 0u};
            Sv.WeightsUnorm16 = {65535u, 0u, 0u, 0u};
        }
    }

    if ((MeshHdr.VertexFlags & MeshVertexFlags::HasMorphTargets) != 0) {
        if (core::Result<void> Read = ReadMorphTargets(Reader, Mesh); !Read) {
            return core::Fail(Read.error());
        }
    }

    if (!MaterialJsonBytes.empty()) {
        if (core::Result<void> Read =
                ReadCookedStringArray(MaterialJsonBytes, "material_slots", Mesh.MaterialSlotPaths);
            !Read) {
            return core::Fail(Read.error());
        }
    }
    return Mesh;
}

core::Result<TextureAssetData> ParseTextureContainerFromVfs(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath
) {
    PLANA_PROFILE_SCOPE("Asset::ParseTextureContainer");
    const core::Result<AssetContainerDirectory> Directory =
        ReadContainerDirectory(Vfs, CookedPath, {AssetKind::Texture, AssetKind::Environment});
    if (!Directory) {
        return core::Fail(Directory.error());
    }

    ContainerChunkReader Reader(Vfs, CookedPath, Directory->Chunks);
    const auto TextureHdr = Reader.Header<TextureHeaderBinaryDescription>(ChunkTextureHeader);
    Reader.Check(
        TextureHdr.Width > 0 && TextureHdr.Width <= 65535u && TextureHdr.Height > 0 && TextureHdr.Height <= 65535u &&
            TextureHdr.MipLevels > 0 && TextureHdr.MipLevels <= 32u && TextureHdr.ArrayLayers > 0 &&
            TextureHdr.ArrayLayers <= 2048u && GetCookedMipBytes(TextureHdr.PixelFormat, 1, 1) > 0,
        "the texture size, mip count, layer count or pixel format is out of range"
    );
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(Read.error());
    }

    TextureAssetData Texture{};
    Texture.LogicalPath = std::string(LogicalKey);
    Texture.ContentHash = core::Uuid{Directory->Header.ContentHashHigh, Directory->Header.ContentHashLow};
    Texture.Header = TextureHdr;

    // Stream each subresource chunk independently via ReadRange (coarse-to-fine mip friendly).
    for (const AssetChunkEntry& Entry : Directory->Chunks) {
        if (Entry.ChunkId != ChunkTextureMip) {
            continue;
        }
        const u32 MipLevel = Entry.Param0 & 0xFFFFu;
        const u32 ArrayLayer = (Entry.Param0 >> 16u) & 0xFFFFu;
        const u32 MipWidth = Entry.Param1 & 0xFFFFu;
        const u32 MipHeight = (Entry.Param1 >> 16u) & 0xFFFFu;
        const u32 ExpectedW = std::max(1u, TextureHdr.Width >> std::min(MipLevel, 31u));
        const u32 ExpectedH = std::max(1u, TextureHdr.Height >> std::min(MipLevel, 31u));
        const u64 ExpectedBytes = GetCookedMipBytes(TextureHdr.PixelFormat, ExpectedW, ExpectedH);
        if (MipLevel >= TextureHdr.MipLevels || ArrayLayer >= TextureHdr.ArrayLayers ||
            (MipWidth != 0u && MipWidth != ExpectedW) || (MipHeight != 0u && MipHeight != ExpectedH) ||
            Entry.SizeBytes != ExpectedBytes) {
            return Malformed(std::format("mip {} of layer {} does not match the texture header", MipLevel, ArrayLayer));
        }

        TextureMipPayload Subresource{};
        Subresource.MipLevel = MipLevel;
        Subresource.ArrayLayer = ArrayLayer;
        Subresource.Width = ExpectedW;
        Subresource.Height = ExpectedH;
        Subresource.Pixels = Reader.Payload(Entry);
        Texture.Mips.push_back(std::move(Subresource));
    }
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(Read.error());
    }
    if (Texture.Mips.empty()) {
        return Malformed("the texture has no mip chunks");
    }
    return Texture;
}

core::Result<MaterialAssetData> ParseMaterialContainerFromVfs(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath
) {
    PLANA_PROFILE_SCOPE("Asset::ParseMaterialContainer");
    const core::Result<AssetContainerDirectory> Directory =
        ReadContainerDirectory(Vfs, CookedPath, {AssetKind::Material});
    if (!Directory) {
        return core::Fail(Directory.error());
    }

    ContainerChunkReader Reader(Vfs, CookedPath, Directory->Chunks);
    const std::vector<u8> HdrBytes = Reader.RequiredBytes(ChunkMaterialHeader);
    const std::vector<u8> MetaBytes = Reader.OptionalBytes(ChunkJsonMetadata);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(Read.error());
    }

    MaterialAssetData Material{};
    // Older, shorter layouts are accepted (DecodeMaterialBinaryDescription).
    if (!DecodeMaterialBinaryDescription(HdrBytes, Material.Description)) {
        return Malformed(std::format("a material header of {} bytes", HdrBytes.size()));
    }
    Material.LogicalPath = std::string(LogicalKey);
    Material.ContentHash = core::Uuid{Directory->Header.ContentHashHigh, Directory->Header.ContentHashLow};

    const auto HashToStringIfValid = [](const std::array<u64, 2>& RawHash) -> std::string {
        const core::Uuid Id{RawHash[0], RawHash[1]};
        return Id.IsValid() ? Id.ToString() : std::string{};
    };

    Material.AlbedoTexturePath = HashToStringIfValid(Material.Description.AlbedoTextureHash);
    Material.NormalTexturePath = HashToStringIfValid(Material.Description.NormalTextureHash);
    Material.OrmTexturePath = HashToStringIfValid(Material.Description.OrmTextureHash);
    Material.EmissiveTexturePath = HashToStringIfValid(Material.Description.EmissiveTextureHash);
    Material.CustomTexturePath = HashToStringIfValid(Material.Description.CustomTextureHash);
    Material.RampTexturePath = HashToStringIfValid(Material.Description.RampTextureHash);
    Material.FaceSdfTexturePath = HashToStringIfValid(Material.Description.FaceSdfTextureHash);
    Material.MatCapTexturePath = HashToStringIfValid(Material.Description.MatCapTextureHash);
    Material.DetailNormalTexturePath = HashToStringIfValid(Material.Description.DetailNormalTextureHash);

    if (!MetaBytes.empty()) {
        const auto ReadFields = [&Material](core::JsonObjectReader& Meta) {
            Meta.Read("source_name", Material.SourceName);
            Meta.Read("albedo_path", Material.AlbedoTexturePath);
            Meta.Read("normal_path", Material.NormalTexturePath);
            Meta.Read("orm_path", Material.OrmTexturePath);
            Meta.Read("emissive_path", Material.EmissiveTexturePath);
            Meta.Read("custom_path", Material.CustomTexturePath);
            Meta.Read("ramp_path", Material.RampTexturePath);
            Meta.Read("face_sdf_path", Material.FaceSdfTexturePath);
            Meta.Read("matcap_path", Material.MatCapTexturePath);
            Meta.Read("detail_normal_path", Material.DetailNormalTexturePath);
        };
        if (core::Result<void> Read = ReadCookedMetadata(MetaBytes, ReadFields); !Read) {
            return core::Fail(Read.error());
        }
    }
    return Material;
}

// One cooked joint, or why it is malformed.
core::Result<SkeletonJointDescription> ReadSkeletonJoint(
    const SkeletonJointBinaryDescription& Source,
    u32 Index,
    u32 JointCount,
    std::span<const u8> NameBytes
) {
    if (Source.ParentIndex < -1 || std::cmp_greater_equal(Source.ParentIndex, JointCount) ||
        std::cmp_equal(Source.ParentIndex, Index)) {
        return Malformed(std::format("joint {} has parent {}", Index, Source.ParentIndex));
    }
    if (!AllFinite(Source.BindTranslation) || !AllFinite(Source.BindRotationXyzw) || !AllFinite(Source.BindScale) ||
        !AllFinite(Source.InverseBindColumnMajor)) {
        return Malformed(std::format("joint {} has a bind pose that is not finite", Index));
    }
    SkeletonJointDescription Destination{};
    Destination.ParentIndex = Source.ParentIndex;
    if (Source.NameLength > 0 && static_cast<u64>(Source.NameOffset) + Source.NameLength <= NameBytes.size()) {
        Destination.Name = core::AsText(NameBytes.subspan(Source.NameOffset, Source.NameLength));
    }
    Destination.BindTranslation =
        core::Vec3{Source.BindTranslation[0], Source.BindTranslation[1], Source.BindTranslation[2]};
    const core::Quat RawQ{
        Source.BindRotationXyzw[3],
        Source.BindRotationXyzw[0],
        Source.BindRotationXyzw[1],
        Source.BindRotationXyzw[2]
    };
    const f32 QLengthSquared = glm::dot(RawQ, RawQ);
    Destination.BindRotation = (QLengthSquared > 1e-8f) ? glm::normalize(RawQ) : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    Destination.BindScale = core::Vec3{Source.BindScale[0], Source.BindScale[1], Source.BindScale[2]};
    for (usize Column = 0; Column < 4u; ++Column) {
        for (usize Row = 0; Row < 4u; ++Row) {
            Destination.InverseBindMatrix[static_cast<i32>(Column)][static_cast<i32>(Row)] =
                Source.InverseBindColumnMajor[Column * 4u + Row];
        }
    }
    return Destination;
}

core::Result<SkeletonAssetData> ParseSkeletonContainerFromVfs(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath
) {
    PLANA_PROFILE_SCOPE("Asset::ParseSkeletonContainer");
    const core::Result<AssetContainerDirectory> Directory =
        ReadContainerDirectory(Vfs, CookedPath, {AssetKind::Skeleton});
    if (!Directory) {
        return core::Fail(Directory.error());
    }

    ContainerChunkReader Reader(Vfs, CookedPath, Directory->Chunks);
    const auto SkeletonHdr = Reader.Header<SkeletonHeaderBinaryDescription>(ChunkSkeletonHeader);
    Reader.Check(
        SkeletonHdr.JointCount > 0 && SkeletonHdr.JointCount <= MaxSkeletonJoints,
        "the joint count is out of range"
    );
    const std::vector<SkeletonJointBinaryDescription> RawJoints =
        Reader.Array<SkeletonJointBinaryDescription>(ChunkSkeletonJoints, SkeletonHdr.JointCount);
    const std::vector<u8> NameBytes = Reader.OptionalBytes(ChunkSkeletonNames);
    const std::vector<u8> RigBytes = Reader.OptionalBytes(ChunkSkeletonMmdRig);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(Read.error());
    }

    SkeletonAssetData Skeleton{};
    Skeleton.LogicalPath = std::string(LogicalKey);
    Skeleton.ContentHash = core::Uuid{Directory->Header.ContentHashHigh, Directory->Header.ContentHashLow};
    Skeleton.RootJointIndex = std::min(SkeletonHdr.RootJointIndex, SkeletonHdr.JointCount - 1u);
    Skeleton.Joints.reserve(SkeletonHdr.JointCount);
    for (u32 Index = 0; Index < SkeletonHdr.JointCount; ++Index) {
        core::Result<SkeletonJointDescription> Joint =
            ReadSkeletonJoint(RawJoints[Index], Index, SkeletonHdr.JointCount, NameBytes);
        if (!Joint) {
            return core::Fail(Joint.error());
        }
        Skeleton.Joints.push_back(std::move(Joint).value());
    }

    if (!RigBytes.empty()) {
        core::Result<MmdRigData> Rig = MmdRigFromJsonText(core::AsText(RigBytes), SkeletonHdr.JointCount);
        if (!Rig) {
            return core::Fail(Rig.error().WithContext("MMD rig"));
        }
        Skeleton.MmdRig = std::move(Rig).value();
    }
    return Skeleton;
}

// The values per sample of one channel, or 0 when its target, interpolation or arity is out of range.
u32 AnimationChannelStride(const AnimationChannelBinaryDescription& Ch) {
    if (static_cast<u8>(Ch.TargetProperty) > static_cast<u8>(AnimationTargetProperty::IkEnabled) ||
        static_cast<u8>(Ch.Interpolation) > static_cast<u8>(AnimationInterpolation::Linear)) {
        return 0u;
    }
    switch (Ch.TargetProperty) {
        case AnimationTargetProperty::Rotation:
            return 4u;
        case AnimationTargetProperty::MorphWeights:
            return Ch.ValueArity <= 512u ? Ch.ValueArity : 0u;
        case AnimationTargetProperty::CameraOrbit:
            return AnimationCameraOrbitArity;
        case AnimationTargetProperty::EntityField:
            return Ch.ValueArity <= AnimationEntityFieldMaxArity ? Ch.ValueArity : 0u;
        case AnimationTargetProperty::IkEnabled:
            return 1u;
        case AnimationTargetProperty::Translation:
        case AnimationTargetProperty::Scale:
            return 3u;
    }
    return 0u;
}

// Every channel's samples lie inside the key tables, in time order.
core::Result<void> CheckAnimationChannels(const AnimationAssetData& Animation) {
    for (usize ChannelIndex = 0; ChannelIndex < Animation.Channels.size(); ++ChannelIndex) {
        const AnimationChannelBinaryDescription& Ch = Animation.Channels[ChannelIndex];
        const u32 Stride = AnimationChannelStride(Ch);
        if (Stride == 0u || static_cast<u64>(Ch.FirstTimeIndex) + Ch.SampleCount > Animation.KeyframeTimes.size() ||
            static_cast<u64>(Ch.FirstValueIndex) + static_cast<u64>(Ch.SampleCount) * Stride >
                Animation.KeyframeValues.size()) {
            return Malformed(std::format("channel {} has a bad target, arity or key range", ChannelIndex));
        }
        const std::span<const f32> Times(Animation.KeyframeTimes.data() + Ch.FirstTimeIndex, Ch.SampleCount);
        if (!std::ranges::is_sorted(Times)) {
            return Malformed(std::format("channel {} has keys out of time order", ChannelIndex));
        }
    }
    return {};
}

core::Result<AnimationAssetData> ParseAnimationContainerFromVfs(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath
) {
    PLANA_PROFILE_SCOPE("Asset::ParseAnimationContainer");
    const core::Result<AssetContainerDirectory> Directory =
        ReadContainerDirectory(Vfs, CookedPath, {AssetKind::Animation});
    if (!Directory) {
        return core::Fail(Directory.error());
    }

    AnimationAssetData Animation{};
    Animation.LogicalPath = std::string(LogicalKey);
    Animation.ContentHash = core::Uuid{Directory->Header.ContentHashHigh, Directory->Header.ContentHashLow};
    ContainerChunkReader Reader(Vfs, CookedPath, Directory->Chunks);
    const auto AnimationHdr = Reader.Header<AnimationHeaderBinaryDescription>(ChunkAnimationHeader);
    Reader.Check(
        std::isfinite(AnimationHdr.DurationSec) && AnimationHdr.DurationSec >= 0.0f,
        "the duration is not a finite, non-negative time"
    );
    Animation.DurationSec = AnimationHdr.DurationSec;
    Animation.Channels =
        Reader.Array<AnimationChannelBinaryDescription>(ChunkAnimationChannels, AnimationHdr.ChannelCount);
    Animation.KeyframeTimes = Reader.Array<f32>(ChunkAnimationTimes, AnimationHdr.TotalTimeFloatCount);
    Animation.KeyframeValues = Reader.Array<f32>(ChunkAnimationValues, AnimationHdr.TotalValueFloatCount);
    Animation.CutTimes = Reader.OptionalArray<f32>(ChunkAnimationCuts);
    const std::vector<u8> NameBytes = Reader.OptionalBytes(ChunkAnimationJointNames);
    const std::vector<u8> MetaBytes = Reader.OptionalBytes(ChunkJsonMetadata);
    Reader.Check(
        AllFinite(Animation.KeyframeTimes) && AllFinite(Animation.KeyframeValues),
        "a key time or value is not finite"
    );
    Reader.Check(
        AllFinite(Animation.CutTimes) && std::ranges::is_sorted(Animation.CutTimes),
        "the cut times are not finite and in order"
    );
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(Read.error());
    }
    if (core::Result<void> Checked = CheckAnimationChannels(Animation); !Checked) {
        return core::Fail(Checked.error());
    }

    if (!NameBytes.empty()) {
        if (core::Result<void> Read = ReadCookedStringArray(NameBytes, "channel_targets", Animation.ChannelTargetNames);
            !Read) {
            return core::Fail(Read.error());
        }
    }
    if (!MetaBytes.empty()) {
        f32 HipsHeight = 0.0f;
        const auto ReadFields = [&Animation, &HipsHeight](core::JsonObjectReader& Meta) {
            Meta.Read("clip_name", Animation.ClipName);
            Meta.Read("source_avatar", Animation.SourceAvatarPath);
            Meta.Read("source_hips_height_m", HipsHeight);
        };
        if (core::Result<void> Read = ReadCookedMetadata(MetaBytes, ReadFields); !Read) {
            return core::Fail(Read.error());
        }
        if (HipsHeight > 0.0f) {
            Animation.SourceHipsHeightM = HipsHeight;
        }
    }
    return Animation;
}

// The folder that holds a manifest's own folder. The cooker writes each cooked path from there ("cooked/<hash>.passet"
// beside "cooked/asset_manifest.json"), so a game's "game://cooked/asset_manifest.json" routes into "game://cooked/".
[[nodiscard]] std::string_view ManifestRootOf(std::string_view ManifestLogicalPath) {
    const usize FileSlash = ManifestLogicalPath.rfind('/');
    if (FileSlash == std::string_view::npos) {
        return {};
    }
    const usize FolderSlash = ManifestLogicalPath.substr(0, FileSlash).rfind('/');
    return FolderSlash == std::string_view::npos ? std::string_view{} : ManifestLogicalPath.substr(0, FolderSlash + 1);
}

// `assets`: asset key -> cooked path below ManifestRoot, written as the path itself (avatars) or as the cooker's entry
// object.
void ReadManifestAssets(
    core::JsonObjectReader& Assets,
    std::string_view ManifestRoot,
    std::unordered_map<std::string, std::string>& OutRoutes
) {
    for (const std::string& Key : Assets.Keys()) {
        std::string CookedPath;
        if (const core::Json* Value = Assets.Find(Key); Value != nullptr && Value->IsObject()) {
            Assets.ReadObject(Key, [&CookedPath](core::JsonObjectReader& Entry) {
                std::string ContentHash;
                std::string Kind;
                Entry.ReadRequired("cooked_path", CookedPath);
                Entry.Read("content_hash", ContentHash);
                Entry.Read("kind", Kind);
            });
        } else {
            Assets.Read(Key, CookedPath);
        }
        if (std::string AssetKey = CheckAssetKey(Key); !AssetKey.empty() && !CookedPath.empty()) {
            OutRoutes[std::move(AssetKey)] = std::string(ManifestRoot) + CookedPath;
        }
    }
}

void ReadManifestModelNode(core::JsonObjectReader& Reader, CookedModelNodeDescription& Out) {
    Reader.Read("name", Out.Name);
    Reader.Read("mesh", Out.MeshLogicalPath);
    Reader.Read("skeleton", Out.SkeletonLogicalPath);
    Reader.Read("materials", Out.MaterialSlotPaths);
    std::optional<std::vector<f32>> Matrix;
    Reader.Read("matrix", Matrix);
    if (Matrix) {
        if (Matrix->size() != 16u) {
            Reader.Fail("matrix", "must hold 16 numbers (column-major 4x4)");
            return;
        }
        for (usize Index = 0; Index < 16u; ++Index) {
            Out.LocalToModel[static_cast<glm::length_t>(Index / 4u)][static_cast<glm::length_t>(Index % 4u)] =
                (*Matrix)[Index];
        }
    }
}

// `models`: model key -> its cooked prefab (nodes with mesh, skeleton and material slots).
void ReadManifestModels(core::JsonObjectReader& Models, std::unordered_map<std::string, CookedModelEntry>& OutModels) {
    for (const std::string& ModelKey : Models.Keys()) {
        CookedModelEntry Entry{};
        Models.ReadObject(ModelKey, [&Entry](core::JsonObjectReader& Model) {
            Model.Read("skeleton", Entry.SkeletonLogicalPath);
            Model.Read("avatar", Entry.AvatarLogicalPath);
            Model.Read("animations", Entry.AnimationLogicalPaths);
            if (!Model.Has("nodes")) {
                Model.Fail("nodes", "is required");
            }
            Model.ReadArray("nodes", Entry.Nodes, ReadManifestModelNode);
        });
        Entry.SourceLogicalPath = CheckAssetKey(ModelKey);
        Entry.SkeletonLogicalPath = CheckAssetKey(Entry.SkeletonLogicalPath);
        Entry.AvatarLogicalPath = CheckAssetKey(Entry.AvatarLogicalPath);
        for (std::string& Animation : Entry.AnimationLogicalPaths) {
            Animation = CheckAssetKey(Animation);
        }
        for (CookedModelNodeDescription& Node : Entry.Nodes) {
            Node.MeshLogicalPath = CheckAssetKey(Node.MeshLogicalPath);
            Node.SkeletonLogicalPath =
                Node.SkeletonLogicalPath.empty() ? Entry.SkeletonLogicalPath : CheckAssetKey(Node.SkeletonLogicalPath);
            for (std::string& Material : Node.MaterialSlotPaths) {
                Material = CheckAssetKey(Material);
            }
        }
        OutModels[Entry.SourceLogicalPath] = std::move(Entry);
    }
}

}  // namespace

struct AssetManager::ImplState {
    platform::VirtualFileSystem* Vfs = nullptr;
    core::JobSystem* Jobs = nullptr;
    std::atomic<bool> Initialized{false};
    std::atomic<bool> AcceptingRequests{false};
    std::shared_ptr<AssetManagerToken> LeaseToken;

    mutable std::mutex TableMutex;

    std::unordered_map<std::string, std::string> LogicalToCookedPath;
    // FindModelPrefab hands out plain pointers, so an entry never changes: a reloaded manifest puts a new entry in and
    // keeps the old one in RetiredModelPrefabs until Shutdown.
    std::unordered_map<std::string, std::unique_ptr<const CookedModelEntry>> ModelPrefabs;
    std::vector<std::unique_ptr<const CookedModelEntry>> RetiredModelPrefabs;
    std::unordered_map<std::string, HumanoidAvatarPtr> AvatarsByKey;
    std::unordered_map<std::string, HumanoidAvatarPtr> UnresolvedAvatarsByKey;
    std::unordered_map<std::string, HumanoidAvatarPtr> MemoryAvatars;

    AssetTable<MeshAssetData, MeshAssetHandle> Meshes;
    AssetTable<TextureAssetData, TextureAssetHandle> Textures;
    AssetTable<MaterialAssetData, MaterialAssetHandle> Materials;
    AssetTable<SkeletonAssetData, SkeletonAssetHandle> Skeletons;
    AssetTable<AnimationAssetData, AnimationAssetHandle> Animations;

    mutable std::mutex JobsMutex;
    std::vector<core::JobHandle> ActiveJobs;
    std::atomic<u32> PendingAsyncLoads{0};
    std::atomic<u64> CompletedAsyncLoads{0};
    std::atomic<u64> FailedLoads{0};

    // Counts one async request as pending before the one AcceptingRequests check, like JobSystem::TryReserveInFlight.
    // Shutdown clears AcceptingRequests and then waits for PendingAsyncLoads to reach zero, so (both sides
    // sequentially consistent) either this check sees the shutdown and backs out, or Shutdown waits for the request.
    [[nodiscard]] bool TryReservePendingLoad() noexcept {
        PendingAsyncLoads.fetch_add(1, std::memory_order_seq_cst);
        if (AcceptingRequests.load(std::memory_order_seq_cst)) {
            return true;
        }
        ReleasePendingLoad();
        return false;
    }

    void ReleasePendingLoad() noexcept {
        PendingAsyncLoads.fetch_sub(1, std::memory_order_release);
    }

    void TrackJob(core::JobHandle Handle) {
        if (!Handle.IsValid()) {
            return;
        }
        std::scoped_lock Lock(JobsMutex);
        std::erase_if(ActiveJobs, [](const core::JobHandle& Item) {
            return Item.IsComplete();
        });
        ActiveJobs.push_back(std::move(Handle));
    }

    [[nodiscard]] std::string ResolveCookedUnlocked(std::string_view RawKey) const {
        std::string CleanKey = CheckAssetKey(RawKey);
        if (CleanKey.empty()) {
            return {};
        }
        if (const auto Found = LogicalToCookedPath.find(CleanKey); Found != LogicalToCookedPath.end()) {
            return Found->second;
        }
        return CleanKey;
    }

    // Ready skeleton stored under `Key` or under its cooked route. Caller holds TableMutex.
    [[nodiscard]] SkeletonAssetPtr FindReadySkeletonUnlocked(const std::string& Key) const {
        if (SkeletonAssetPtr Direct = Skeletons.FindReady(Key); Direct != nullptr) {
            return Direct;
        }
        const std::string CookedKey = ResolveCookedUnlocked(Key);
        return CookedKey.empty() ? nullptr : Skeletons.FindReady(CookedKey);
    }

    // Returns a retained handle for `RawKey`: the cached slot when the key (or its cooked route) is
    // already known, otherwise a new Loading slot whose container `Parse` reads on a worker job.
    template <typename DataType, typename HandleType, typename ParseFunction>
    [[nodiscard]] HandleType RequestAsync(
        AssetTable<DataType, HandleType>& Table,
        std::string_view RawKey,
        const char* KindName,
        ParseFunction Parse
    ) {
        if (!Initialized.load(std::memory_order_acquire) || !TryReservePendingLoad()) {
            return {};
        }
        std::string Key = CheckAssetKey(RawKey);
        if (Key.empty()) {
            ReleasePendingLoad();
            return {};
        }

        std::string CookedPath;
        HandleType Handle{};
        {
            std::scoped_lock Lock(TableMutex);
            if (const HandleType Cached = Table.Acquire(Key); Cached.IsValid()) {
                ReleasePendingLoad();
                return Cached;
            }
            CookedPath = ResolveCookedUnlocked(Key);
            if (!CookedPath.empty()) {
                if (const HandleType Cached = Table.Acquire(CookedPath, Key); Cached.IsValid()) {
                    ReleasePendingLoad();
                    return Cached;
                }
            }
            Handle = Table.BeginLoad(Key, CookedPath);
        }

        struct LoadJobPayload {
            std::string Key;
            std::string CookedPath;
            HandleType Handle;
        };
        auto JobContext = std::make_shared<LoadJobPayload>(LoadJobPayload{
            .Key = std::move(Key),
            .CookedPath = std::move(CookedPath),
            .Handle = Handle,
        });

        platform::VirtualFileSystem* VfsPtr = Vfs;

        core::JobHandle Job = Jobs->Dispatch([this, &Table, VfsPtr, JobContext, KindName, Parse]() {
            core::Result<DataType> Parsed = Parse(*VfsPtr, JobContext->Key, JobContext->CookedPath);
            const bool Ok = Parsed.has_value();
            const core::Uuid ContentHash = Ok ? Parsed->ContentHash : core::Uuid{};
            const std::string Failure = Ok ? std::string() : Parsed.error().Message;
            std::shared_ptr<DataType> Data = Ok ? std::make_shared<DataType>(std::move(Parsed).value()) : nullptr;

            // Counted and logged before the load completes, so a caller woken by the completion already sees both.
            if (Ok) {
                CompletedAsyncLoads.fetch_add(1, std::memory_order_relaxed);
            } else {
                FailedLoads.fetch_add(1, std::memory_order_relaxed);
                PLANA_LOG_WARN(
                    Asset,
                    "Failed to load {} '{}' (cooked='{}'): {}",
                    KindName,
                    JobContext->Key,
                    JobContext->CookedPath,
                    Failure
                );
            }
            {
                std::scoped_lock Lock(TableMutex);
                Table.CompleteLoad(JobContext->Handle, std::move(Data), ContentHash);
            }
            ReleasePendingLoad();
        });

        if (!Job.IsValid()) {
            {
                std::scoped_lock Lock(TableMutex);
                Table.CompleteLoad(Handle, nullptr, core::Uuid{});
            }
            FailedLoads.fetch_add(1, std::memory_order_relaxed);
            PLANA_LOG_WARN(Asset, "Job system refused the load of {} '{}'", KindName, JobContext->Key);
            ReleasePendingLoad();
            return Handle;
        }
        {
            std::scoped_lock Lock(TableMutex);
            Table.SetLoadJob(Handle, Job);
        }
        TrackJob(Job);
        return Handle;
    }

    // Blocks until `Handle` leaves the Loading state.
    template <typename DataType, typename HandleType>
    void WaitUntilLoaded(const AssetTable<DataType, HandleType>& Table, HandleType Handle) {
        while (true) {
            core::JobHandle SlotJob{};
            {
                std::scoped_lock Lock(TableMutex);
                if (Table.GetState(Handle) != AssetLoadState::Loading) {
                    return;
                }
                SlotJob = Table.GetLoadJob(Handle);
            }
            if (SlotJob.IsValid()) {
                Jobs->Wait(SlotJob);
            } else {
                std::this_thread::yield();
            }
        }
    }

    template <typename DataType, typename HandleType>
    [[nodiscard]] HandleType RegisterMemory(
        AssetTable<DataType, HandleType>& Table,
        std::string_view LogicalKey,
        DataType Data
    ) {
        if (!Initialized.load(std::memory_order_acquire) || !AcceptingRequests.load(std::memory_order_acquire)) {
            return {};
        }
        const std::string Key = CheckAssetKey(LogicalKey);
        if (Key.empty()) {
            return {};
        }
        Data.LogicalPath = Key;
        auto Shared = std::make_shared<const DataType>(std::move(Data));

        std::scoped_lock Lock(TableMutex);
        return Table.RegisterMemory(Key, std::move(Shared));
    }
};

AssetManager::AssetManager()
    : Impl(std::make_unique<ImplState>()) {}

AssetManager::~AssetManager() {
    Shutdown();
}

bool AssetManager::Initialize(
    platform::VirtualFileSystem& InVfs,
    core::JobSystem& InJobs,
    std::string_view ManifestLogicalPath
) {
    if (Impl->Initialized.load(std::memory_order_acquire)) {
        return true;
    }
    Impl->Vfs = &InVfs;
    Impl->Jobs = &InJobs;
    Impl->LeaseToken = std::make_shared<AssetManagerToken>(this);
    Impl->PendingAsyncLoads.store(0, std::memory_order_relaxed);
    Impl->CompletedAsyncLoads.store(0, std::memory_order_relaxed);
    Impl->FailedLoads.store(0, std::memory_order_relaxed);
    Impl->AcceptingRequests.store(true, std::memory_order_release);
    Impl->Initialized.store(true, std::memory_order_release);

    if (!ManifestLogicalPath.empty() && InVfs.Exists(ManifestLogicalPath)) {
        if (const core::Result<void> Loaded = ReloadManifest(ManifestLogicalPath); !Loaded) {
            PLANA_LOG_ERROR(Asset, "{}; cooked assets do not load", Loaded.error().Message);
        }
    }
    return true;
}

void AssetManager::Shutdown() {
    if (!Impl || !Impl->AcceptingRequests.exchange(false, std::memory_order_seq_cst)) {
        return;
    }

    WaitAllPending();

    {
        std::scoped_lock Lock(Impl->TableMutex);
        Impl->LogicalToCookedPath.clear();
        Impl->ModelPrefabs.clear();
        Impl->RetiredModelPrefabs.clear();
        Impl->AvatarsByKey.clear();
        Impl->UnresolvedAvatarsByKey.clear();
        Impl->MemoryAvatars.clear();
        Impl->Meshes.Clear();
        Impl->Textures.Clear();
        Impl->Materials.Clear();
        Impl->Skeletons.Clear();
        Impl->Animations.Clear();
    }

    if (Impl->LeaseToken) {
        Impl->LeaseToken->store(nullptr, std::memory_order_release);
        Impl->LeaseToken.reset();
    }
    Impl->Vfs = nullptr;
    Impl->Jobs = nullptr;
    Impl->Initialized.store(false, std::memory_order_release);
}

bool AssetManager::IsInitialized() const noexcept {
    return Impl && Impl->Initialized.load(std::memory_order_acquire);
}

core::Result<void> AssetManager::ReloadManifest(std::string_view ManifestLogicalPath) {
    if (!IsInitialized() || ManifestLogicalPath.empty()) {
        return core::Fail(core::ErrorCode::Internal, "the asset manager reloads a manifest only once initialized");
    }

    std::string RawText;
    if (!Impl->Vfs->ReadText(ManifestLogicalPath, RawText)) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("asset manifest '{}' could not be read", ManifestLogicalPath)
        );
    }

    const core::Json Root = core::Json::Parse(RawText).value_or(core::Json());
    core::JsonObjectReader Reader(Root, "asset manifest");
    u32 SchemaVersion = 0;
    Reader.Read("schema_version", SchemaVersion);
    if (!Reader.HasError() && SchemaVersion != AssetManifestSchemaVersion) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            std::format(
                "asset manifest '{}' is schema_version {} (expected {}); build again to recook the assets",
                ManifestLogicalPath,
                SchemaVersion,
                AssetManifestSchemaVersion
            )
        );
    }

    std::unordered_map<std::string, std::string> NewRoutes;
    std::unordered_map<std::string, CookedModelEntry> NewModels;
    Reader.ReadObject("assets", [&NewRoutes, ManifestLogicalPath](core::JsonObjectReader& Assets) {
        ReadManifestAssets(Assets, ManifestRootOf(ManifestLogicalPath), NewRoutes);
    });
    Reader.ReadObject("models", [&NewModels](core::JsonObjectReader& Models) {
        ReadManifestModels(Models, NewModels);
    });
    if (const core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(Read.error().WithContext(std::format("malformed asset manifest '{}'", ManifestLogicalPath)));
    }

    {
        std::scoped_lock Lock(Impl->TableMutex);
        for (auto& [Key, Cooked] : NewRoutes) {
            Impl->LogicalToCookedPath[Key] = std::move(Cooked);
        }
        for (auto& [Key, Model] : NewModels) {
            std::unique_ptr<const CookedModelEntry>& Slot = Impl->ModelPrefabs[Key];
            if (Slot != nullptr) {
                Impl->RetiredModelPrefabs.push_back(std::move(Slot));
            }
            Slot = std::make_unique<const CookedModelEntry>(std::move(Model));
        }
        Impl->AvatarsByKey.clear();

        // Purge any previously Failed slots so newly cooked assets automatically retry on demand.
        Impl->Meshes.PurgeFailed();
        Impl->Textures.PurgeFailed();
        Impl->Materials.PurgeFailed();
        Impl->Skeletons.PurgeFailed();
        Impl->Animations.PurgeFailed();
    }

    return {};
}

core::JobHandle AssetManager::ReadChunkAsync(
    std::string_view LogicalOrPhysicalPath,
    u64 OffsetBytes,
    usize SizeBytes,
    std::function<void(ChunkReadResult&&)> CompletionCallback
) {
    if (!IsInitialized() || !Impl->TryReservePendingLoad()) {
        if (CompletionCallback) {
            CompletionCallback(ChunkReadResult{});
        }
        return {};
    }

    struct ChunkJobPayload {
        std::string PathCopy;
        std::function<void(ChunkReadResult&&)> Callback;
    };
    auto JobContext = std::make_shared<ChunkJobPayload>(ChunkJobPayload{
        .PathCopy = std::string(LogicalOrPhysicalPath),
        .Callback = std::move(CompletionCallback),
    });
    platform::VirtualFileSystem* VfsPtr = Impl->Vfs;

    core::JobHandle Handle = Impl->Jobs->Dispatch([this, VfsPtr, JobContext, OffsetBytes, SizeBytes] {
        PLANA_PROFILE_SCOPE("Asset::ReadChunkAsync");
        ChunkReadResult Result{};
        Result.OffsetBytes = OffsetBytes;
        Result.Bytes.resize(SizeBytes);

        usize BytesRead = 0;
        if (VfsPtr->ReadRange(JobContext->PathCopy, OffsetBytes, SizeBytes, Result.Bytes, BytesRead)) {
            Result.Bytes.resize(BytesRead);
            Result.Success = true;
        } else {
            Result.Bytes.clear();
            Result.Success = false;
        }

        Impl->ReleasePendingLoad();
        if (JobContext->Callback) {
            JobContext->Callback(std::move(Result));
        }
    });

    if (!Handle.IsValid()) {
        PLANA_LOG_WARN(Asset, "Job system refused the chunk read of '{}'", JobContext->PathCopy);
        Impl->ReleasePendingLoad();
        if (JobContext->Callback) {
            JobContext->Callback(ChunkReadResult{.OffsetBytes = OffsetBytes});
        }
        return {};
    }
    Impl->TrackJob(Handle);
    return Handle;
}

std::string AssetManager::ResolveCookedPath(std::string_view LogicalOrHashKey) const {
    if (!IsInitialized()) {
        return {};
    }
    std::scoped_lock Lock(Impl->TableMutex);
    return Impl->ResolveCookedUnlocked(LogicalOrHashKey);
}

const CookedModelEntry* AssetManager::FindModelPrefab(std::string_view SourceLogicalPath) const {
    if (!IsInitialized()) {
        return nullptr;
    }
    std::scoped_lock Lock(Impl->TableMutex);
    const std::string Clean = CheckAssetKey(SourceLogicalPath);
    const auto Found = Impl->ModelPrefabs.find(Clean);
    return Found != Impl->ModelPrefabs.end() ? Found->second.get() : nullptr;
}

HumanoidAvatarPtr AssetManager::FindOrLoadAvatar(std::string_view AvatarOrSkeletonKey) {
    if (!IsInitialized() || AvatarOrSkeletonKey.empty()) {
        return nullptr;
    }
    const std::string Clean = CheckAssetKey(AvatarOrSkeletonKey);
    if (Clean.empty()) {
        return nullptr;
    }

    std::vector<std::string> CandidateVfsPaths;
    SkeletonAssetPtr ReadySkeleton;
    std::string SkeletonKeyGuess = Clean;

    {
        std::scoped_lock Lock(Impl->TableMutex);
        if (const auto MemoryIt = Impl->MemoryAvatars.find(Clean); MemoryIt != Impl->MemoryAvatars.end()) {
            return MemoryIt->second;
        }
        if (const auto CachedIt = Impl->AvatarsByKey.find(Clean); CachedIt != Impl->AvatarsByKey.end()) {
            return CachedIt->second;
        }

        std::string Prefix = Clean;
        if (const usize Slash = Prefix.rfind('/'); Slash != std::string::npos) {
            const std::string_view Tail(Prefix.data() + Slash + 1u, Prefix.size() - Slash - 1u);
            if (Tail == "skeleton" || Tail.starts_with("skeleton_") || Tail == "avatar" || Tail.starts_with("mesh_")) {
                Prefix.resize(Slash);
            }
        }

        auto PushUniqueCandidate = [&](std::string Path) {
            if (!Path.empty() && std::ranges::find(CandidateVfsPaths, Path) == CandidateVfsPaths.end()) {
                CandidateVfsPaths.push_back(std::move(Path));
            }
        };

        if (Clean.ends_with(".avatar.json")) {
            PushUniqueCandidate(Clean);
        }
        PushUniqueCandidate(Impl->ResolveCookedUnlocked(Clean));
        if (!Prefix.empty()) {
            if (const auto ModelIt = Impl->ModelPrefabs.find(Prefix); ModelIt != Impl->ModelPrefabs.end()) {
                if (!ModelIt->second->AvatarLogicalPath.empty()) {
                    PushUniqueCandidate(Impl->ResolveCookedUnlocked(ModelIt->second->AvatarLogicalPath));
                    PushUniqueCandidate(ModelIt->second->AvatarLogicalPath);
                }
                if (!ModelIt->second->SkeletonLogicalPath.empty()) {
                    SkeletonKeyGuess = ModelIt->second->SkeletonLogicalPath;
                }
            }
            PushUniqueCandidate(Impl->ResolveCookedUnlocked(Prefix + "/avatar"));
            if (SkeletonKeyGuess == Clean && Clean.find("/skeleton") == std::string::npos) {
                SkeletonKeyGuess = Prefix + "/skeleton";
            }
        }

        auto LookupReadySkeleton = [&](const std::string& SkKey) -> SkeletonAssetPtr {
            return Impl->FindReadySkeletonUnlocked(SkKey);
        };

        ReadySkeleton = LookupReadySkeleton(Clean);
        if (!ReadySkeleton && SkeletonKeyGuess != Clean) {
            ReadySkeleton = LookupReadySkeleton(SkeletonKeyGuess);
        }

        if (const auto UnresolvedIt = Impl->UnresolvedAvatarsByKey.find(Clean);
            UnresolvedIt != Impl->UnresolvedAvatarsByKey.end()) {
            const HumanoidAvatarPtr& CachedUnresolved = UnresolvedIt->second;
            SkeletonAssetPtr ResolveSkeleton = ReadySkeleton;
            if (!ResolveSkeleton && CachedUnresolved && !CachedUnresolved->SkeletonLogicalPath.empty()) {
                ResolveSkeleton = LookupReadySkeleton(CachedUnresolved->SkeletonLogicalPath);
            }
            if (!ResolveSkeleton || !CachedUnresolved) {
                return CachedUnresolved;
            }
            HumanoidAvatarData ResolvedCopy = *CachedUnresolved;
            ResolvedCopy.ResolveJointIndices(*ResolveSkeleton);
            auto PromotedPtr = std::make_shared<const HumanoidAvatarData>(std::move(ResolvedCopy));
            Impl->AvatarsByKey[Clean] = PromotedPtr;
            Impl->UnresolvedAvatarsByKey.erase(UnresolvedIt);
            return PromotedPtr;
        }
    }

    for (const std::string& VfsPath : CandidateVfsPaths) {
        if (!VfsPath.ends_with(".json") || Impl->Vfs == nullptr || !Impl->Vfs->Exists(VfsPath)) {
            continue;
        }
        std::string JsonText;
        if (!Impl->Vfs->ReadText(VfsPath, JsonText)) {
            continue;
        }
        core::Result<HumanoidAvatarData> ParsedAvatar = HumanoidAvatarFromJsonText(JsonText, ReadySkeleton.get());
        if (!ParsedAvatar) {
            PLANA_LOG_WARN(Asset, "Humanoid avatar '{}': {}", VfsPath, ParsedAvatar.error().Message);
            continue;
        }
        HumanoidAvatarData Parsed = std::move(ParsedAvatar).value();
        {
            if (!ReadySkeleton && !Parsed.SkeletonLogicalPath.empty()) {
                SkeletonAssetPtr LateSkeleton;
                {
                    std::scoped_lock Lock(Impl->TableMutex);
                    LateSkeleton = Impl->FindReadySkeletonUnlocked(Parsed.SkeletonLogicalPath);
                }
                if (LateSkeleton) {
                    Parsed.ResolveJointIndices(*LateSkeleton);
                }
            }
            bool HasUnresolvedJoints = false;
            for (const HumanoidBoneMapping& Bone : Parsed.Bones) {
                if (!Bone.JointName.empty() && Bone.JointIndex < 0) {
                    HasUnresolvedJoints = true;
                    break;
                }
            }
            Parsed.LogicalPath = Clean;
            auto Ptr = std::make_shared<const HumanoidAvatarData>(std::move(Parsed));
            {
                std::scoped_lock Lock(Impl->TableMutex);
                if (!HasUnresolvedJoints) {
                    Impl->AvatarsByKey[Clean] = Ptr;
                    Impl->UnresolvedAvatarsByKey.erase(Clean);
                } else {
                    Impl->UnresolvedAvatarsByKey[Clean] = Ptr;
                }
            }
            return Ptr;
        }
    }

    if (ReadySkeleton) {
        HumanoidAvatarData Heuristic = BuildHeuristicAvatarFromSkeleton(*ReadySkeleton);
        Heuristic.LogicalPath = Clean;
        auto Ptr = std::make_shared<const HumanoidAvatarData>(std::move(Heuristic));
        std::scoped_lock Lock(Impl->TableMutex);
        Impl->AvatarsByKey[Clean] = Ptr;
        return Ptr;
    }

    return nullptr;
}

void AssetManager::RegisterMemoryAvatar(std::string_view LogicalKey, HumanoidAvatarData Avatar) {
    if (!IsInitialized() || LogicalKey.empty()) {
        return;
    }
    const std::string Clean = CheckAssetKey(LogicalKey);
    Avatar.LogicalPath = Clean;
    auto Ptr = std::make_shared<const HumanoidAvatarData>(std::move(Avatar));
    std::scoped_lock Lock(Impl->TableMutex);
    Impl->MemoryAvatars[Clean] = Ptr;
    Impl->AvatarsByKey[Clean] = Ptr;
    Impl->UnresolvedAvatarsByKey.erase(Clean);
}

template <typename HandleType>
AssetLease<HandleType> AssetManager::Adopt(HandleType Handle) const noexcept {
    if (!IsInitialized() || !Handle.IsValid()) {
        return {};
    }
    return {Impl->LeaseToken, Handle};
}

MeshLease AssetManager::LoadMeshAsync(std::string_view LogicalOrHashKey) {
    return Adopt(Impl->RequestAsync(Impl->Meshes, LogicalOrHashKey, "mesh", &ParseMeshContainerFromVfs));
}

MeshLease AssetManager::LoadMeshSync(std::string_view LogicalOrHashKey) {
    MeshLease Lease = LoadMeshAsync(LogicalOrHashKey);
    if (Lease.IsValid()) {
        Impl->WaitUntilLoaded(Impl->Meshes, Lease.Get());
    }
    return Lease;
}

MeshLease AssetManager::RegisterMemoryMesh(std::string_view LogicalKey, MeshAssetData Data) {
    return Adopt(Impl->RegisterMemory(Impl->Meshes, LogicalKey, std::move(Data)));
}

void AssetManager::Retain(MeshAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    Impl->Meshes.Retain(Handle);
}

void AssetManager::Release(MeshAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    Impl->Meshes.Release(Handle);
}

AssetLoadState AssetManager::GetMeshState(MeshAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    return Impl->Meshes.GetState(Handle);
}

MeshAssetPtr AssetManager::GetMesh(MeshAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    return Impl->Meshes.Get(Handle);
}

u32 AssetManager::GetMeshRefCount(MeshAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    return Impl->Meshes.GetRefCount(Handle);
}

TextureLease AssetManager::LoadTextureAsync(std::string_view LogicalOrHashKey) {
    return Adopt(Impl->RequestAsync(Impl->Textures, LogicalOrHashKey, "texture", &ParseTextureContainerFromVfs));
}

TextureLease AssetManager::LoadTextureSync(std::string_view LogicalOrHashKey) {
    TextureLease Lease = LoadTextureAsync(LogicalOrHashKey);
    if (Lease.IsValid()) {
        Impl->WaitUntilLoaded(Impl->Textures, Lease.Get());
    }
    return Lease;
}

TextureLease AssetManager::RegisterMemoryTexture(std::string_view LogicalKey, TextureAssetData Data) {
    return Adopt(Impl->RegisterMemory(Impl->Textures, LogicalKey, std::move(Data)));
}

void AssetManager::Retain(TextureAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    Impl->Textures.Retain(Handle);
}

void AssetManager::Release(TextureAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    Impl->Textures.Release(Handle);
}

AssetLoadState AssetManager::GetTextureState(TextureAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    return Impl->Textures.GetState(Handle);
}

TextureAssetPtr AssetManager::GetTexture(TextureAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    return Impl->Textures.Get(Handle);
}

u32 AssetManager::GetTextureRefCount(TextureAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    return Impl->Textures.GetRefCount(Handle);
}

MaterialLease AssetManager::LoadMaterialAsync(std::string_view LogicalOrHashKey) {
    return Adopt(Impl->RequestAsync(Impl->Materials, LogicalOrHashKey, "material", &ParseMaterialContainerFromVfs));
}

MaterialLease AssetManager::LoadMaterialSync(std::string_view LogicalOrHashKey) {
    MaterialLease Lease = LoadMaterialAsync(LogicalOrHashKey);
    if (Lease.IsValid()) {
        Impl->WaitUntilLoaded(Impl->Materials, Lease.Get());
    }
    return Lease;
}

MaterialLease AssetManager::RegisterMemoryMaterial(std::string_view LogicalKey, MaterialAssetData Data) {
    return Adopt(Impl->RegisterMemory(Impl->Materials, LogicalKey, std::move(Data)));
}

void AssetManager::Retain(MaterialAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    Impl->Materials.Retain(Handle);
}

void AssetManager::Release(MaterialAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    Impl->Materials.Release(Handle);
}

AssetLoadState AssetManager::GetMaterialState(MaterialAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    return Impl->Materials.GetState(Handle);
}

MaterialAssetPtr AssetManager::GetMaterial(MaterialAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    return Impl->Materials.Get(Handle);
}

u32 AssetManager::GetMaterialRefCount(MaterialAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    return Impl->Materials.GetRefCount(Handle);
}

SkeletonLease AssetManager::LoadSkeletonAsync(std::string_view LogicalOrHashKey) {
    return Adopt(Impl->RequestAsync(Impl->Skeletons, LogicalOrHashKey, "skeleton", &ParseSkeletonContainerFromVfs));
}

SkeletonLease AssetManager::LoadSkeletonSync(std::string_view LogicalOrHashKey) {
    SkeletonLease Lease = LoadSkeletonAsync(LogicalOrHashKey);
    if (Lease.IsValid()) {
        Impl->WaitUntilLoaded(Impl->Skeletons, Lease.Get());
    }
    return Lease;
}

SkeletonLease AssetManager::RegisterMemorySkeleton(std::string_view LogicalKey, SkeletonAssetData Data) {
    return Adopt(Impl->RegisterMemory(Impl->Skeletons, LogicalKey, std::move(Data)));
}

void AssetManager::Retain(SkeletonAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    Impl->Skeletons.Retain(Handle);
}

void AssetManager::Release(SkeletonAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    Impl->Skeletons.Release(Handle);
}

AssetLoadState AssetManager::GetSkeletonState(SkeletonAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    return Impl->Skeletons.GetState(Handle);
}

SkeletonAssetPtr AssetManager::GetSkeleton(SkeletonAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    return Impl->Skeletons.Get(Handle);
}

u32 AssetManager::GetSkeletonRefCount(SkeletonAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    return Impl->Skeletons.GetRefCount(Handle);
}

AnimationLease AssetManager::LoadAnimationAsync(std::string_view LogicalOrHashKey) {
    return Adopt(Impl->RequestAsync(Impl->Animations, LogicalOrHashKey, "animation", &ParseAnimationContainerFromVfs));
}

AnimationLease AssetManager::LoadAnimationSync(std::string_view LogicalOrHashKey) {
    AnimationLease Lease = LoadAnimationAsync(LogicalOrHashKey);
    if (Lease.IsValid()) {
        Impl->WaitUntilLoaded(Impl->Animations, Lease.Get());
    }
    return Lease;
}

AnimationLease AssetManager::RegisterMemoryAnimation(std::string_view LogicalKey, AnimationAssetData Data) {
    return Adopt(Impl->RegisterMemory(Impl->Animations, LogicalKey, std::move(Data)));
}

void AssetManager::Retain(AnimationAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    Impl->Animations.Retain(Handle);
}

void AssetManager::Release(AnimationAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    Impl->Animations.Release(Handle);
}

AssetLoadState AssetManager::GetAnimationState(AnimationAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    return Impl->Animations.GetState(Handle);
}

AnimationAssetPtr AssetManager::GetAnimationEngine(AnimationAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    return Impl->Animations.Get(Handle);
}

u32 AssetManager::GetAnimationRefCount(AnimationAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    return Impl->Animations.GetRefCount(Handle);
}

void AssetManager::WaitAllPending() {
    if (!IsInitialized() || Impl->Jobs == nullptr) {
        return;
    }

    std::vector<core::JobHandle> Snapshot;
    {
        std::scoped_lock Lock(Impl->JobsMutex);
        Snapshot = Impl->ActiveJobs;
    }
    for (const core::JobHandle& Job : Snapshot) {
        Impl->Jobs->Wait(Job);
    }

    // Drain any nested jobs enqueued during callbacks.
    while (Impl->PendingAsyncLoads.load(std::memory_order_seq_cst) > 0) {
        Impl->Jobs->WaitIdle();
    }

    std::scoped_lock Lock(Impl->JobsMutex);
    std::erase_if(Impl->ActiveJobs, [](const core::JobHandle& Item) {
        return Item.IsComplete();
    });
}

u32 AssetManager::CollectUnreferenced() {
    if (!IsInitialized()) {
        return 0;
    }

    std::scoped_lock Lock(Impl->TableMutex);
    return Impl->Meshes.CollectUnreferenced() + Impl->Textures.CollectUnreferenced() +
        Impl->Materials.CollectUnreferenced() + Impl->Skeletons.CollectUnreferenced() +
        Impl->Animations.CollectUnreferenced();
}

u32 AssetManager::GetPendingAsyncCount() const noexcept {
    return Impl ? Impl->PendingAsyncLoads.load(std::memory_order_acquire) : 0u;
}

core::Json AssetManager::Inspect() const {
    if (!Impl) {
        return core::Json{{"subsystem", "plana::asset::AssetManager"}, {"initialized", false}};
    }

    std::scoped_lock Lock(Impl->TableMutex);
    return core::Json{
        {"subsystem", "plana::asset::AssetManager"},
        {"initialized", Impl->Initialized.load(std::memory_order_acquire)},
        {"manifest_routes", Impl->LogicalToCookedPath.size()},
        {"model_prefabs", Impl->ModelPrefabs.size()},
        {"alive_meshes", Impl->Meshes.CountAlive()},
        {"alive_textures", Impl->Textures.CountAlive()},
        {"alive_materials", Impl->Materials.CountAlive()},
        {"alive_skeletons", Impl->Skeletons.CountAlive()},
        {"alive_animations", Impl->Animations.CountAlive()},
        {"pending_async_loads", Impl->PendingAsyncLoads.load(std::memory_order_relaxed)},
        {"completed_async_loads", Impl->CompletedAsyncLoads.load(std::memory_order_relaxed)},
        {"failed_loads", Impl->FailedLoads.load(std::memory_order_relaxed)},
    };
}

template <typename HandleType>
AssetLease<HandleType>::AssetLease(const AssetLease& Other)
    : ManagerToken(Other.ManagerToken)
    , Handle(Other.Handle) {
    if (Handle.IsValid()) {
        const std::shared_ptr<AssetManagerToken> Locked = ManagerToken.lock();
        if (AssetManager* Manager = Locked ? Locked->load(std::memory_order_acquire) : nullptr; Manager != nullptr) {
            Manager->Retain(Handle);
        } else {
            Handle = HandleType{};
        }
    }
}

template <typename HandleType>
AssetLease<HandleType>& AssetLease<HandleType>::operator=(const AssetLease& Other) {
    if (this != &Other) {
        AssetLease Copy(Other);
        *this = std::move(Copy);
    }
    return *this;
}

template <typename HandleType>
void AssetLease<HandleType>::Reset() noexcept {
    if (Handle.IsValid()) {
        const std::shared_ptr<AssetManagerToken> Locked = ManagerToken.lock();
        if (AssetManager* Manager = Locked ? Locked->load(std::memory_order_acquire) : nullptr; Manager != nullptr) {
            Manager->Release(Handle);
        }
        Handle = HandleType{};
    }
    ManagerToken.reset();
}

template class AssetLease<MeshAssetHandle>;
template class AssetLease<TextureAssetHandle>;
template class AssetLease<MaterialAssetHandle>;
template class AssetLease<SkeletonAssetHandle>;
template class AssetLease<AnimationAssetHandle>;

}  // namespace plana::asset
