#include "plana/asset/AssetManager.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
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
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"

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
[[nodiscard]] bool ReadCookedStringArray(
    std::span<const u8> Bytes,
    std::string_view What,
    std::vector<std::string>& Out,
    std::string& OutError
) {
    core::Json Root = core::Json::MakeObject();
    Root[What] = core::Json::Parse(std::string_view(reinterpret_cast<const char*>(Bytes.data()), Bytes.size()))
                     .value_or(core::Json());
    core::JsonObjectReader Reader(Root, "");
    Reader.Read(What, Out);
    return Reader.Finish(OutError);
}

// Cooked JSON metadata chunks are one object the cooker writes; ReadFields reads every key it holds.
template <typename ReadFunction>
[[nodiscard]] bool ReadCookedMetadata(std::span<const u8> Bytes, ReadFunction&& ReadFields, std::string& OutError) {
    const core::Json Root =
        core::Json::Parse(std::string_view(reinterpret_cast<const char*>(Bytes.data()), Bytes.size()))
            .value_or(core::Json());
    core::JsonObjectReader Reader(Root, "metadata");
    std::forward<ReadFunction>(ReadFields)(Reader);
    return Reader.Finish(OutError);
}

bool ReadContainerHeaderAndDirectory(
    const platform::VirtualFileSystem& Vfs,
    std::string_view CookedPath,
    AssetContainerHeader& OutHeader,
    std::vector<AssetChunkEntry>& OutChunks
) {
    u64 ActualFileBytes = 0;
    if (!Vfs.GetFileSize(CookedPath, ActualFileBytes) || ActualFileBytes < sizeof(AssetContainerHeader)) {
        return false;
    }

    // Step 1: Read fixed 64-byte container header via VFS::ReadRange.
    std::array<u8, sizeof(AssetContainerHeader)> HeaderBuffer{};
    usize BytesRead = 0;
    if (!Vfs.ReadRange(CookedPath, 0, HeaderBuffer.size(), HeaderBuffer, BytesRead) ||
        BytesRead != HeaderBuffer.size()) {
        return false;
    }

    AssetContainerHeader Probe{};
    std::memcpy(&Probe, HeaderBuffer.data(), sizeof(AssetContainerHeader));
    if (Probe.Magic != AssetContainerMagic || Probe.SchemaVersion != AssetSchemaVersion || Probe.ChunkCount > 4096u ||
        Probe.TotalFileBytes > ActualFileBytes) {
        return false;
    }

    // Step 2: Read exact header + chunk directory prefix via VFS::ReadRange.
    const usize PrefixSize =
        sizeof(AssetContainerHeader) + static_cast<usize>(Probe.ChunkCount) * sizeof(AssetChunkEntry);
    if (PrefixSize > ActualFileBytes) {
        return false;
    }
    std::vector<u8> PrefixBytes(PrefixSize);
    if (!Vfs.ReadRange(CookedPath, 0, PrefixSize, PrefixBytes, BytesRead) || BytesRead != PrefixSize) {
        return false;
    }

    return ParseAssetContainerDirectory(PrefixBytes, OutHeader, OutChunks) &&
        OutHeader.TotalFileBytes <= ActualFileBytes;
}

