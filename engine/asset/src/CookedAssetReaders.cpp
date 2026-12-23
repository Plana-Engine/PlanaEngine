#include "CookedAssetReaders.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/asset/MmdRig.h"
#include "plana/core/ByteIo.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Profiler.h"

namespace plana::asset {

namespace {

[[nodiscard]] core::Result<void> ReadCookedStringArray(
    std::span<const u8> Bytes,
    std::string_view What,
    std::vector<std::string>& Out
) {
    core::Result<core::Json> List = core::Json::Parse(core::AsText(Bytes));
    if (!List) {
        return core::Fail(std::move(List).error().WithContext(What));
    }
    core::Json Root = core::Json::MakeObject();
    Root[What] = *std::move(List);
    core::JsonObjectReader Reader(Root, "");
    Reader.Read(What, Out);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return {};
}

template <typename ReadFunction>
[[nodiscard]] core::Result<void> ReadCookedMetadata(std::span<const u8> Bytes, ReadFunction&& ReadFields) {
    const core::Result<core::Json> Root = core::Json::Parse(core::AsText(Bytes));
    if (!Root) {
        return core::Fail(Root.error().WithContext("metadata"));
    }
    core::JsonObjectReader Reader(*Root, "metadata");
    std::forward<ReadFunction>(ReadFields)(Reader);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return {};
}

core::Unexpected Malformed(std::string Message) {
    return core::Fail(core::ErrorCode::InvalidData, std::move(Message));
}

template <typename RangeType>
bool AllFinite(const RangeType& Values) {
    return std::ranges::all_of(Values, [](f32 Value) {
        return std::isfinite(Value);
    });
}

struct LoadedAssetContainer {
    std::vector<u8> Bytes;
    AssetContainerDirectory Directory;

    [[nodiscard]] core::Uuid ContentHash() const noexcept {
        return core::Uuid{Directory.Header.ContentHashHigh, Directory.Header.ContentHashLow};
    }
};

core::Result<LoadedAssetContainer> ReadContainer(
    const platform::VirtualFileSystem& Vfs,
    std::string_view CookedPath,
    std::initializer_list<AssetKind> ReadKinds
) {
    core::Result<std::vector<u8>> FileBytes = Vfs.ReadBytes(CookedPath);
    if (!FileBytes) {
        if (FileBytes.error().Code == core::ErrorCode::NotFound) {
            return core::Fail(core::ErrorCode::NotFound, "no such cooked file");
        }
        return core::Fail(FileBytes.error());
    }

    core::Result<AssetContainerDirectory> Directory = ParseAssetContainerDirectory(*FileBytes);
    if (!Directory) {
        return core::Fail(Directory.error());
    }
    const AssetContainerHeader& Header = Directory->Header;
    if (Header.TotalFileBytes > FileBytes->size()) {
        return Malformed(
            std::format("the header claims {} bytes, the file has {}", Header.TotalFileBytes, FileBytes->size())
        );
    }
    if (std::ranges::find(ReadKinds, Header.Kind) == ReadKinds.end()) {
        return Malformed(std::format("a '{}' container", core::EnumName(Header.Kind)));
    }
    return LoadedAssetContainer{
        .Bytes = std::move(*FileBytes),
        .Directory = std::move(*Directory),
    };
}

class ContainerChunkReader final {
public:
    explicit ContainerChunkReader(const LoadedAssetContainer& InContainer) noexcept
        : ContainerBytes(InContainer.Bytes)
        , Chunks(InContainer.Directory.Chunks) {}

    template <typename PodType>
    [[nodiscard]] PodType Header(u32 ChunkId) {
        const std::span<const u8> Bytes = RequiredBytes(ChunkId);
        const std::optional<PodType> Pod = core::ReadPod<PodType>(Bytes);
        if (!Pod) {
            Refuse(std::format("chunk '{}' is shorter than its header", FourCCText(ChunkId)));
            return PodType{};
        }
        return *Pod;
    }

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

    template <typename ElementType>
    [[nodiscard]] std::vector<ElementType> OptionalArray(u32 ChunkId) {
        return Entries<ElementType>(OptionalBytes(ChunkId));
    }