bool ReadSingleChunkRange(
    const platform::VirtualFileSystem& Vfs,
    std::string_view CookedPath,
    const AssetChunkEntry& Entry,
    std::vector<u8>& OutPayload
) {
    OutPayload.assign(static_cast<usize>(Entry.SizeBytes), 0u);
    if (Entry.SizeBytes == 0) {
        return true;
    }
    usize BytesRead = 0;
    return Vfs.ReadRange(CookedPath, Entry.OffsetBytes, static_cast<usize>(Entry.SizeBytes), OutPayload, BytesRead) &&
        BytesRead == static_cast<usize>(Entry.SizeBytes);
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
bool ParseMeshContainerFromVfs(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath,
    MeshAssetData& OutMesh
) {
    PLANA_PROFILE_SCOPE("Asset::ParseMeshContainer");
    AssetContainerHeader Header{};
    std::vector<AssetChunkEntry> Chunks;
    if (!ReadContainerHeaderAndDirectory(Vfs, CookedPath, Header, Chunks) || Header.Kind != AssetKind::Mesh) {
        return false;
    }

    const AssetChunkEntry* MeshHdrChunk = FindChunkEntry(Chunks, ChunkMeshHeader);
    const AssetChunkEntry* SubmeshChunk = FindChunkEntry(Chunks, ChunkSubmeshTable);
    const AssetChunkEntry* VertexBaseChunk = FindChunkEntry(Chunks, ChunkVertexBase);
    const AssetChunkEntry* IndexChunk = FindChunkEntry(Chunks, ChunkIndexU32);
    if (MeshHdrChunk == nullptr || SubmeshChunk == nullptr || VertexBaseChunk == nullptr || IndexChunk == nullptr) {
        return false;
    }

    std::vector<u8> HdrBytes;
    if (!ReadSingleChunkRange(Vfs, CookedPath, *MeshHdrChunk, HdrBytes) ||
        HdrBytes.size() != sizeof(MeshHeaderBinaryDescription)) {
        return false;
    }

    MeshHeaderBinaryDescription MeshHdr{};
    std::memcpy(&MeshHdr, HdrBytes.data(), sizeof(MeshHeaderBinaryDescription));

    if (SubmeshChunk->SizeBytes != static_cast<u64>(MeshHdr.SubmeshCount) * sizeof(SubmeshBinaryDescription) ||
        VertexBaseChunk->SizeBytes != static_cast<u64>(MeshHdr.TotalVertexCount) * sizeof(PbrStaticVertex) ||
        IndexChunk->SizeBytes != static_cast<u64>(MeshHdr.TotalIndexCount) * sizeof(u32)) {
        return false;
    }

    std::vector<u8> SubmeshBytes;
    std::vector<u8> VertexBytes;
    std::vector<u8> IndexBytes;
    if (!ReadSingleChunkRange(Vfs, CookedPath, *SubmeshChunk, SubmeshBytes) ||
        !ReadSingleChunkRange(Vfs, CookedPath, *VertexBaseChunk, VertexBytes) ||
        !ReadSingleChunkRange(Vfs, CookedPath, *IndexChunk, IndexBytes)) {
        return false;
    }

    OutMesh = MeshAssetData{};
    OutMesh.LogicalPath = std::string(LogicalKey);
    OutMesh.ContentHash = core::Uuid{Header.ContentHashHigh, Header.ContentHashLow};
    OutMesh.Header = MeshHdr;

    OutMesh.Submeshes.resize(MeshHdr.SubmeshCount);
    if (MeshHdr.SubmeshCount > 0) {
        std::memcpy(OutMesh.Submeshes.data(), SubmeshBytes.data(), SubmeshBytes.size());
    }

    OutMesh.Vertices.resize(MeshHdr.TotalVertexCount);
    if (MeshHdr.TotalVertexCount > 0) {
        std::memcpy(OutMesh.Vertices.data(), VertexBytes.data(), VertexBytes.size());
    }

    OutMesh.Indices.resize(MeshHdr.TotalIndexCount);
    if (MeshHdr.TotalIndexCount > 0) {
        std::memcpy(OutMesh.Indices.data(), IndexBytes.data(), IndexBytes.size());
    }

    for (f32 Component : MeshHdr.BoundingSphere) {
        if (!std::isfinite(Component)) {
            return false;
        }
    }

    for (const SubmeshBinaryDescription& Sub : OutMesh.Submeshes) {
        if (Sub.LodCount == 0 || Sub.LodCount > MaxMeshLods) {
            return false;
        }
        if (static_cast<u64>(Sub.BaseVertex) + Sub.VertexCount > MeshHdr.TotalVertexCount) {
            return false;
        }
        for (f32 Component : Sub.BoundingSphere) {
            if (!std::isfinite(Component)) {
                return false;
            }
        }
        for (u32 LodIndex = 0; LodIndex < Sub.LodCount; ++LodIndex) {
            const MeshLodSliceBinary& Slice = Sub.Lods[LodIndex];
            if ((Slice.IndexCount % 3u) != 0u ||
                static_cast<u64>(Slice.FirstIndex) + Slice.IndexCount > MeshHdr.TotalIndexCount) {
                return false;
            }
            for (u32 Offset = 0; Offset < Slice.IndexCount; ++Offset) {
                if (OutMesh.Indices[Slice.FirstIndex + Offset] >= Sub.VertexCount) {
                    return false;
                }
            }
        }
    }

    if ((MeshHdr.VertexFlags & MeshVertexFlags::HasExtraStream) != 0) {
        const AssetChunkEntry* ExtraChunk = FindChunkEntry(Chunks, ChunkVertexExtra);
        if (ExtraChunk == nullptr ||
            ExtraChunk->SizeBytes != static_cast<u64>(MeshHdr.TotalVertexCount) * sizeof(ExtraMeshVertex)) {
            return false;
        }
        std::vector<u8> ExtraBytes;
        if (!ReadSingleChunkRange(Vfs, CookedPath, *ExtraChunk, ExtraBytes)) {
            return false;
        }
        OutMesh.ExtraVertices.resize(MeshHdr.TotalVertexCount);
        if (MeshHdr.TotalVertexCount > 0) {
            std::memcpy(OutMesh.ExtraVertices.data(), ExtraBytes.data(), ExtraBytes.size());
        }
    }

    if ((MeshHdr.VertexFlags & MeshVertexFlags::HasSkinning) != 0) {
        const AssetChunkEntry* SkinChunk = FindChunkEntry(Chunks, ChunkVertexSkin);
        if (SkinChunk == nullptr ||
            SkinChunk->SizeBytes != static_cast<u64>(MeshHdr.TotalVertexCount) * sizeof(SkinnedVertexBinary)) {
            return false;
        }
        std::vector<u8> SkinBytes;
        if (!ReadSingleChunkRange(Vfs, CookedPath, *SkinChunk, SkinBytes)) {
            return false;
        }
        OutMesh.SkinVertices.resize(MeshHdr.TotalVertexCount);
        if (MeshHdr.TotalVertexCount > 0) {
            std::memcpy(OutMesh.SkinVertices.data(), SkinBytes.data(), SkinBytes.size());
            for (SkinnedVertexBinary& Sv : OutMesh.SkinVertices) {
                const u32 WeightSum = static_cast<u32>(Sv.WeightsUnorm16[0]) + static_cast<u32>(Sv.WeightsUnorm16[1]) +
                    static_cast<u32>(Sv.WeightsUnorm16[2]) + static_cast<u32>(Sv.WeightsUnorm16[3]);
                if (WeightSum == 0u) {
                    Sv.JointIndices = {0u, 0u, 0u, 0u};
                    Sv.WeightsUnorm16 = {65535u, 0u, 0u, 0u};
                }
            }
        }
    }

    if ((MeshHdr.VertexFlags & MeshVertexFlags::HasMorphTargets) != 0) {
        if (MeshHdr.MorphTargetCount == 0 || MeshHdr.MorphTargetCount > 512u) {
            return false;
        }
        const AssetChunkEntry* MorphTableChunk = FindChunkEntry(Chunks, ChunkMorphTargetTable);
        const AssetChunkEntry* MorphVertexChunk = FindChunkEntry(Chunks, ChunkVertexMorph);
        const u64 ExpectedDeltaCount =
            static_cast<u64>(MeshHdr.MorphTargetCount) * static_cast<u64>(MeshHdr.TotalVertexCount);
        if (MorphTableChunk == nullptr || MorphVertexChunk == nullptr ||
            MorphTableChunk->SizeBytes !=
                static_cast<u64>(MeshHdr.MorphTargetCount) * sizeof(MorphTargetBinaryDescription) ||
            MorphVertexChunk->SizeBytes != ExpectedDeltaCount * sizeof(MorphDeltaVertexBinary)) {
            return false;
        }

        std::vector<u8> TableBytes;
        std::vector<u8> DeltaBytes;
        if (!ReadSingleChunkRange(Vfs, CookedPath, *MorphTableChunk, TableBytes) ||
            !ReadSingleChunkRange(Vfs, CookedPath, *MorphVertexChunk, DeltaBytes)) {
            return false;
        }

        std::vector<u8> NameBytes;
        if (const AssetChunkEntry* NameChunk = FindChunkEntry(Chunks, ChunkMorphTargetNames);
            NameChunk != nullptr && NameChunk->SizeBytes > 0) {
            if (!ReadSingleChunkRange(Vfs, CookedPath, *NameChunk, NameBytes)) {
                return false;
            }
        }

        std::vector<MorphTargetBinaryDescription> RawTargets(MeshHdr.MorphTargetCount);
        std::memcpy(RawTargets.data(), TableBytes.data(), TableBytes.size());

        OutMesh.MorphTargetNames.resize(MeshHdr.MorphTargetCount);
        OutMesh.DefaultMorphWeights.resize(MeshHdr.MorphTargetCount, 0.0f);
        for (u32 TIndex = 0; TIndex < MeshHdr.MorphTargetCount; ++TIndex) {
            const MorphTargetBinaryDescription& Description = RawTargets[TIndex];
            if (!std::isfinite(Description.DefaultWeight)) {
                return false;
            }
            OutMesh.DefaultMorphWeights[TIndex] = Description.DefaultWeight;
            if (Description.NameLength > 0 &&
                static_cast<u64>(Description.NameOffset) + Description.NameLength <= NameBytes.size()) {
                OutMesh.MorphTargetNames[TIndex].assign(
                    reinterpret_cast<const char*>(NameBytes.data() + Description.NameOffset),
                    Description.NameLength
                );
            }
        }

        OutMesh.MorphDeltas.resize(static_cast<usize>(ExpectedDeltaCount));
        if (ExpectedDeltaCount > 0) {
            std::memcpy(OutMesh.MorphDeltas.data(), DeltaBytes.data(), DeltaBytes.size());
            for (const MorphDeltaVertexBinary& Delta : OutMesh.MorphDeltas) {
                for (const f32 Component : Delta.DeltaPosition) {
                    if (!std::isfinite(Component)) {
                        return false;
                    }
                }
                for (const f32 Component : Delta.DeltaNormal) {
                    if (!std::isfinite(Component)) {
                        return false;
                    }
                }
            }
        }
    }

    if (const AssetChunkEntry* MaterialRefChunk = FindChunkEntry(Chunks, ChunkMaterialRefTable);
        MaterialRefChunk != nullptr && MaterialRefChunk->SizeBytes > 0) {
        std::vector<u8> MaterialJsonBytes;
        if (ReadSingleChunkRange(Vfs, CookedPath, *MaterialRefChunk, MaterialJsonBytes)) {
            if (std::string Error;
                !ReadCookedStringArray(MaterialJsonBytes, "material_slots", OutMesh.MaterialSlotPaths, Error)) {
                PLANA_LOG_ERROR(Asset, "Mesh '{}': {}", LogicalKey, Error);
                return false;
            }
        }
    }

    return true;
}

bool ParseTextureContainerFromVfs(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath,
    TextureAssetData& OutTexture
) {
    PLANA_PROFILE_SCOPE("Asset::ParseTextureContainer");
    AssetContainerHeader Header{};
    std::vector<AssetChunkEntry> Chunks;
    if (!ReadContainerHeaderAndDirectory(Vfs, CookedPath, Header, Chunks) ||
        (Header.Kind != AssetKind::Texture && Header.Kind != AssetKind::Environment)) {
        return false;
    }

    const AssetChunkEntry* TextureHdrChunk = FindChunkEntry(Chunks, ChunkTextureHeader);
    if (TextureHdrChunk == nullptr || TextureHdrChunk->SizeBytes != sizeof(TextureHeaderBinaryDescription)) {
        return false;
    }

    std::vector<u8> HdrBytes;
    if (!ReadSingleChunkRange(Vfs, CookedPath, *TextureHdrChunk, HdrBytes)) {
        return false;
    }

    TextureHeaderBinaryDescription TextureHdr{};
    std::memcpy(&TextureHdr, HdrBytes.data(), sizeof(TextureHeaderBinaryDescription));
    const u32 BytesPerPixel = GetCookedBytesPerPixel(TextureHdr.PixelFormat);
    if (TextureHdr.Width == 0 || TextureHdr.Width > 65535u || TextureHdr.Height == 0 || TextureHdr.Height > 65535u ||
        TextureHdr.MipLevels == 0 || TextureHdr.MipLevels > 32u || TextureHdr.ArrayLayers == 0 ||
        TextureHdr.ArrayLayers > 2048u || BytesPerPixel == 0) {
        return false;
    }

    OutTexture = TextureAssetData{};
    OutTexture.LogicalPath = std::string(LogicalKey);
    OutTexture.ContentHash = core::Uuid{Header.ContentHashHigh, Header.ContentHashLow};
    OutTexture.Header = TextureHdr;

    // Stream each subresource chunk independently via ReadRange (coarse-to-fine mip friendly).
    for (const AssetChunkEntry& Entry : Chunks) {
        if (Entry.ChunkId != ChunkTextureMip) {
            continue;
        }
        const u32 MipLevel = Entry.Param0 & 0xFFFFu;
        const u32 ArrayLayer = (Entry.Param0 >> 16u) & 0xFFFFu;
        if (MipLevel >= TextureHdr.MipLevels || MipLevel >= 32u || ArrayLayer >= TextureHdr.ArrayLayers) {
            return false;
        }
        const u32 MipWidth = Entry.Param1 & 0xFFFFu;
        const u32 MipHeight = (Entry.Param1 >> 16u) & 0xFFFFu;
        const u32 ExpectedW = std::max(1u, TextureHdr.Width >> MipLevel);
        const u32 ExpectedH = std::max(1u, TextureHdr.Height >> MipLevel);
        if ((MipWidth != 0u && MipWidth != ExpectedW) || (MipHeight != 0u && MipHeight != ExpectedH)) {
            return false;
        }

        TextureMipPayload Subresource{};
        Subresource.MipLevel = MipLevel;
        Subresource.ArrayLayer = ArrayLayer;
        Subresource.Width = ExpectedW;
        Subresource.Height = ExpectedH;
        const u64 ExpectedBytes =
            static_cast<u64>(Subresource.Width) * static_cast<u64>(Subresource.Height) * BytesPerPixel;
        if (Entry.SizeBytes != ExpectedBytes) {
            return false;
        }
        if (!ReadSingleChunkRange(Vfs, CookedPath, Entry, Subresource.Pixels)) {
            return false;
        }
        OutTexture.Mips.push_back(std::move(Subresource));
    }

    return !OutTexture.Mips.empty();
}

bool ParseMaterialContainerFromVfs(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath,
    MaterialAssetData& OutMaterial
) {
    PLANA_PROFILE_SCOPE("Asset::ParseMaterialContainer");
    AssetContainerHeader Header{};
    std::vector<AssetChunkEntry> Chunks;
    if (!ReadContainerHeaderAndDirectory(Vfs, CookedPath, Header, Chunks) || Header.Kind != AssetKind::Material) {
        return false;
    }

    const AssetChunkEntry* MaterialHeaderChunk = FindChunkEntry(Chunks, ChunkMaterialHeader);
    // Older, shorter layouts are accepted (DecodeMaterialBinaryDescription); skip reading a chunk too large to be one.
    if (MaterialHeaderChunk == nullptr || MaterialHeaderChunk->SizeBytes > sizeof(MaterialBinaryDescription)) {
        return false;
    }

    std::vector<u8> HdrBytes;
    if (!ReadSingleChunkRange(Vfs, CookedPath, *MaterialHeaderChunk, HdrBytes)) {
        return false;
    }

    MaterialBinaryDescription Description{};
    if (!DecodeMaterialBinaryDescription(HdrBytes, Description)) {
        return false;
    }

    OutMaterial = MaterialAssetData{};
    OutMaterial.LogicalPath = std::string(LogicalKey);
    OutMaterial.ContentHash = core::Uuid{Header.ContentHashHigh, Header.ContentHashLow};
    OutMaterial.Description = Description;

    const auto HashToStringIfValid = [](const std::array<u64, 2>& RawHash) -> std::string {
        const core::Uuid Id{RawHash[0], RawHash[1]};
        return Id.IsValid() ? Id.ToString() : std::string{};
    };

    OutMaterial.AlbedoTexturePath = HashToStringIfValid(OutMaterial.Description.AlbedoTextureHash);
    OutMaterial.NormalTexturePath = HashToStringIfValid(OutMaterial.Description.NormalTextureHash);
    OutMaterial.OrmTexturePath = HashToStringIfValid(OutMaterial.Description.OrmTextureHash);
    OutMaterial.EmissiveTexturePath = HashToStringIfValid(OutMaterial.Description.EmissiveTextureHash);
    OutMaterial.CustomTexturePath = HashToStringIfValid(OutMaterial.Description.CustomTextureHash);
    OutMaterial.RampTexturePath = HashToStringIfValid(OutMaterial.Description.RampTextureHash);
    OutMaterial.FaceSdfTexturePath = HashToStringIfValid(OutMaterial.Description.FaceSdfTextureHash);
    OutMaterial.MatCapTexturePath = HashToStringIfValid(OutMaterial.Description.MatCapTextureHash);
    OutMaterial.DetailNormalTexturePath = HashToStringIfValid(OutMaterial.Description.DetailNormalTextureHash);

    if (const AssetChunkEntry* MetaChunk = FindChunkEntry(Chunks, ChunkJsonMetadata);
        MetaChunk != nullptr && MetaChunk->SizeBytes > 0) {
        std::vector<u8> MetaBytes;
        if (ReadSingleChunkRange(Vfs, CookedPath, *MetaChunk, MetaBytes)) {
            const auto ReadFields = [&OutMaterial](core::JsonObjectReader& Meta) {
                Meta.Read("source_name", OutMaterial.SourceName);
                Meta.Read("albedo_path", OutMaterial.AlbedoTexturePath);
                Meta.Read("normal_path", OutMaterial.NormalTexturePath);
                Meta.Read("orm_path", OutMaterial.OrmTexturePath);
                Meta.Read("emissive_path", OutMaterial.EmissiveTexturePath);
                Meta.Read("custom_path", OutMaterial.CustomTexturePath);
                Meta.Read("ramp_path", OutMaterial.RampTexturePath);
                Meta.Read("face_sdf_path", OutMaterial.FaceSdfTexturePath);
                Meta.Read("matcap_path", OutMaterial.MatCapTexturePath);
                Meta.Read("detail_normal_path", OutMaterial.DetailNormalTexturePath);
            };
            if (std::string Error; !ReadCookedMetadata(MetaBytes, ReadFields, Error)) {
                PLANA_LOG_ERROR(Asset, "Material '{}': {}", LogicalKey, Error);
                return false;
            }
        }
    }

    return true;
}

bool ParseSkeletonContainerFromVfs(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath,
    SkeletonAssetData& OutSkeleton
) {
    PLANA_PROFILE_SCOPE("Asset::ParseSkeletonContainer");
    AssetContainerHeader Header{};
    std::vector<AssetChunkEntry> Chunks;
    if (!ReadContainerHeaderAndDirectory(Vfs, CookedPath, Header, Chunks) || Header.Kind != AssetKind::Skeleton) {
        return false;
    }

    const AssetChunkEntry* HdrChunk = FindChunkEntry(Chunks, ChunkSkeletonHeader);
    const AssetChunkEntry* JointsChunk = FindChunkEntry(Chunks, ChunkSkeletonJoints);
    if (HdrChunk == nullptr || JointsChunk == nullptr ||
        HdrChunk->SizeBytes != sizeof(SkeletonHeaderBinaryDescription)) {
        return false;
    }

    std::vector<u8> HdrBytes;
    if (!ReadSingleChunkRange(Vfs, CookedPath, *HdrChunk, HdrBytes)) {
        return false;
    }
    SkeletonHeaderBinaryDescription SkeletonHdr{};
    std::memcpy(&SkeletonHdr, HdrBytes.data(), sizeof(SkeletonHeaderBinaryDescription));
    if (SkeletonHdr.JointCount == 0 || SkeletonHdr.JointCount > MaxSkeletonJoints ||
        JointsChunk->SizeBytes != static_cast<u64>(SkeletonHdr.JointCount) * sizeof(SkeletonJointBinaryDescription)) {
        return false;
    }

    std::vector<u8> JointBytes;
    if (!ReadSingleChunkRange(Vfs, CookedPath, *JointsChunk, JointBytes)) {
        return false;
    }

    std::vector<u8> NameBytes;
    if (const AssetChunkEntry* NameChunk = FindChunkEntry(Chunks, ChunkSkeletonNames);
        NameChunk != nullptr && NameChunk->SizeBytes > 0) {
        if (!ReadSingleChunkRange(Vfs, CookedPath, *NameChunk, NameBytes)) {
            return false;
        }
    }

    std::vector<SkeletonJointBinaryDescription> RawJoints(SkeletonHdr.JointCount);
    std::memcpy(RawJoints.data(), JointBytes.data(), JointBytes.size());

    OutSkeleton = SkeletonAssetData{};
    OutSkeleton.LogicalPath = std::string(LogicalKey);
    OutSkeleton.ContentHash = core::Uuid{Header.ContentHashHigh, Header.ContentHashLow};
    OutSkeleton.RootJointIndex = std::min(SkeletonHdr.RootJointIndex, SkeletonHdr.JointCount - 1u);
    OutSkeleton.Joints.resize(SkeletonHdr.JointCount);

    for (u32 Index = 0; Index < SkeletonHdr.JointCount; ++Index) {
        const SkeletonJointBinaryDescription& Source = RawJoints[Index];
        if (Source.ParentIndex < -1 || std::cmp_greater_equal(Source.ParentIndex, SkeletonHdr.JointCount) ||
            std::cmp_equal(Source.ParentIndex, Index)) {
            return false;
        }
        for (const f32 Value : Source.BindTranslation) {
            if (!std::isfinite(Value)) {
                return false;
            }
        }
        for (const f32 Value : Source.BindRotationXyzw) {
            if (!std::isfinite(Value)) {
                return false;
            }
        }
        for (const f32 Value : Source.BindScale) {
            if (!std::isfinite(Value)) {
                return false;
            }
        }
        for (const f32 Value : Source.InverseBindColumnMajor) {
            if (!std::isfinite(Value)) {
                return false;
            }
        }
        SkeletonJointDescription Destination{};
        Destination.ParentIndex = Source.ParentIndex;
        if (Source.NameLength > 0 && static_cast<u64>(Source.NameOffset) + Source.NameLength <= NameBytes.size()) {
            Destination.Name.assign(
                reinterpret_cast<const char*>(NameBytes.data() + Source.NameOffset),
                Source.NameLength
            );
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
        OutSkeleton.Joints[Index] = std::move(Destination);
    }

    if (const AssetChunkEntry* RigChunk = FindChunkEntry(Chunks, ChunkSkeletonMmdRig);
        RigChunk != nullptr && RigChunk->SizeBytes > 0) {
        std::vector<u8> RigBytes;
        if (!ReadSingleChunkRange(Vfs, CookedPath, *RigChunk, RigBytes)) {
            return false;
        }
        core::Result<MmdRigData> Rig = MmdRigFromJsonText(
            std::string_view(reinterpret_cast<const char*>(RigBytes.data()), RigBytes.size()),
            SkeletonHdr.JointCount
        );
        if (!Rig) {
            PLANA_LOG_ERROR(Asset, "Skeleton '{}': {}", LogicalKey, Rig.error().Message);
            return false;
        }
        OutSkeleton.MmdRig = std::move(Rig).value();
    }
    return true;
}

bool ParseAnimationContainerFromVfs(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath,
    AnimationAssetData& OutAnimation
) {
    PLANA_PROFILE_SCOPE("Asset::ParseAnimationContainer");
    AssetContainerHeader Header{};
    std::vector<AssetChunkEntry> Chunks;
    if (!ReadContainerHeaderAndDirectory(Vfs, CookedPath, Header, Chunks) || Header.Kind != AssetKind::Animation) {
        return false;
    }

    const AssetChunkEntry* HdrChunk = FindChunkEntry(Chunks, ChunkAnimationHeader);
    const AssetChunkEntry* ChannelChunk = FindChunkEntry(Chunks, ChunkAnimationChannels);
    const AssetChunkEntry* TimeChunk = FindChunkEntry(Chunks, ChunkAnimationTimes);
    const AssetChunkEntry* ValueChunk = FindChunkEntry(Chunks, ChunkAnimationValues);
    if (HdrChunk == nullptr || ChannelChunk == nullptr || TimeChunk == nullptr || ValueChunk == nullptr ||
        HdrChunk->SizeBytes != sizeof(AnimationHeaderBinaryDescription)) {
        return false;
    }

    std::vector<u8> HdrBytes;
    if (!ReadSingleChunkRange(Vfs, CookedPath, *HdrChunk, HdrBytes)) {
        return false;
    }
    AnimationHeaderBinaryDescription AnimationHdr{};
    std::memcpy(&AnimationHdr, HdrBytes.data(), sizeof(AnimationHeaderBinaryDescription));
    if (!std::isfinite(AnimationHdr.DurationSec) || AnimationHdr.DurationSec < 0.0f ||
        ChannelChunk->SizeBytes !=
            static_cast<u64>(AnimationHdr.ChannelCount) * sizeof(AnimationChannelBinaryDescription) ||
        TimeChunk->SizeBytes != static_cast<u64>(AnimationHdr.TotalTimeFloatCount) * sizeof(f32) ||
        ValueChunk->SizeBytes != static_cast<u64>(AnimationHdr.TotalValueFloatCount) * sizeof(f32)) {
        return false;
    }

    std::vector<u8> ChannelBytes;
    std::vector<u8> TimeBytes;
    std::vector<u8> ValueBytes;
    if (!ReadSingleChunkRange(Vfs, CookedPath, *ChannelChunk, ChannelBytes) ||
        !ReadSingleChunkRange(Vfs, CookedPath, *TimeChunk, TimeBytes) ||
        !ReadSingleChunkRange(Vfs, CookedPath, *ValueChunk, ValueBytes)) {
        return false;
    }

    OutAnimation = AnimationAssetData{};
    OutAnimation.LogicalPath = std::string(LogicalKey);
    OutAnimation.ContentHash = core::Uuid{Header.ContentHashHigh, Header.ContentHashLow};
    OutAnimation.DurationSec = AnimationHdr.DurationSec;
    OutAnimation.Channels.resize(AnimationHdr.ChannelCount);
    if (AnimationHdr.ChannelCount > 0) {
        std::memcpy(OutAnimation.Channels.data(), ChannelBytes.data(), ChannelBytes.size());
    }
    OutAnimation.KeyframeTimes.resize(AnimationHdr.TotalTimeFloatCount);
    if (AnimationHdr.TotalTimeFloatCount > 0) {
        std::memcpy(OutAnimation.KeyframeTimes.data(), TimeBytes.data(), TimeBytes.size());
    }
    OutAnimation.KeyframeValues.resize(AnimationHdr.TotalValueFloatCount);
    if (AnimationHdr.TotalValueFloatCount > 0) {
        std::memcpy(OutAnimation.KeyframeValues.data(), ValueBytes.data(), ValueBytes.size());
    }

    for (const f32 TimeValue : OutAnimation.KeyframeTimes) {
        if (!std::isfinite(TimeValue)) {
            return false;
        }
    }
    for (const f32 KeyValue : OutAnimation.KeyframeValues) {
        if (!std::isfinite(KeyValue)) {
            return false;
        }
    }

    for (const AnimationChannelBinaryDescription& Ch : OutAnimation.Channels) {
        if (static_cast<u8>(Ch.TargetProperty) > static_cast<u8>(AnimationTargetProperty::IkEnabled) ||
            static_cast<u8>(Ch.Interpolation) > static_cast<u8>(AnimationInterpolation::Linear)) {
            return false;
        }
        u32 Stride = 3u;
        switch (Ch.TargetProperty) {
            case AnimationTargetProperty::Rotation:
                Stride = 4u;
                break;
            case AnimationTargetProperty::MorphWeights:
                if (Ch.ValueArity == 0u || Ch.ValueArity > 512u) {
                    return false;
                }
                Stride = Ch.ValueArity;
                break;
            case AnimationTargetProperty::CameraOrbit:
                Stride = AnimationCameraOrbitArity;
                break;
            case AnimationTargetProperty::EntityField:
                if (Ch.ValueArity == 0u || Ch.ValueArity > AnimationEntityFieldMaxArity) {
                    return false;
                }
                Stride = Ch.ValueArity;
                break;
            case AnimationTargetProperty::IkEnabled:
                Stride = 1u;
                break;
            case AnimationTargetProperty::Translation:
            case AnimationTargetProperty::Scale:
                break;
        }
        if (static_cast<u64>(Ch.FirstTimeIndex) + Ch.SampleCount > OutAnimation.KeyframeTimes.size() ||
            static_cast<u64>(Ch.FirstValueIndex) + static_cast<u64>(Ch.SampleCount) * Stride >
                OutAnimation.KeyframeValues.size()) {
            return false;
        }
        for (u32 SampleIndex = 1u; SampleIndex < Ch.SampleCount; ++SampleIndex) {
            if (OutAnimation.KeyframeTimes[Ch.FirstTimeIndex + SampleIndex] <
                OutAnimation.KeyframeTimes[Ch.FirstTimeIndex + SampleIndex - 1u]) {
                return false;
            }
        }
    }

    if (const AssetChunkEntry* CutsChunk = FindChunkEntry(Chunks, ChunkAnimationCuts);
        CutsChunk != nullptr && CutsChunk->SizeBytes > 0) {
        std::vector<u8> CutBytes;
        if (CutsChunk->SizeBytes % sizeof(f32) != 0u || !ReadSingleChunkRange(Vfs, CookedPath, *CutsChunk, CutBytes)) {
            return false;
        }
        OutAnimation.CutTimes.resize(CutBytes.size() / sizeof(f32));
        std::memcpy(OutAnimation.CutTimes.data(), CutBytes.data(), CutBytes.size());
        for (usize Index = 0; Index < OutAnimation.CutTimes.size(); ++Index) {
            if (!std::isfinite(OutAnimation.CutTimes[Index]) ||
                (Index > 0u && OutAnimation.CutTimes[Index] < OutAnimation.CutTimes[Index - 1u])) {
                return false;
            }
        }
    }

    if (const AssetChunkEntry* NamesChunk = FindChunkEntry(Chunks, ChunkAnimationJointNames);
        NamesChunk != nullptr && NamesChunk->SizeBytes > 0) {
        std::vector<u8> NameBytes;
        if (ReadSingleChunkRange(Vfs, CookedPath, *NamesChunk, NameBytes)) {
            if (std::string Error;
                !ReadCookedStringArray(NameBytes, "channel_targets", OutAnimation.ChannelTargetNames, Error)) {
                PLANA_LOG_ERROR(Asset, "Animation '{}': {}", LogicalKey, Error);
                return false;
            }
        }
    }

    if (const AssetChunkEntry* MetaChunk = FindChunkEntry(Chunks, ChunkJsonMetadata);
        MetaChunk != nullptr && MetaChunk->SizeBytes > 0) {
        std::vector<u8> MetaBytes;
        if (ReadSingleChunkRange(Vfs, CookedPath, *MetaChunk, MetaBytes)) {
            f32 HipsHeight = 0.0f;
            const auto ReadFields = [&OutAnimation, &HipsHeight](core::JsonObjectReader& Meta) {
                Meta.Read("clip_name", OutAnimation.ClipName);
                Meta.Read("source_avatar", OutAnimation.SourceAvatarPath);
                Meta.Read("source_hips_height_m", HipsHeight);
            };
            if (std::string Error; !ReadCookedMetadata(MetaBytes, ReadFields, Error)) {
                PLANA_LOG_ERROR(Asset, "Animation '{}': {}", LogicalKey, Error);
                return false;
            }
            if (HipsHeight > 0.0f) {
                OutAnimation.SourceHipsHeightM = HipsHeight;
            }
        }
    }
    return true;
}

// `assets`: asset key -> cooked path, written as the path itself (avatars) or as the cooker's entry object.
void ReadManifestAssets(core::JsonObjectReader& Assets, std::unordered_map<std::string, std::string>& OutRoutes) {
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
            OutRoutes[std::move(AssetKey)] = std::move(CookedPath);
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
            auto Parsed = std::make_shared<DataType>();
            const bool Ok = Parse(*VfsPtr, JobContext->Key, JobContext->CookedPath, *Parsed);
            const core::Uuid ContentHash = Parsed->ContentHash;

            {
                std::scoped_lock Lock(TableMutex);
                Table.CompleteLoad(JobContext->Handle, Ok ? std::move(Parsed) : nullptr, ContentHash);
            }

            if (Ok) {
                CompletedAsyncLoads.fetch_add(1, std::memory_order_relaxed);
            } else {
                FailedLoads.fetch_add(1, std::memory_order_relaxed);
                PLANA_LOG_WARN(
                    Asset,
                    "Failed to load {} '{}' (cooked='{}')",
                    KindName,
                    JobContext->Key,
                    JobContext->CookedPath
                );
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
    try {
        Shutdown();
    } catch (...) {
        std::fputs("[ERROR][AssetManager] Exception during destructor Shutdown\n", stderr);
    }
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
        (void)ReloadManifest(ManifestLogicalPath);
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

bool AssetManager::ReloadManifest(std::string_view ManifestLogicalPath) {
    if (!IsInitialized() || ManifestLogicalPath.empty()) {
        return false;
    }

    std::string RawText;
    if (!Impl->Vfs->ReadText(ManifestLogicalPath, RawText)) {
        return false;
    }

    const core::Json Root = core::Json::Parse(RawText).value_or(core::Json());
    core::JsonObjectReader Reader(Root, "asset manifest");
    u32 SchemaVersion = 0;
    Reader.Read("schema_version", SchemaVersion);
    if (!Reader.HasError() && SchemaVersion != AssetManifestSchemaVersion) {
        PLANA_LOG_ERROR(
            Asset,
            "Asset manifest '{}' is schema_version {} (expected {}); build again to recook the assets",
            ManifestLogicalPath,
            SchemaVersion,
            AssetManifestSchemaVersion
        );
        return false;
    }

    std::unordered_map<std::string, std::string> NewRoutes;
    std::unordered_map<std::string, CookedModelEntry> NewModels;
    Reader.ReadObject("assets", [&NewRoutes](core::JsonObjectReader& Assets) {
        ReadManifestAssets(Assets, NewRoutes);
    });
    Reader.ReadObject("models", [&NewModels](core::JsonObjectReader& Models) {
        ReadManifestModels(Models, NewModels);
    });
    if (std::string Error; !Reader.Finish(Error)) {
        PLANA_LOG_ERROR(Asset, "Malformed asset manifest '{}': {}", ManifestLogicalPath, Error);
        return false;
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

    return true;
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
        try {
            const std::shared_ptr<AssetManagerToken> Locked = ManagerToken.lock();
            if (AssetManager* Manager = Locked ? Locked->load(std::memory_order_acquire) : nullptr;
                Manager != nullptr) {
                Manager->Release(Handle);
            }
        } catch (...) {
            std::fputs("[ERROR][AssetManager] Exception releasing AssetLease\n", stderr);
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