    [[nodiscard]] std::span<const u8> RequiredBytes(u32 ChunkId) {
        const AssetChunkEntry* Entry = Require(ChunkId);
        return Entry == nullptr ? std::span<const u8>{} : Payload(*Entry);
    }

    [[nodiscard]] std::span<const u8> OptionalBytes(u32 ChunkId) const noexcept {
        if (Failure) {
            return {};
        }
        const AssetChunkEntry* Entry = FindChunkEntry(Chunks, ChunkId);
        return Entry == nullptr ? std::span<const u8>{} : Payload(*Entry);
    }

    [[nodiscard]] std::span<const u8> Payload(const AssetChunkEntry& Entry) const noexcept {
        if (Failure || Entry.SizeBytes == 0u) {
            return {};
        }
        if (Entry.OffsetBytes > ContainerBytes.size() || Entry.SizeBytes > ContainerBytes.size() - Entry.OffsetBytes) {
            return {};
        }
        return ContainerBytes.subspan(static_cast<usize>(Entry.OffsetBytes), static_cast<usize>(Entry.SizeBytes));
    }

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

    std::span<const u8> ContainerBytes;
    std::span<const AssetChunkEntry> Chunks;
    std::optional<core::Error> Failure;
};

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

core::Result<void> ReadMorphTargets(ContainerChunkReader& Reader, MeshAssetData& Mesh) {
    const MeshHeaderBinaryDescription& MeshHdr = Mesh.Header;
    Reader.Check(MeshHdr.MorphTargetCount > 0 && MeshHdr.MorphTargetCount <= 512u, "morph target count is not 1..512");
    const std::vector<MorphTargetBinaryDescription> RawTargets =
        Reader.Array<MorphTargetBinaryDescription>(ChunkMorphTargetTable, MeshHdr.MorphTargetCount);
    Mesh.MorphDeltas = Reader.Array<MorphDeltaVertexBinary>(
        ChunkVertexMorph,
        static_cast<u64>(MeshHdr.MorphTargetCount) * static_cast<u64>(MeshHdr.TotalVertexCount)
    );
    const std::span<const u8> NameBytes = Reader.OptionalBytes(ChunkMorphTargetNames);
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
                core::AsText(NameBytes.subspan(Description.NameOffset, Description.NameLength));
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

core::Result<SkeletonJointDescription> ReadSkeletonJoint(
    const SkeletonJointBinaryDescription& Source,
    u32 Index,
    std::span<const u8> NameBytes
) {
    if (Source.ParentIndex < -1 || std::cmp_greater_equal(Source.ParentIndex, Index)) {
        return Malformed(
            std::format("joint {} has parent {}, but a parent comes before its children", Index, Source.ParentIndex)
        );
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

}  // namespace

core::Result<MeshAssetData> ReadCookedMesh(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath
) {
    PLANA_PROFILE_SCOPE("Asset::ReadCookedMesh");
    const core::Result<LoadedAssetContainer> Container = ReadContainer(Vfs, CookedPath, {AssetKind::Mesh});
    if (!Container) {
        return core::Fail(Container.error());
    }

    MeshAssetData Mesh{};
    Mesh.LogicalPath = std::string(LogicalKey);
    Mesh.ContentHash = Container->ContentHash();
    ContainerChunkReader Reader(*Container);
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
    if (!Reader.OptionalBytes(ChunkMeshEmission).empty()) {
        Mesh.Emission = Reader.Header<MeshEmissionBinary>(ChunkMeshEmission);
    }
    const std::span<const u8> MaterialJsonBytes = Reader.OptionalBytes(ChunkMaterialRefTable);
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

core::Result<TextureAssetData> ReadCookedTexture(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath
) {
    PLANA_PROFILE_SCOPE("Asset::ReadCookedTexture");
    const core::Result<LoadedAssetContainer> Container =
        ReadContainer(Vfs, CookedPath, {AssetKind::Texture, AssetKind::Environment});
    if (!Container) {
        return core::Fail(Container.error());
    }

    ContainerChunkReader Reader(*Container);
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
    Texture.ContentHash = Container->ContentHash();
    Texture.Header = TextureHdr;

    for (const AssetChunkEntry& Entry : Container->Directory.Chunks) {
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

        const std::span<const u8> MipBytes = Reader.Payload(Entry);
        TextureMipPayload Subresource{};
        Subresource.MipLevel = MipLevel;
        Subresource.ArrayLayer = ArrayLayer;
        Subresource.Width = ExpectedW;
        Subresource.Height = ExpectedH;
        Subresource.Pixels.assign(MipBytes.begin(), MipBytes.end());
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

core::Result<MaterialAssetData> ReadCookedMaterial(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath
) {
    PLANA_PROFILE_SCOPE("Asset::ReadCookedMaterial");
    const core::Result<LoadedAssetContainer> Container = ReadContainer(Vfs, CookedPath, {AssetKind::Material});
    if (!Container) {
        return core::Fail(Container.error());
    }

    ContainerChunkReader Reader(*Container);
    const std::span<const u8> HdrBytes = Reader.RequiredBytes(ChunkMaterialHeader);
    const std::span<const u8> MetaBytes = Reader.OptionalBytes(ChunkJsonMetadata);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(Read.error());
    }

    MaterialAssetData Material{};
    if (!DecodeMaterialBinaryDescription(HdrBytes, Material.Description)) {
        return Malformed(std::format("a material header of {} bytes", HdrBytes.size()));
    }
    Material.LogicalPath = std::string(LogicalKey);
    Material.ContentHash = Container->ContentHash();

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
    Material.ToonControlTexturePath = HashToStringIfValid(Material.Description.ToonControlTextureHash);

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
            Meta.Read("toon_control_path", Material.ToonControlTexturePath);
            Meta.Read("custom_shader_path", Material.CustomShaderPath);
        };
        if (core::Result<void> Read = ReadCookedMetadata(MetaBytes, ReadFields); !Read) {
            return core::Fail(Read.error());
        }
    }
    return Material;
}

core::Result<SkeletonAssetData> ReadCookedSkeleton(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath
) {
    PLANA_PROFILE_SCOPE("Asset::ReadCookedSkeleton");
    const core::Result<LoadedAssetContainer> Container = ReadContainer(Vfs, CookedPath, {AssetKind::Skeleton});
    if (!Container) {
        return core::Fail(Container.error());
    }

    ContainerChunkReader Reader(*Container);
    const auto SkeletonHdr = Reader.Header<SkeletonHeaderBinaryDescription>(ChunkSkeletonHeader);
    Reader.Check(
        SkeletonHdr.JointCount > 0 && SkeletonHdr.JointCount <= MaxSkeletonJoints,
        "the joint count is out of range"
    );
    const std::vector<SkeletonJointBinaryDescription> RawJoints =
        Reader.Array<SkeletonJointBinaryDescription>(ChunkSkeletonJoints, SkeletonHdr.JointCount);
    const std::span<const u8> NameBytes = Reader.OptionalBytes(ChunkSkeletonNames);
    const std::span<const u8> RigBytes = Reader.OptionalBytes(ChunkSkeletonMmdRig);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(Read.error());
    }

    SkeletonAssetData Skeleton{};
    Skeleton.LogicalPath = std::string(LogicalKey);
    Skeleton.ContentHash = Container->ContentHash();
    Skeleton.RootJointIndex = std::min(SkeletonHdr.RootJointIndex, SkeletonHdr.JointCount - 1u);
    Skeleton.Joints.reserve(SkeletonHdr.JointCount);
    for (u32 Index = 0; Index < SkeletonHdr.JointCount; ++Index) {
        core::Result<SkeletonJointDescription> Joint = ReadSkeletonJoint(RawJoints[Index], Index, NameBytes);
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

core::Result<AnimationAssetData> ReadCookedAnimation(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath
) {
    PLANA_PROFILE_SCOPE("Asset::ReadCookedAnimation");
    const core::Result<LoadedAssetContainer> Container = ReadContainer(Vfs, CookedPath, {AssetKind::Animation});
    if (!Container) {
        return core::Fail(Container.error());
    }

    AnimationAssetData Animation{};
    Animation.LogicalPath = std::string(LogicalKey);
    Animation.ContentHash = Container->ContentHash();
    ContainerChunkReader Reader(*Container);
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
    const std::span<const u8> NameBytes = Reader.OptionalBytes(ChunkAnimationJointNames);
    const std::span<const u8> MetaBytes = Reader.OptionalBytes(ChunkJsonMetadata);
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

}  // namespace plana::asset
