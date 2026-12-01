#include "plana/asset/AssetManager.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <nlohmann/json.hpp>
#include <thread>
#include <unordered_map>
#include <utility>

#include "plana/core/Log.h"
#include "plana/core/Profiler.h"

namespace plana::asset {

namespace {

std::string NormalizeAssetKey(std::string_view Key) {
    std::string Clean(Key);
    std::ranges::replace(Clean, '\\', '/');
    while (!Clean.empty() && Clean.front() == '/') {
        Clean.erase(Clean.begin());
    }
    return Clean;
}

std::string JsonStringOr(const nlohmann::json& Obj, std::string_view Key, std::string_view DefaultVal = {}) {
    if (Obj.is_object()) {
        if (const auto It = Obj.find(Key); It != Obj.end() && It->is_string()) {
            return It->get<std::string>();
        }
    }
    return std::string(DefaultVal);
}

f32 JsonFloatOr(const nlohmann::json& Obj, std::string_view Key, f32 DefaultVal) {
    if (Obj.is_object()) {
        if (const auto It = Obj.find(Key); It != Obj.end() && It->is_number()) {
            const auto Val = static_cast<f32>(It->get<f64>());
            return std::isfinite(Val) ? Val : DefaultVal;
        }
    }
    return DefaultVal;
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

    // Stage 1: Read fixed 64-byte container header via VFS::ReadRange.
    std::array<u8, sizeof(AssetContainerHeader)> HeaderBuf{};
    usize BytesRead = 0;
    if (!Vfs.ReadRange(CookedPath, 0, HeaderBuf.size(), HeaderBuf, BytesRead) || BytesRead != HeaderBuf.size()) {
        return false;
    }

    AssetContainerHeader Probe{};
    std::memcpy(&Probe, HeaderBuf.data(), sizeof(AssetContainerHeader));
    if (Probe.Magic != AssetContainerMagic || Probe.SchemaVersion != AssetSchemaVersion || Probe.ChunkCount > 4096u ||
        Probe.TotalFileBytes > ActualFileBytes) {
        return false;
    }

    // Stage 2: Read exact header + chunk directory prefix via VFS::ReadRange.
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
    const AssetChunkEntry* VtxBaseChunk = FindChunkEntry(Chunks, ChunkVertexBase);
    const AssetChunkEntry* IndexChunk = FindChunkEntry(Chunks, ChunkIndexU32);
    if (MeshHdrChunk == nullptr || SubmeshChunk == nullptr || VtxBaseChunk == nullptr || IndexChunk == nullptr) {
        return false;
    }

    std::vector<u8> HdrBytes;
    if (!ReadSingleChunkRange(Vfs, CookedPath, *MeshHdrChunk, HdrBytes) ||
        HdrBytes.size() != sizeof(MeshHeaderBinaryDesc)) {
        return false;
    }

    MeshHeaderBinaryDesc MeshHdr{};
    std::memcpy(&MeshHdr, HdrBytes.data(), sizeof(MeshHeaderBinaryDesc));

    if (SubmeshChunk->SizeBytes != static_cast<u64>(MeshHdr.SubmeshCount) * sizeof(SubmeshBinaryDesc) ||
        VtxBaseChunk->SizeBytes != static_cast<u64>(MeshHdr.TotalVertexCount) * sizeof(PbrStaticVertex) ||
        IndexChunk->SizeBytes != static_cast<u64>(MeshHdr.TotalIndexCount) * sizeof(u32)) {
        return false;
    }

    std::vector<u8> SubmeshBytes;
    std::vector<u8> VtxBytes;
    std::vector<u8> IdxBytes;
    if (!ReadSingleChunkRange(Vfs, CookedPath, *SubmeshChunk, SubmeshBytes) ||
        !ReadSingleChunkRange(Vfs, CookedPath, *VtxBaseChunk, VtxBytes) ||
        !ReadSingleChunkRange(Vfs, CookedPath, *IndexChunk, IdxBytes)) {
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
        std::memcpy(OutMesh.Vertices.data(), VtxBytes.data(), VtxBytes.size());
    }

    OutMesh.Indices.resize(MeshHdr.TotalIndexCount);
    if (MeshHdr.TotalIndexCount > 0) {
        std::memcpy(OutMesh.Indices.data(), IdxBytes.data(), IdxBytes.size());
    }

    for (f32 Comp : MeshHdr.BoundingSphere) {
        if (!std::isfinite(Comp)) {
            return false;
        }
    }

    for (const SubmeshBinaryDesc& Sub : OutMesh.Submeshes) {
        if (Sub.LodCount == 0 || Sub.LodCount > MaxMeshLods) {
            return false;
        }
        if (static_cast<u64>(Sub.BaseVertex) + Sub.VertexCount > MeshHdr.TotalVertexCount) {
            return false;
        }
        for (f32 Comp : Sub.BoundingSphere) {
            if (!std::isfinite(Comp)) {
                return false;
            }
        }
        for (u32 LodIdx = 0; LodIdx < Sub.LodCount; ++LodIdx) {
            const MeshLodSliceBinary& Slice = Sub.Lods[LodIdx];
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
        const AssetChunkEntry* MorphTblChunk = FindChunkEntry(Chunks, ChunkMorphTargetTable);
        const AssetChunkEntry* MorphVtxChunk = FindChunkEntry(Chunks, ChunkVertexMorph);
        const u64 ExpectedDeltaCount =
            static_cast<u64>(MeshHdr.MorphTargetCount) * static_cast<u64>(MeshHdr.TotalVertexCount);
        if (MorphTblChunk == nullptr || MorphVtxChunk == nullptr ||
            MorphTblChunk->SizeBytes != static_cast<u64>(MeshHdr.MorphTargetCount) * sizeof(MorphTargetBinaryDesc) ||
            MorphVtxChunk->SizeBytes != ExpectedDeltaCount * sizeof(MorphDeltaVertexBinary)) {
            return false;
        }

        std::vector<u8> TblBytes;
        std::vector<u8> DeltaBytes;
        if (!ReadSingleChunkRange(Vfs, CookedPath, *MorphTblChunk, TblBytes) ||
            !ReadSingleChunkRange(Vfs, CookedPath, *MorphVtxChunk, DeltaBytes)) {
            return false;
        }

        std::vector<u8> NameBytes;
        if (const AssetChunkEntry* NameChunk = FindChunkEntry(Chunks, ChunkMorphTargetNames);
            NameChunk != nullptr && NameChunk->SizeBytes > 0) {
            if (!ReadSingleChunkRange(Vfs, CookedPath, *NameChunk, NameBytes)) {
                return false;
            }
        }

        std::vector<MorphTargetBinaryDesc> RawTargets(MeshHdr.MorphTargetCount);
        std::memcpy(RawTargets.data(), TblBytes.data(), TblBytes.size());

        OutMesh.MorphTargetNames.resize(MeshHdr.MorphTargetCount);
        OutMesh.DefaultMorphWeights.resize(MeshHdr.MorphTargetCount, 0.0f);
        for (u32 TIdx = 0; TIdx < MeshHdr.MorphTargetCount; ++TIdx) {
            const MorphTargetBinaryDesc& Desc = RawTargets[TIdx];
            if (!std::isfinite(Desc.DefaultWeight)) {
                return false;
            }
            OutMesh.DefaultMorphWeights[TIdx] = Desc.DefaultWeight;
            if (Desc.NameLength > 0 && static_cast<u64>(Desc.NameOffset) + Desc.NameLength <= NameBytes.size()) {
                OutMesh.MorphTargetNames[TIdx].assign(
                    reinterpret_cast<const char*>(NameBytes.data() + Desc.NameOffset),
                    Desc.NameLength
                );
            }
        }

        OutMesh.MorphDeltas.resize(static_cast<usize>(ExpectedDeltaCount));
        if (ExpectedDeltaCount > 0) {
            std::memcpy(OutMesh.MorphDeltas.data(), DeltaBytes.data(), DeltaBytes.size());
            for (const MorphDeltaVertexBinary& Delta : OutMesh.MorphDeltas) {
                for (const f32 Comp : Delta.DeltaPosition) {
                    if (!std::isfinite(Comp)) {
                        return false;
                    }
                }
                for (const f32 Comp : Delta.DeltaNormal) {
                    if (!std::isfinite(Comp)) {
                        return false;
                    }
                }
            }
        }
    }

    if (const AssetChunkEntry* MatRefChunk = FindChunkEntry(Chunks, ChunkMaterialRefTable);
        MatRefChunk != nullptr && MatRefChunk->SizeBytes > 0) {
        std::vector<u8> MatJsonBytes;
        if (ReadSingleChunkRange(Vfs, CookedPath, *MatRefChunk, MatJsonBytes)) {
            const std::string JsonText(reinterpret_cast<const char*>(MatJsonBytes.data()), MatJsonBytes.size());
            const nlohmann::json Parsed = nlohmann::json::parse(JsonText, nullptr, false);
            if (Parsed.is_array()) {
                for (const auto& Item : Parsed) {
                    if (Item.is_string()) {
                        OutMesh.MaterialSlotPaths.push_back(Item.get<std::string>());
                    }
                }
            }
        }
    }

    return true;
}

bool ParseTextureContainerFromVfs(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath,
    TextureAssetData& OutTex
) {
    PLANA_PROFILE_SCOPE("Asset::ParseTextureContainer");
    AssetContainerHeader Header{};
    std::vector<AssetChunkEntry> Chunks;
    if (!ReadContainerHeaderAndDirectory(Vfs, CookedPath, Header, Chunks) ||
        (Header.Kind != AssetKind::Texture && Header.Kind != AssetKind::Environment)) {
        return false;
    }

    const AssetChunkEntry* TexHdrChunk = FindChunkEntry(Chunks, ChunkTextureHeader);
    if (TexHdrChunk == nullptr || TexHdrChunk->SizeBytes != sizeof(TextureHeaderBinaryDesc)) {
        return false;
    }

    std::vector<u8> HdrBytes;
    if (!ReadSingleChunkRange(Vfs, CookedPath, *TexHdrChunk, HdrBytes)) {
        return false;
    }

    TextureHeaderBinaryDesc TexHdr{};
    std::memcpy(&TexHdr, HdrBytes.data(), sizeof(TextureHeaderBinaryDesc));
    const u32 BytesPerPixel = GetCookedBytesPerPixel(TexHdr.PixelFormat);
    if (TexHdr.Width == 0 || TexHdr.Width > 65535u || TexHdr.Height == 0 || TexHdr.Height > 65535u ||
        TexHdr.MipLevels == 0 || TexHdr.MipLevels > 32u || TexHdr.ArrayLayers == 0 || TexHdr.ArrayLayers > 2048u ||
        BytesPerPixel == 0) {
        return false;
    }

    OutTex = TextureAssetData{};
    OutTex.LogicalPath = std::string(LogicalKey);
    OutTex.ContentHash = core::Uuid{Header.ContentHashHigh, Header.ContentHashLow};
    OutTex.Header = TexHdr;

    // Stream each subresource chunk independently via ReadRange (coarse-to-fine mip friendly).
    for (const AssetChunkEntry& Entry : Chunks) {
        if (Entry.ChunkId != ChunkTextureMip) {
            continue;
        }
        const u32 MipLevel = Entry.Param0 & 0xFFFFu;
        const u32 ArrayLayer = (Entry.Param0 >> 16u) & 0xFFFFu;
        if (MipLevel >= TexHdr.MipLevels || MipLevel >= 32u || ArrayLayer >= TexHdr.ArrayLayers) {
            return false;
        }
        const u32 MipWidth = Entry.Param1 & 0xFFFFu;
        const u32 MipHeight = (Entry.Param1 >> 16u) & 0xFFFFu;
        const u32 ExpectedW = std::max(1u, TexHdr.Width >> MipLevel);
        const u32 ExpectedH = std::max(1u, TexHdr.Height >> MipLevel);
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
        OutTex.Mips.push_back(std::move(Subresource));
    }

    return !OutTex.Mips.empty();
}

bool ParseMaterialContainerFromVfs(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath,
    MaterialAssetData& OutMat
) {
    PLANA_PROFILE_SCOPE("Asset::ParseMaterialContainer");
    AssetContainerHeader Header{};
    std::vector<AssetChunkEntry> Chunks;
    if (!ReadContainerHeaderAndDirectory(Vfs, CookedPath, Header, Chunks) || Header.Kind != AssetKind::Material) {
        return false;
    }

    const AssetChunkEntry* MatHdrChunk = FindChunkEntry(Chunks, ChunkMaterialHeader);
    if (MatHdrChunk == nullptr || MatHdrChunk->SizeBytes != sizeof(MaterialBinaryDesc)) {
        return false;
    }

    std::vector<u8> HdrBytes;
    if (!ReadSingleChunkRange(Vfs, CookedPath, *MatHdrChunk, HdrBytes)) {
        return false;
    }

    OutMat = MaterialAssetData{};
    OutMat.LogicalPath = std::string(LogicalKey);
    OutMat.ContentHash = core::Uuid{Header.ContentHashHigh, Header.ContentHashLow};
    std::memcpy(&OutMat.Desc, HdrBytes.data(), sizeof(MaterialBinaryDesc));

    const auto HashToStringIfValid = [](const std::array<u64, 2>& RawHash) -> std::string {
        const core::Uuid Id{RawHash[0], RawHash[1]};
        return Id.IsValid() ? Id.ToString() : std::string{};
    };

    OutMat.AlbedoTexturePath = HashToStringIfValid(OutMat.Desc.AlbedoTextureHash);
    OutMat.NormalTexturePath = HashToStringIfValid(OutMat.Desc.NormalTextureHash);
    OutMat.OrmTexturePath = HashToStringIfValid(OutMat.Desc.OrmTextureHash);
    OutMat.EmissiveTexturePath = HashToStringIfValid(OutMat.Desc.EmissiveTextureHash);
    OutMat.CustomTexturePath = HashToStringIfValid(OutMat.Desc.CustomTextureHash);
    OutMat.RampTexturePath = HashToStringIfValid(OutMat.Desc.RampTextureHash);
    OutMat.FaceSdfTexturePath = HashToStringIfValid(OutMat.Desc.FaceSdfTextureHash);
    OutMat.MatCapTexturePath = HashToStringIfValid(OutMat.Desc.MatCapTextureHash);

    if (const AssetChunkEntry* MetaChunk = FindChunkEntry(Chunks, ChunkJsonMetadata);
        MetaChunk != nullptr && MetaChunk->SizeBytes > 0) {
        std::vector<u8> MetaBytes;
        if (ReadSingleChunkRange(Vfs, CookedPath, *MetaChunk, MetaBytes)) {
            const std::string MetaText(reinterpret_cast<const char*>(MetaBytes.data()), MetaBytes.size());
            const nlohmann::json MetaJson = nlohmann::json::parse(MetaText, nullptr, false);
            if (MetaJson.is_object()) {
                OutMat.AlbedoTexturePath = JsonStringOr(MetaJson, "albedo_path", OutMat.AlbedoTexturePath);
                OutMat.NormalTexturePath = JsonStringOr(MetaJson, "normal_path", OutMat.NormalTexturePath);
                OutMat.OrmTexturePath = JsonStringOr(MetaJson, "orm_path", OutMat.OrmTexturePath);
                OutMat.EmissiveTexturePath = JsonStringOr(MetaJson, "emissive_path", OutMat.EmissiveTexturePath);
                OutMat.CustomTexturePath = JsonStringOr(MetaJson, "custom_path", OutMat.CustomTexturePath);
                OutMat.RampTexturePath = JsonStringOr(MetaJson, "ramp_path", OutMat.RampTexturePath);
                OutMat.FaceSdfTexturePath = JsonStringOr(MetaJson, "face_sdf_path", OutMat.FaceSdfTexturePath);
                OutMat.MatCapTexturePath = JsonStringOr(MetaJson, "matcap_path", OutMat.MatCapTexturePath);
            }
        }
    }

    return true;
}

bool ParseSkeletonContainerFromVfs(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath,
    SkeletonAssetData& OutSkel
) {
    PLANA_PROFILE_SCOPE("Asset::ParseSkeletonContainer");
    AssetContainerHeader Header{};
    std::vector<AssetChunkEntry> Chunks;
    if (!ReadContainerHeaderAndDirectory(Vfs, CookedPath, Header, Chunks) || Header.Kind != AssetKind::Skeleton) {
        return false;
    }

    const AssetChunkEntry* HdrChunk = FindChunkEntry(Chunks, ChunkSkeletonHeader);
    const AssetChunkEntry* JointsChunk = FindChunkEntry(Chunks, ChunkSkeletonJoints);
    if (HdrChunk == nullptr || JointsChunk == nullptr || HdrChunk->SizeBytes != sizeof(SkeletonHeaderBinaryDesc)) {
        return false;
    }

    std::vector<u8> HdrBytes;
    if (!ReadSingleChunkRange(Vfs, CookedPath, *HdrChunk, HdrBytes)) {
        return false;
    }
    SkeletonHeaderBinaryDesc SkelHdr{};
    std::memcpy(&SkelHdr, HdrBytes.data(), sizeof(SkeletonHeaderBinaryDesc));
    if (SkelHdr.JointCount == 0 || SkelHdr.JointCount > 1024u ||
        JointsChunk->SizeBytes != static_cast<u64>(SkelHdr.JointCount) * sizeof(SkeletonJointBinaryDesc)) {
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

    std::vector<SkeletonJointBinaryDesc> RawJoints(SkelHdr.JointCount);
    std::memcpy(RawJoints.data(), JointBytes.data(), JointBytes.size());

    OutSkel = SkeletonAssetData{};
    OutSkel.LogicalPath = std::string(LogicalKey);
    OutSkel.ContentHash = core::Uuid{Header.ContentHashHigh, Header.ContentHashLow};
    OutSkel.RootJointIndex = std::min(SkelHdr.RootJointIndex, SkelHdr.JointCount - 1u);
    OutSkel.Joints.resize(SkelHdr.JointCount);

    for (u32 Idx = 0; Idx < SkelHdr.JointCount; ++Idx) {
        const SkeletonJointBinaryDesc& Src = RawJoints[Idx];
        if (Src.ParentIndex < -1 || std::cmp_greater_equal(Src.ParentIndex, SkelHdr.JointCount) ||
            std::cmp_equal(Src.ParentIndex, Idx)) {
            return false;
        }
        for (const f32 Val : Src.BindTranslation) {
            if (!std::isfinite(Val)) {
                return false;
            }
        }
        for (const f32 Val : Src.BindRotationXyzw) {
            if (!std::isfinite(Val)) {
                return false;
            }
        }
        for (const f32 Val : Src.BindScale) {
            if (!std::isfinite(Val)) {
                return false;
            }
        }
        for (const f32 Val : Src.InverseBindColMajor) {
            if (!std::isfinite(Val)) {
                return false;
            }
        }
        SkeletonJointDesc Dst{};
        Dst.ParentIndex = Src.ParentIndex;
        if (Src.NameLength > 0 && static_cast<u64>(Src.NameOffset) + Src.NameLength <= NameBytes.size()) {
            Dst.Name.assign(reinterpret_cast<const char*>(NameBytes.data() + Src.NameOffset), Src.NameLength);
        }
        Dst.BindTranslation = core::Vec3{Src.BindTranslation[0], Src.BindTranslation[1], Src.BindTranslation[2]};
        const core::Quat RawQ{
            Src.BindRotationXyzw[3],
            Src.BindRotationXyzw[0],
            Src.BindRotationXyzw[1],
            Src.BindRotationXyzw[2]
        };
        const f32 QLenSq = glm::dot(RawQ, RawQ);
        Dst.BindRotation = (QLenSq > 1e-8f) ? glm::normalize(RawQ) : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        Dst.BindScale = core::Vec3{Src.BindScale[0], Src.BindScale[1], Src.BindScale[2]};
        for (usize Col = 0; Col < 4u; ++Col) {
            for (usize Row = 0; Row < 4u; ++Row) {
                Dst.InverseBindMatrix[static_cast<int>(Col)][static_cast<int>(Row)] =
                    Src.InverseBindColMajor[Col * 4u + Row];
            }
        }
        OutSkel.Joints[Idx] = std::move(Dst);
    }

    return true;
}

bool ParseAnimationContainerFromVfs(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath,
    AnimationAssetData& OutAnim
) {
    PLANA_PROFILE_SCOPE("Asset::ParseAnimationContainer");
    AssetContainerHeader Header{};
    std::vector<AssetChunkEntry> Chunks;
    if (!ReadContainerHeaderAndDirectory(Vfs, CookedPath, Header, Chunks) || Header.Kind != AssetKind::Animation) {
        return false;
    }

    const AssetChunkEntry* HdrChunk = FindChunkEntry(Chunks, ChunkAnimationHeader);
    const AssetChunkEntry* ChanChunk = FindChunkEntry(Chunks, ChunkAnimationChannels);
    const AssetChunkEntry* TimeChunk = FindChunkEntry(Chunks, ChunkAnimationTimes);
    const AssetChunkEntry* ValChunk = FindChunkEntry(Chunks, ChunkAnimationValues);
    if (HdrChunk == nullptr || ChanChunk == nullptr || TimeChunk == nullptr || ValChunk == nullptr ||
        HdrChunk->SizeBytes != sizeof(AnimationHeaderBinaryDesc)) {
        return false;
    }

    std::vector<u8> HdrBytes;
    if (!ReadSingleChunkRange(Vfs, CookedPath, *HdrChunk, HdrBytes)) {
        return false;
    }
    AnimationHeaderBinaryDesc AnimHdr{};
    std::memcpy(&AnimHdr, HdrBytes.data(), sizeof(AnimationHeaderBinaryDesc));
    if (!std::isfinite(AnimHdr.DurationSeconds) || AnimHdr.DurationSeconds < 0.0f ||
        ChanChunk->SizeBytes != static_cast<u64>(AnimHdr.ChannelCount) * sizeof(AnimationChannelBinaryDesc) ||
        TimeChunk->SizeBytes != static_cast<u64>(AnimHdr.TotalTimeFloatCount) * sizeof(f32) ||
        ValChunk->SizeBytes != static_cast<u64>(AnimHdr.TotalValueFloatCount) * sizeof(f32)) {
        return false;
    }

    std::vector<u8> ChanBytes;
    std::vector<u8> TimeBytes;
    std::vector<u8> ValBytes;
    if (!ReadSingleChunkRange(Vfs, CookedPath, *ChanChunk, ChanBytes) ||
        !ReadSingleChunkRange(Vfs, CookedPath, *TimeChunk, TimeBytes) ||
        !ReadSingleChunkRange(Vfs, CookedPath, *ValChunk, ValBytes)) {
        return false;
    }

    OutAnim = AnimationAssetData{};
    OutAnim.LogicalPath = std::string(LogicalKey);
    OutAnim.ContentHash = core::Uuid{Header.ContentHashHigh, Header.ContentHashLow};
    OutAnim.DurationSeconds = AnimHdr.DurationSeconds;
    OutAnim.Channels.resize(AnimHdr.ChannelCount);
    if (AnimHdr.ChannelCount > 0) {
        std::memcpy(OutAnim.Channels.data(), ChanBytes.data(), ChanBytes.size());
    }
    OutAnim.KeyframeTimes.resize(AnimHdr.TotalTimeFloatCount);
    if (AnimHdr.TotalTimeFloatCount > 0) {
        std::memcpy(OutAnim.KeyframeTimes.data(), TimeBytes.data(), TimeBytes.size());
    }
    OutAnim.KeyframeValues.resize(AnimHdr.TotalValueFloatCount);
    if (AnimHdr.TotalValueFloatCount > 0) {
        std::memcpy(OutAnim.KeyframeValues.data(), ValBytes.data(), ValBytes.size());
    }

    for (const f32 TimeVal : OutAnim.KeyframeTimes) {
        if (!std::isfinite(TimeVal)) {
            return false;
        }
    }
    for (const f32 KeyVal : OutAnim.KeyframeValues) {
        if (!std::isfinite(KeyVal)) {
            return false;
        }
    }

    for (const AnimationChannelBinaryDesc& Ch : OutAnim.Channels) {
        if (static_cast<u8>(Ch.TargetProperty) > static_cast<u8>(AnimationTargetProperty::MorphWeights) ||
            static_cast<u8>(Ch.Interpolation) > static_cast<u8>(AnimationInterpolation::Linear)) {
            return false;
        }
        u32 Stride = 3u;
        if (Ch.TargetProperty == AnimationTargetProperty::Rotation) {
            Stride = 4u;
        } else if (Ch.TargetProperty == AnimationTargetProperty::MorphWeights) {
            if (Ch.ValueArity == 0u || Ch.ValueArity > 512u) {
                return false;
            }
            Stride = Ch.ValueArity;
        }
        if (static_cast<u64>(Ch.FirstTimeIndex) + Ch.SampleCount > OutAnim.KeyframeTimes.size() ||
            static_cast<u64>(Ch.FirstValueIndex) + static_cast<u64>(Ch.SampleCount) * Stride >
                OutAnim.KeyframeValues.size()) {
            return false;
        }
        for (u32 SampleIdx = 1u; SampleIdx < Ch.SampleCount; ++SampleIdx) {
            if (OutAnim.KeyframeTimes[Ch.FirstTimeIndex + SampleIdx] <
                OutAnim.KeyframeTimes[Ch.FirstTimeIndex + SampleIdx - 1u]) {
                return false;
            }
        }
    }

    if (const AssetChunkEntry* NamesChunk = FindChunkEntry(Chunks, ChunkAnimationJointNames);
        NamesChunk != nullptr && NamesChunk->SizeBytes > 0) {
        std::vector<u8> NameBytes;
        if (ReadSingleChunkRange(Vfs, CookedPath, *NamesChunk, NameBytes)) {
            const std::string NameText(reinterpret_cast<const char*>(NameBytes.data()), NameBytes.size());
            const nlohmann::json NameJson = nlohmann::json::parse(NameText, nullptr, false);
            if (NameJson.is_array()) {
                for (const auto& Item : NameJson) {
                    if (Item.is_string()) {
                        OutAnim.ChannelTargetNames.push_back(Item.get<std::string>());
                    } else {
                        OutAnim.ChannelTargetNames.emplace_back();
                    }
                }
            }
        }
    }

    if (const AssetChunkEntry* MetaChunk = FindChunkEntry(Chunks, ChunkJsonMetadata);
        MetaChunk != nullptr && MetaChunk->SizeBytes > 0) {
        std::vector<u8> MetaBytes;
        if (ReadSingleChunkRange(Vfs, CookedPath, *MetaChunk, MetaBytes)) {
            const std::string MetaText(reinterpret_cast<const char*>(MetaBytes.data()), MetaBytes.size());
            const nlohmann::json MetaJson = nlohmann::json::parse(MetaText, nullptr, false);
            if (MetaJson.is_object()) {
                OutAnim.ClipName = JsonStringOr(MetaJson, "clip_name");
                OutAnim.SourceAvatarPath = JsonStringOr(MetaJson, "source_avatar");
                const f32 HipsH = JsonFloatOr(MetaJson, "source_hips_height_m", 0.0f);
                if (std::isfinite(HipsH) && HipsH > 0.0f) {
                    OutAnim.SourceHipsHeightM = HipsH;
                }
            }
        }
    }
    return true;
}

template <typename DataType>
struct AssetSlot {
    std::string Key;
    u32 Generation = 1;
    u32 RefCount = 0;
    AssetLoadState State = AssetLoadState::Unloaded;
    bool Alive = false;
    core::JobHandle LoadJob{};
    std::shared_ptr<const DataType> Data;
};

}  // namespace

struct AssetManager::ImplState {
    platform::VirtualFileSystem* Vfs = nullptr;
    core::JobSystem* Jobs = nullptr;
    std::atomic<bool> Initialized{false};
    std::atomic<bool> AcceptingRequests{false};
    std::shared_ptr<AssetManager*> LeaseToken;

    mutable std::mutex TableMutex;

    std::unordered_map<std::string, std::string> LogicalToCookedPath;
    std::unordered_map<std::string, CookedModelEntry> ModelPrefabs;
    std::unordered_map<std::string, HumanoidAvatarPtr> AvatarsByKey;
    std::unordered_map<std::string, HumanoidAvatarPtr> UnresolvedAvatarsByKey;
    std::unordered_map<std::string, HumanoidAvatarPtr> MemoryAvatars;

    std::vector<AssetSlot<MeshAssetData>> MeshSlots;
    std::vector<u32> FreeMeshIndices;
    std::unordered_map<std::string, MeshAssetHandle> MeshByKey;

    std::vector<AssetSlot<TextureAssetData>> TextureSlots;
    std::vector<u32> FreeTextureIndices;
    std::unordered_map<std::string, TextureAssetHandle> TextureByKey;

    std::vector<AssetSlot<MaterialAssetData>> MaterialSlots;
    std::vector<u32> FreeMaterialIndices;
    std::unordered_map<std::string, MaterialAssetHandle> MaterialByKey;

    std::vector<AssetSlot<SkeletonAssetData>> SkeletonSlots;
    std::vector<u32> FreeSkeletonIndices;
    std::unordered_map<std::string, SkeletonAssetHandle> SkeletonByKey;

    std::vector<AssetSlot<AnimationAssetData>> AnimationSlots;
    std::vector<u32> FreeAnimationIndices;
    std::unordered_map<std::string, AnimationAssetHandle> AnimationByKey;

    mutable std::mutex JobsMutex;
    std::vector<core::JobHandle> ActiveJobs;
    std::atomic<u32> PendingAsyncLoads{0};
    std::atomic<u64> CompletedAsyncLoads{0};
    std::atomic<u64> FailedLoads{0};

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
        std::string CleanKey = NormalizeAssetKey(RawKey);
        if (CleanKey.empty()) {
            return {};
        }

        if (const auto Found = LogicalToCookedPath.find(CleanKey); Found != LogicalToCookedPath.end()) {
            return Found->second;
        }

        // Direct ContentHash UUID fallback -> cooked/<uuid>.passet
        core::Uuid ParsedUuid{};
        if (core::Uuid::TryParse(CleanKey, ParsedUuid) && ParsedUuid.IsValid()) {
            const std::string HashCandidate = "cooked/" + ParsedUuid.ToString() + ".passet";
            if (Vfs != nullptr && Vfs->Exists(HashCandidate)) {
                return HashCandidate;
            }
        }

        return CleanKey;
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
    Impl->LeaseToken = std::make_shared<AssetManager*>(this);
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
    if (!Impl || !Impl->AcceptingRequests.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    WaitAllPending();

    {
        std::scoped_lock Lock(Impl->TableMutex);
        Impl->LogicalToCookedPath.clear();
        Impl->ModelPrefabs.clear();
        Impl->AvatarsByKey.clear();
        Impl->UnresolvedAvatarsByKey.clear();
        Impl->MemoryAvatars.clear();
        Impl->MeshSlots.clear();
        Impl->FreeMeshIndices.clear();
        Impl->MeshByKey.clear();
        Impl->TextureSlots.clear();
        Impl->FreeTextureIndices.clear();
        Impl->TextureByKey.clear();
        Impl->MaterialSlots.clear();
        Impl->FreeMaterialIndices.clear();
        Impl->MaterialByKey.clear();
        Impl->SkeletonSlots.clear();
        Impl->FreeSkeletonIndices.clear();
        Impl->SkeletonByKey.clear();
        Impl->AnimationSlots.clear();
        Impl->FreeAnimationIndices.clear();
        Impl->AnimationByKey.clear();
    }

    if (Impl->LeaseToken) {
        *Impl->LeaseToken = nullptr;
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

    const nlohmann::json Root = nlohmann::json::parse(RawText, nullptr, false, true);
    if (!Root.is_object()) {
        PLANA_LOG_WARN("AssetManager", "Malformed asset manifest '{}'", ManifestLogicalPath);
        return false;
    }

    std::unordered_map<std::string, std::string> NewRoutes;
    std::unordered_map<std::string, CookedModelEntry> NewModels;

    if (Root.contains("assets") && Root["assets"].is_object()) {
        for (const auto& [LogicalKey, Value] : Root["assets"].items()) {
            const std::string NormKey = NormalizeAssetKey(LogicalKey);
            if (Value.is_string()) {
                NewRoutes[NormKey] = NormalizeAssetKey(Value.get<std::string>());
            } else if (Value.is_object() && Value.contains("cooked_path") && Value["cooked_path"].is_string()) {
                const std::string Cooked = NormalizeAssetKey(Value["cooked_path"].get<std::string>());
                NewRoutes[NormKey] = Cooked;
                if (Value.contains("content_hash") && Value["content_hash"].is_string()) {
                    NewRoutes[NormalizeAssetKey(Value["content_hash"].get<std::string>())] = Cooked;
                }
            }
        }
    }

    if (Root.contains("models") && Root["models"].is_object()) {
        for (const auto& [ModelKey, ModelVal] : Root["models"].items()) {
            if (!ModelVal.is_object() || !ModelVal.contains("nodes") || !ModelVal["nodes"].is_array()) {
                continue;
            }
            CookedModelEntry Entry{};
            Entry.SourceLogicalPath = NormalizeAssetKey(ModelKey);
            if (ModelVal.contains("skeleton") && ModelVal["skeleton"].is_string()) {
                Entry.SkeletonLogicalPath = NormalizeAssetKey(ModelVal["skeleton"].get<std::string>());
            }
            if (ModelVal.contains("avatar") && ModelVal["avatar"].is_string()) {
                Entry.AvatarLogicalPath = NormalizeAssetKey(ModelVal["avatar"].get<std::string>());
            }
            if (ModelVal.contains("animations") && ModelVal["animations"].is_array()) {
                for (const auto& AnimItem : ModelVal["animations"]) {
                    if (AnimItem.is_string()) {
                        Entry.AnimationLogicalPaths.push_back(NormalizeAssetKey(AnimItem.get<std::string>()));
                    }
                }
            }
            for (const auto& NodeJson : ModelVal["nodes"]) {
                if (!NodeJson.is_object()) {
                    continue;
                }
                CookedModelNodeDesc Node{};
                Node.Name = JsonStringOr(NodeJson, "name");
                Node.MeshLogicalPath = NormalizeAssetKey(JsonStringOr(NodeJson, "mesh"));
                Node.SkeletonLogicalPath =
                    NormalizeAssetKey(JsonStringOr(NodeJson, "skeleton", Entry.SkeletonLogicalPath));
                if (NodeJson.contains("materials") && NodeJson["materials"].is_array()) {
                    for (const auto& MatItem : NodeJson["materials"]) {
                        if (MatItem.is_string()) {
                            Node.MaterialSlotPaths.push_back(NormalizeAssetKey(MatItem.get<std::string>()));
                        }
                    }
                }
                if (NodeJson.contains("matrix") && NodeJson["matrix"].is_array() && NodeJson["matrix"].size() == 16) {
                    bool ValidMatrix = true;
                    core::Mat4 ParsedMat{1.0f};
                    for (usize Col = 0; Col < 4 && ValidMatrix; ++Col) {
                        for (usize Row = 0; Row < 4; ++Row) {
                            const auto& Elem = NodeJson["matrix"][Col * 4 + Row];
                            if (!Elem.is_number()) {
                                ValidMatrix = false;
                                break;
                            }
                            const auto Val = static_cast<f32>(Elem.get<f64>());
                            if (!std::isfinite(Val)) {
                                ValidMatrix = false;
                                break;
                            }
                            ParsedMat[static_cast<int>(Col)][static_cast<int>(Row)] = Val;
                        }
                    }
                    if (ValidMatrix) {
                        Node.LocalToModel = ParsedMat;
                    }
                }
                Entry.Nodes.push_back(std::move(Node));
            }
            NewModels[Entry.SourceLogicalPath] = std::move(Entry);
        }
    }

    {
        std::scoped_lock Lock(Impl->TableMutex);
        for (auto& [Key, Cooked] : NewRoutes) {
            Impl->LogicalToCookedPath[Key] = std::move(Cooked);
        }
        for (auto& [Key, Model] : NewModels) {
            Impl->ModelPrefabs[Key] = std::move(Model);
        }
        Impl->AvatarsByKey.clear();

        // Purge any previously Failed slots so newly cooked assets automatically retry on demand.
        auto PurgeFailedSlots = [&]<typename DataType, typename HandleType>(
                                    std::vector<AssetSlot<DataType>>& Slots,
                                    std::vector<u32>& FreeList,
                                    std::unordered_map<std::string, HandleType>& KeyMap
                                ) {
            for (u32 Index = 0; Index < static_cast<u32>(Slots.size()); ++Index) {
                AssetSlot<DataType>& Slot = Slots[Index];
                if (!Slot.Alive || Slot.State != AssetLoadState::Failed) {
                    continue;
                }
                std::erase_if(KeyMap, [&](const auto& Pair) {
                    return Pair.second.Index == Index;
                });
                Slot.Data.reset();
                Slot.Key.clear();
                Slot.RefCount = 0;
                Slot.State = AssetLoadState::Unloaded;
                Slot.Alive = false;
                ++Slot.Generation;
                if (Slot.Generation == 0) {
                    Slot.Generation = 1;
                }
                FreeList.push_back(Index);
            }
        };
        PurgeFailedSlots(Impl->MeshSlots, Impl->FreeMeshIndices, Impl->MeshByKey);
        PurgeFailedSlots(Impl->TextureSlots, Impl->FreeTextureIndices, Impl->TextureByKey);
        PurgeFailedSlots(Impl->MaterialSlots, Impl->FreeMaterialIndices, Impl->MaterialByKey);
        PurgeFailedSlots(Impl->SkeletonSlots, Impl->FreeSkeletonIndices, Impl->SkeletonByKey);
        PurgeFailedSlots(Impl->AnimationSlots, Impl->FreeAnimationIndices, Impl->AnimationByKey);
    }

    return true;
}

core::JobHandle AssetManager::ReadChunkAsync(
    std::string_view LogicalOrPhysicalPath,
    u64 OffsetBytes,
    usize SizeBytes,
    std::function<void(ChunkReadResult&&)> CompletionCallback
) {
    if (!IsInitialized() || !Impl->AcceptingRequests.load(std::memory_order_acquire)) {
        if (CompletionCallback) {
            CompletionCallback(ChunkReadResult{});
        }
        return {};
    }

    struct ChunkJobPayload {
        std::string PathCopy;
        std::function<void(ChunkReadResult&&)> Callback;
    };
    auto JobCtx = std::make_shared<ChunkJobPayload>(ChunkJobPayload{
        .PathCopy = std::string(LogicalOrPhysicalPath),
        .Callback = std::move(CompletionCallback),
    });
    platform::VirtualFileSystem* VfsPtr = Impl->Vfs;
    Impl->PendingAsyncLoads.fetch_add(1, std::memory_order_relaxed);

    core::JobHandle Handle = Impl->Jobs->Dispatch([this, VfsPtr, JobCtx, OffsetBytes, SizeBytes] {
        PLANA_PROFILE_SCOPE("Asset::ReadChunkAsync");
        ChunkReadResult Result{};
        Result.OffsetBytes = OffsetBytes;
        Result.Bytes.resize(SizeBytes);

        usize BytesRead = 0;
        if (VfsPtr->ReadRange(JobCtx->PathCopy, OffsetBytes, SizeBytes, Result.Bytes, BytesRead)) {
            Result.Bytes.resize(BytesRead);
            Result.Success = true;
        } else {
            Result.Bytes.clear();
            Result.Success = false;
        }

        Impl->PendingAsyncLoads.fetch_sub(1, std::memory_order_release);
        if (JobCtx->Callback) {
            JobCtx->Callback(std::move(Result));
        }
    });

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
    const std::string Clean = NormalizeAssetKey(SourceLogicalPath);
    const auto Found = Impl->ModelPrefabs.find(Clean);
    return Found != Impl->ModelPrefabs.end() ? &Found->second : nullptr;
}

HumanoidAvatarPtr AssetManager::FindOrLoadAvatar(std::string_view AvatarOrSkeletonKey) {
    if (!IsInitialized() || AvatarOrSkeletonKey.empty()) {
        return nullptr;
    }
    const std::string Clean = NormalizeAssetKey(AvatarOrSkeletonKey);
    if (Clean.empty()) {
        return nullptr;
    }

    std::vector<std::string> CandidateVfsPaths;
    SkeletonAssetPtr ReadySkeleton;
    std::string SkeletonKeyGuess = Clean;

    {
        std::scoped_lock Lock(Impl->TableMutex);
        if (const auto MemIt = Impl->MemoryAvatars.find(Clean); MemIt != Impl->MemoryAvatars.end()) {
            return MemIt->second;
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
                if (!ModelIt->second.AvatarLogicalPath.empty()) {
                    PushUniqueCandidate(Impl->ResolveCookedUnlocked(ModelIt->second.AvatarLogicalPath));
                    PushUniqueCandidate(ModelIt->second.AvatarLogicalPath);
                }
                if (!ModelIt->second.SkeletonLogicalPath.empty()) {
                    SkeletonKeyGuess = ModelIt->second.SkeletonLogicalPath;
                }
            }
            PushUniqueCandidate(Impl->ResolveCookedUnlocked(Prefix + "/avatar"));
            std::string FlatPrefix = Prefix;
            std::ranges::replace(FlatPrefix, '/', '_');
            PushUniqueCandidate("cooked/" + FlatPrefix + ".avatar.json");
            PushUniqueCandidate(Prefix + ".avatar.json");
            if (SkeletonKeyGuess == Clean && Clean.find("/skeleton") == std::string::npos) {
                SkeletonKeyGuess = Prefix + "/skeleton";
            }
        }

        auto LookupReadySkel = [&](const std::string& SkKey) -> SkeletonAssetPtr {
            if (const auto SkIt = Impl->SkeletonByKey.find(SkKey); SkIt != Impl->SkeletonByKey.end()) {
                const AssetSlot<SkeletonAssetData>& Slot = Impl->SkeletonSlots[SkIt->second.Index];
                if (Slot.Alive && Slot.State == AssetLoadState::Ready) {
                    return Slot.Data;
                }
            }
            const std::string CookedSk = Impl->ResolveCookedUnlocked(SkKey);
            if (!CookedSk.empty()) {
                if (const auto SkIt = Impl->SkeletonByKey.find(CookedSk); SkIt != Impl->SkeletonByKey.end()) {
                    const AssetSlot<SkeletonAssetData>& Slot = Impl->SkeletonSlots[SkIt->second.Index];
                    if (Slot.Alive && Slot.State == AssetLoadState::Ready) {
                        return Slot.Data;
                    }
                }
            }
            return nullptr;
        };

        ReadySkeleton = LookupReadySkel(Clean);
        if (!ReadySkeleton && SkeletonKeyGuess != Clean) {
            ReadySkeleton = LookupReadySkel(SkeletonKeyGuess);
        }

        if (const auto UnresIt = Impl->UnresolvedAvatarsByKey.find(Clean);
            UnresIt != Impl->UnresolvedAvatarsByKey.end()) {
            const HumanoidAvatarPtr& CachedUnres = UnresIt->second;
            SkeletonAssetPtr ResolveSkel = ReadySkeleton;
            if (!ResolveSkel && CachedUnres && !CachedUnres->SkeletonLogicalPath.empty()) {
                ResolveSkel = LookupReadySkel(CachedUnres->SkeletonLogicalPath);
            }
            if (!ResolveSkel || !CachedUnres) {
                return CachedUnres;
            }
            HumanoidAvatarData ResolvedCopy = *CachedUnres;
            ResolvedCopy.ResolveJointIndices(*ResolveSkel);
            auto PromotedPtr = std::make_shared<const HumanoidAvatarData>(std::move(ResolvedCopy));
            Impl->AvatarsByKey[Clean] = PromotedPtr;
            Impl->UnresolvedAvatarsByKey.erase(UnresIt);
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
        HumanoidAvatarData Parsed{};
        if (ParseHumanoidAvatarFromJson(JsonText, Parsed, ReadySkeleton.get())) {
            if (!ReadySkeleton && !Parsed.SkeletonLogicalPath.empty()) {
                SkeletonAssetPtr LateSkel;
                {
                    std::scoped_lock Lock(Impl->TableMutex);
                    if (const auto SkIt = Impl->SkeletonByKey.find(Parsed.SkeletonLogicalPath);
                        SkIt != Impl->SkeletonByKey.end()) {
                        const AssetSlot<SkeletonAssetData>& Slot = Impl->SkeletonSlots[SkIt->second.Index];
                        if (Slot.Alive && Slot.State == AssetLoadState::Ready) {
                            LateSkel = Slot.Data;
                        }
                    }
                    if (!LateSkel) {
                        const std::string CookedSk = Impl->ResolveCookedUnlocked(Parsed.SkeletonLogicalPath);
                        if (!CookedSk.empty()) {
                            if (const auto SkIt = Impl->SkeletonByKey.find(CookedSk);
                                SkIt != Impl->SkeletonByKey.end()) {
                                const AssetSlot<SkeletonAssetData>& Slot = Impl->SkeletonSlots[SkIt->second.Index];
                                if (Slot.Alive && Slot.State == AssetLoadState::Ready) {
                                    LateSkel = Slot.Data;
                                }
                            }
                        }
                    }
                }
                if (LateSkel) {
                    Parsed.ResolveJointIndices(*LateSkel);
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
    const std::string Clean = NormalizeAssetKey(LogicalKey);
    Avatar.LogicalPath = Clean;
    auto Ptr = std::make_shared<const HumanoidAvatarData>(std::move(Avatar));
    std::scoped_lock Lock(Impl->TableMutex);
    Impl->MemoryAvatars[Clean] = Ptr;
    Impl->AvatarsByKey[Clean] = Ptr;
    Impl->UnresolvedAvatarsByKey.erase(Clean);
}

void AssetManager::ClearAvatarCache() {
    if (!IsInitialized()) {
        return;
    }
    std::scoped_lock Lock(Impl->TableMutex);
    Impl->AvatarsByKey.clear();
    Impl->UnresolvedAvatarsByKey.clear();
}

MeshAssetHandle AssetManager::RequestMeshAsync(std::string_view LogicalOrHashKey) {
    if (!IsInitialized() || !Impl->AcceptingRequests.load(std::memory_order_acquire) || LogicalOrHashKey.empty()) {
        return {};
    }

    std::string Key = NormalizeAssetKey(LogicalOrHashKey);
    if (Key.empty()) {
        return {};
    }
    std::string CookedPath;
    MeshAssetHandle Handle{};

    {
        std::scoped_lock Lock(Impl->TableMutex);
        if (const auto Existing = Impl->MeshByKey.find(Key); Existing != Impl->MeshByKey.end()) {
            AssetSlot<MeshAssetData>& Slot = Impl->MeshSlots[Existing->second.Index];
            ++Slot.RefCount;
            return Existing->second;
        }

        CookedPath = Impl->ResolveCookedUnlocked(Key);
        if (!CookedPath.empty()) {
            if (const auto ExistingByCooked = Impl->MeshByKey.find(CookedPath);
                ExistingByCooked != Impl->MeshByKey.end()) {
                AssetSlot<MeshAssetData>& Slot = Impl->MeshSlots[ExistingByCooked->second.Index];
                ++Slot.RefCount;
                Impl->MeshByKey[Key] = ExistingByCooked->second;
                return ExistingByCooked->second;
            }
        }
        u32 SlotIndex = 0;
        if (!Impl->FreeMeshIndices.empty()) {
            SlotIndex = Impl->FreeMeshIndices.back();
            Impl->FreeMeshIndices.pop_back();
        } else {
            SlotIndex = static_cast<u32>(Impl->MeshSlots.size());
            Impl->MeshSlots.emplace_back();
        }

        AssetSlot<MeshAssetData>& Slot = Impl->MeshSlots[SlotIndex];
        Slot.Key = Key;
        Slot.RefCount = 1;
        Slot.State = AssetLoadState::Loading;
        Slot.Alive = true;
        Slot.LoadJob = {};
        Slot.Data.reset();

        Handle = MeshAssetHandle{.Index = SlotIndex, .Generation = Slot.Generation};
        Impl->MeshByKey[Key] = Handle;
        if (!CookedPath.empty()) {
            Impl->MeshByKey[CookedPath] = Handle;
        }
    }

    struct MeshJobPayload {
        std::string Key;
        std::string CookedPath;
        MeshAssetHandle Handle;
    };
    auto JobCtx = std::make_shared<MeshJobPayload>(MeshJobPayload{
        .Key = std::move(Key),
        .CookedPath = std::move(CookedPath),
        .Handle = Handle,
    });

    Impl->PendingAsyncLoads.fetch_add(1, std::memory_order_relaxed);
    platform::VirtualFileSystem* VfsPtr = Impl->Vfs;

    core::JobHandle Job = Impl->Jobs->Dispatch([this, VfsPtr, JobCtx]() {
        auto Parsed = std::make_shared<MeshAssetData>();
        const bool Ok = ParseMeshContainerFromVfs(*VfsPtr, JobCtx->Key, JobCtx->CookedPath, *Parsed);

        {
            std::scoped_lock Lock(Impl->TableMutex);
            if (JobCtx->Handle.Index < Impl->MeshSlots.size()) {
                AssetSlot<MeshAssetData>& Slot = Impl->MeshSlots[JobCtx->Handle.Index];
                if (Slot.Alive && Slot.Generation == JobCtx->Handle.Generation) {
                    if (Ok) {
                        const core::Uuid HashUuid = Parsed->ContentHash;
                        Slot.Data = std::move(Parsed);
                        Slot.State = AssetLoadState::Ready;
                        if (HashUuid.IsValid()) {
                            Impl->MeshByKey.try_emplace(HashUuid.ToString(), JobCtx->Handle);
                        }
                    } else {
                        Slot.State = AssetLoadState::Failed;
                    }
                }
            }
        }

        if (Ok) {
            Impl->CompletedAsyncLoads.fetch_add(1, std::memory_order_relaxed);
        } else {
            Impl->FailedLoads.fetch_add(1, std::memory_order_relaxed);
            PLANA_LOG_WARN("AssetManager", "Failed to load mesh '{}' (cooked='{}')", JobCtx->Key, JobCtx->CookedPath);
        }
        Impl->PendingAsyncLoads.fetch_sub(1, std::memory_order_release);
    });

    {
        std::scoped_lock Lock(Impl->TableMutex);
        if (Handle.Index < Impl->MeshSlots.size()) {
            AssetSlot<MeshAssetData>& Slot = Impl->MeshSlots[Handle.Index];
            if (Slot.Alive && Slot.Generation == Handle.Generation) {
                Slot.LoadJob = Job;
            }
        }
    }
    Impl->TrackJob(Job);
    return Handle;
}

MeshAssetHandle AssetManager::LoadMeshSync(std::string_view LogicalOrHashKey) {
    const MeshAssetHandle Handle = RequestMeshAsync(LogicalOrHashKey);
    if (!Handle.IsValid()) {
        return {};
    }
    while (GetMeshState(Handle) == AssetLoadState::Loading) {
        core::JobHandle SlotJob{};
        {
            std::scoped_lock Lock(Impl->TableMutex);
            if (Handle.Index < Impl->MeshSlots.size()) {
                const AssetSlot<MeshAssetData>& Slot = Impl->MeshSlots[Handle.Index];
                if (Slot.Alive && Slot.Generation == Handle.Generation) {
                    SlotJob = Slot.LoadJob;
                }
            }
        }
        if (SlotJob.IsValid()) {
            Impl->Jobs->Wait(SlotJob);
        } else {
            std::this_thread::yield();
        }
    }
    return Handle;
}

MeshAssetHandle AssetManager::RegisterMemoryMesh(std::string_view LogicalKey, MeshAssetData Data) {
    if (!IsInitialized() || !Impl->AcceptingRequests.load(std::memory_order_acquire)) {
        return {};
    }

    const std::string Key = NormalizeAssetKey(LogicalKey);
    if (Key.empty()) {
        return {};
    }
    Data.LogicalPath = Key;
    auto Shared = std::make_shared<const MeshAssetData>(std::move(Data));

    std::scoped_lock Lock(Impl->TableMutex);
    if (const auto Existing = Impl->MeshByKey.find(Key); Existing != Impl->MeshByKey.end()) {
        const u32 ExistingIdx = Existing->second.Index;
        AssetSlot<MeshAssetData>& Slot = Impl->MeshSlots[ExistingIdx];
        ++Slot.Generation;
        if (Slot.Generation == 0) {
            Slot.Generation = 1;
        }
        ++Slot.RefCount;
        Slot.LoadJob = {};
        Slot.Data = std::move(Shared);
        Slot.State = AssetLoadState::Ready;
        const MeshAssetHandle Updated{.Index = ExistingIdx, .Generation = Slot.Generation};
        for (auto& [AliasKey, AliasHandle] : Impl->MeshByKey) {
            if (AliasHandle.Index == ExistingIdx) {
                AliasHandle = Updated;
            }
        }
        return Updated;
    }

    u32 SlotIndex = 0;
    if (!Impl->FreeMeshIndices.empty()) {
        SlotIndex = Impl->FreeMeshIndices.back();
        Impl->FreeMeshIndices.pop_back();
    } else {
        SlotIndex = static_cast<u32>(Impl->MeshSlots.size());
        Impl->MeshSlots.emplace_back();
    }

    AssetSlot<MeshAssetData>& Slot = Impl->MeshSlots[SlotIndex];
    Slot.Key = Key;
    Slot.RefCount = 1;
    Slot.State = AssetLoadState::Ready;
    Slot.Alive = true;
    Slot.Data = std::move(Shared);

    const MeshAssetHandle Handle{.Index = SlotIndex, .Generation = Slot.Generation};
    Impl->MeshByKey[Key] = Handle;
    return Handle;
}

void AssetManager::RetainMesh(MeshAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    if (Handle.IsValid() && Handle.Index < Impl->MeshSlots.size()) {
        AssetSlot<MeshAssetData>& Slot = Impl->MeshSlots[Handle.Index];
        if (Slot.Alive && Slot.Generation == Handle.Generation) {
            ++Slot.RefCount;
        }
    }
}

void AssetManager::ReleaseMesh(MeshAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    if (Handle.IsValid() && Handle.Index < Impl->MeshSlots.size()) {
        AssetSlot<MeshAssetData>& Slot = Impl->MeshSlots[Handle.Index];
        if (Slot.Alive && Slot.Generation == Handle.Generation && Slot.RefCount > 0) {
            --Slot.RefCount;
        }
    }
}

AssetLoadState AssetManager::GetMeshState(MeshAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    if (!Handle.IsValid() || Handle.Index >= Impl->MeshSlots.size()) {
        return AssetLoadState::Unloaded;
    }
    const AssetSlot<MeshAssetData>& Slot = Impl->MeshSlots[Handle.Index];
    return (Slot.Alive && Slot.Generation == Handle.Generation) ? Slot.State : AssetLoadState::Unloaded;
}

MeshAssetPtr AssetManager::GetMesh(MeshAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    if (!Handle.IsValid() || Handle.Index >= Impl->MeshSlots.size()) {
        return nullptr;
    }
    const AssetSlot<MeshAssetData>& Slot = Impl->MeshSlots[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation || Slot.State != AssetLoadState::Ready) {
        return nullptr;
    }
    return Slot.Data;
}

u32 AssetManager::GetMeshRefCount(MeshAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    if (!Handle.IsValid() || Handle.Index >= Impl->MeshSlots.size()) {
        return 0;
    }
    const AssetSlot<MeshAssetData>& Slot = Impl->MeshSlots[Handle.Index];
    return (Slot.Alive && Slot.Generation == Handle.Generation) ? Slot.RefCount : 0u;
}

TextureAssetHandle AssetManager::RequestTextureAsync(std::string_view LogicalOrHashKey) {
    if (!IsInitialized() || !Impl->AcceptingRequests.load(std::memory_order_acquire) || LogicalOrHashKey.empty()) {
        return {};
    }

    std::string Key = NormalizeAssetKey(LogicalOrHashKey);
    if (Key.empty()) {
        return {};
    }
    std::string CookedPath;
    TextureAssetHandle Handle{};

    {
        std::scoped_lock Lock(Impl->TableMutex);
        if (const auto Existing = Impl->TextureByKey.find(Key); Existing != Impl->TextureByKey.end()) {
            AssetSlot<TextureAssetData>& Slot = Impl->TextureSlots[Existing->second.Index];
            ++Slot.RefCount;
            return Existing->second;
        }

        CookedPath = Impl->ResolveCookedUnlocked(Key);
        if (!CookedPath.empty()) {
            if (const auto ExistingByCooked = Impl->TextureByKey.find(CookedPath);
                ExistingByCooked != Impl->TextureByKey.end()) {
                AssetSlot<TextureAssetData>& Slot = Impl->TextureSlots[ExistingByCooked->second.Index];
                ++Slot.RefCount;
                Impl->TextureByKey[Key] = ExistingByCooked->second;
                return ExistingByCooked->second;
            }
        }
        u32 SlotIndex = 0;
        if (!Impl->FreeTextureIndices.empty()) {
            SlotIndex = Impl->FreeTextureIndices.back();
            Impl->FreeTextureIndices.pop_back();
        } else {
            SlotIndex = static_cast<u32>(Impl->TextureSlots.size());
            Impl->TextureSlots.emplace_back();
        }

        AssetSlot<TextureAssetData>& Slot = Impl->TextureSlots[SlotIndex];
        Slot.Key = Key;
        Slot.RefCount = 1;
        Slot.State = AssetLoadState::Loading;
        Slot.Alive = true;
        Slot.LoadJob = {};
        Slot.Data.reset();

        Handle = TextureAssetHandle{.Index = SlotIndex, .Generation = Slot.Generation};
        Impl->TextureByKey[Key] = Handle;
        if (!CookedPath.empty()) {
            Impl->TextureByKey[CookedPath] = Handle;
        }
    }

    struct TexJobPayload {
        std::string Key;
        std::string CookedPath;
        TextureAssetHandle Handle;
    };
    auto JobCtx = std::make_shared<TexJobPayload>(TexJobPayload{
        .Key = std::move(Key),
        .CookedPath = std::move(CookedPath),
        .Handle = Handle,
    });

    Impl->PendingAsyncLoads.fetch_add(1, std::memory_order_relaxed);
    platform::VirtualFileSystem* VfsPtr = Impl->Vfs;

    core::JobHandle Job = Impl->Jobs->Dispatch([this, VfsPtr, JobCtx]() {
        auto Parsed = std::make_shared<TextureAssetData>();
        const bool Ok = ParseTextureContainerFromVfs(*VfsPtr, JobCtx->Key, JobCtx->CookedPath, *Parsed);

        {
            std::scoped_lock Lock(Impl->TableMutex);
            if (JobCtx->Handle.Index < Impl->TextureSlots.size()) {
                AssetSlot<TextureAssetData>& Slot = Impl->TextureSlots[JobCtx->Handle.Index];
                if (Slot.Alive && Slot.Generation == JobCtx->Handle.Generation) {
                    if (Ok) {
                        const core::Uuid HashUuid = Parsed->ContentHash;
                        Slot.Data = std::move(Parsed);
                        Slot.State = AssetLoadState::Ready;
                        if (HashUuid.IsValid()) {
                            Impl->TextureByKey.try_emplace(HashUuid.ToString(), JobCtx->Handle);
                        }
                    } else {
                        Slot.State = AssetLoadState::Failed;
                    }
                }
            }
        }

        if (Ok) {
            Impl->CompletedAsyncLoads.fetch_add(1, std::memory_order_relaxed);
        } else {
            Impl->FailedLoads.fetch_add(1, std::memory_order_relaxed);
            PLANA_LOG_WARN(
                "AssetManager",
                "Failed to load texture '{}' (cooked='{}')",
                JobCtx->Key,
                JobCtx->CookedPath
            );
        }
        Impl->PendingAsyncLoads.fetch_sub(1, std::memory_order_release);
    });

    {
        std::scoped_lock Lock(Impl->TableMutex);
        if (Handle.Index < Impl->TextureSlots.size()) {
            AssetSlot<TextureAssetData>& Slot = Impl->TextureSlots[Handle.Index];
            if (Slot.Alive && Slot.Generation == Handle.Generation) {
                Slot.LoadJob = Job;
            }
        }
    }
    Impl->TrackJob(Job);
    return Handle;
}

TextureAssetHandle AssetManager::LoadTextureSync(std::string_view LogicalOrHashKey) {
    const TextureAssetHandle Handle = RequestTextureAsync(LogicalOrHashKey);
    if (!Handle.IsValid()) {
        return {};
    }
    while (GetTextureState(Handle) == AssetLoadState::Loading) {
        core::JobHandle SlotJob{};
        {
            std::scoped_lock Lock(Impl->TableMutex);
            if (Handle.Index < Impl->TextureSlots.size()) {
                const AssetSlot<TextureAssetData>& Slot = Impl->TextureSlots[Handle.Index];
                if (Slot.Alive && Slot.Generation == Handle.Generation) {
                    SlotJob = Slot.LoadJob;
                }
            }
        }
        if (SlotJob.IsValid()) {
            Impl->Jobs->Wait(SlotJob);
        } else {
            std::this_thread::yield();
        }
    }
    return Handle;
}

TextureAssetHandle AssetManager::RegisterMemoryTexture(std::string_view LogicalKey, TextureAssetData Data) {
    if (!IsInitialized() || !Impl->AcceptingRequests.load(std::memory_order_acquire)) {
        return {};
    }

    const std::string Key = NormalizeAssetKey(LogicalKey);
    if (Key.empty()) {
        return {};
    }
    Data.LogicalPath = Key;
    auto Shared = std::make_shared<const TextureAssetData>(std::move(Data));

    std::scoped_lock Lock(Impl->TableMutex);
    if (const auto Existing = Impl->TextureByKey.find(Key); Existing != Impl->TextureByKey.end()) {
        const u32 ExistingIdx = Existing->second.Index;
        AssetSlot<TextureAssetData>& Slot = Impl->TextureSlots[ExistingIdx];
        ++Slot.Generation;
        if (Slot.Generation == 0) {
            Slot.Generation = 1;
        }
        ++Slot.RefCount;
        Slot.LoadJob = {};
        Slot.Data = std::move(Shared);
        Slot.State = AssetLoadState::Ready;
        const TextureAssetHandle Updated{.Index = ExistingIdx, .Generation = Slot.Generation};
        for (auto& [AliasKey, AliasHandle] : Impl->TextureByKey) {
            if (AliasHandle.Index == ExistingIdx) {
                AliasHandle = Updated;
            }
        }
        return Updated;
    }

    u32 SlotIndex = 0;
    if (!Impl->FreeTextureIndices.empty()) {
        SlotIndex = Impl->FreeTextureIndices.back();
        Impl->FreeTextureIndices.pop_back();
    } else {
        SlotIndex = static_cast<u32>(Impl->TextureSlots.size());
        Impl->TextureSlots.emplace_back();
    }

    AssetSlot<TextureAssetData>& Slot = Impl->TextureSlots[SlotIndex];
    Slot.Key = Key;
    Slot.RefCount = 1;
    Slot.State = AssetLoadState::Ready;
    Slot.Alive = true;
    Slot.Data = std::move(Shared);

    const TextureAssetHandle Handle{.Index = SlotIndex, .Generation = Slot.Generation};
    Impl->TextureByKey[Key] = Handle;
    return Handle;
}

void AssetManager::RetainTexture(TextureAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    if (Handle.IsValid() && Handle.Index < Impl->TextureSlots.size()) {
        AssetSlot<TextureAssetData>& Slot = Impl->TextureSlots[Handle.Index];
        if (Slot.Alive && Slot.Generation == Handle.Generation) {
            ++Slot.RefCount;
        }
    }
}

void AssetManager::ReleaseTexture(TextureAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    if (Handle.IsValid() && Handle.Index < Impl->TextureSlots.size()) {
        AssetSlot<TextureAssetData>& Slot = Impl->TextureSlots[Handle.Index];
        if (Slot.Alive && Slot.Generation == Handle.Generation && Slot.RefCount > 0) {
            --Slot.RefCount;
        }
    }
}

AssetLoadState AssetManager::GetTextureState(TextureAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    if (!Handle.IsValid() || Handle.Index >= Impl->TextureSlots.size()) {
        return AssetLoadState::Unloaded;
    }
    const AssetSlot<TextureAssetData>& Slot = Impl->TextureSlots[Handle.Index];
    return (Slot.Alive && Slot.Generation == Handle.Generation) ? Slot.State : AssetLoadState::Unloaded;
}

TextureAssetPtr AssetManager::GetTexture(TextureAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    if (!Handle.IsValid() || Handle.Index >= Impl->TextureSlots.size()) {
        return nullptr;
    }
    const AssetSlot<TextureAssetData>& Slot = Impl->TextureSlots[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation || Slot.State != AssetLoadState::Ready) {
        return nullptr;
    }
    return Slot.Data;
}

u32 AssetManager::GetTextureRefCount(TextureAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    if (!Handle.IsValid() || Handle.Index >= Impl->TextureSlots.size()) {
        return 0;
    }
    const AssetSlot<TextureAssetData>& Slot = Impl->TextureSlots[Handle.Index];
    return (Slot.Alive && Slot.Generation == Handle.Generation) ? Slot.RefCount : 0u;
}

MaterialAssetHandle AssetManager::RequestMaterialAsync(std::string_view LogicalOrHashKey) {
    if (!IsInitialized() || !Impl->AcceptingRequests.load(std::memory_order_acquire) || LogicalOrHashKey.empty()) {
        return {};
    }

    std::string Key = NormalizeAssetKey(LogicalOrHashKey);
    if (Key.empty()) {
        return {};
    }
    std::string CookedPath;
    MaterialAssetHandle Handle{};

    {
        std::scoped_lock Lock(Impl->TableMutex);
        if (const auto Existing = Impl->MaterialByKey.find(Key); Existing != Impl->MaterialByKey.end()) {
            AssetSlot<MaterialAssetData>& Slot = Impl->MaterialSlots[Existing->second.Index];
            ++Slot.RefCount;
            return Existing->second;
        }

        CookedPath = Impl->ResolveCookedUnlocked(Key);
        if (!CookedPath.empty()) {
            if (const auto ExistingByCooked = Impl->MaterialByKey.find(CookedPath);
                ExistingByCooked != Impl->MaterialByKey.end()) {
                AssetSlot<MaterialAssetData>& Slot = Impl->MaterialSlots[ExistingByCooked->second.Index];
                ++Slot.RefCount;
                Impl->MaterialByKey[Key] = ExistingByCooked->second;
                return ExistingByCooked->second;
            }
        }
        u32 SlotIndex = 0;
        if (!Impl->FreeMaterialIndices.empty()) {
            SlotIndex = Impl->FreeMaterialIndices.back();
            Impl->FreeMaterialIndices.pop_back();
        } else {
            SlotIndex = static_cast<u32>(Impl->MaterialSlots.size());
            Impl->MaterialSlots.emplace_back();
        }

        AssetSlot<MaterialAssetData>& Slot = Impl->MaterialSlots[SlotIndex];
        Slot.Key = Key;
        Slot.RefCount = 1;
        Slot.State = AssetLoadState::Loading;
        Slot.Alive = true;
        Slot.LoadJob = {};
        Slot.Data.reset();

        Handle = MaterialAssetHandle{.Index = SlotIndex, .Generation = Slot.Generation};
        Impl->MaterialByKey[Key] = Handle;
        if (!CookedPath.empty()) {
            Impl->MaterialByKey[CookedPath] = Handle;
        }
    }

    struct MatJobPayload {
        std::string Key;
        std::string CookedPath;
        MaterialAssetHandle Handle;
    };
    auto JobCtx = std::make_shared<MatJobPayload>(MatJobPayload{
        .Key = std::move(Key),
        .CookedPath = std::move(CookedPath),
        .Handle = Handle,
    });

    Impl->PendingAsyncLoads.fetch_add(1, std::memory_order_relaxed);
    platform::VirtualFileSystem* VfsPtr = Impl->Vfs;

    core::JobHandle Job = Impl->Jobs->Dispatch([this, VfsPtr, JobCtx]() {
        auto Parsed = std::make_shared<MaterialAssetData>();
        const bool Ok = ParseMaterialContainerFromVfs(*VfsPtr, JobCtx->Key, JobCtx->CookedPath, *Parsed);

        {
            std::scoped_lock Lock(Impl->TableMutex);
            if (JobCtx->Handle.Index < Impl->MaterialSlots.size()) {
                AssetSlot<MaterialAssetData>& Slot = Impl->MaterialSlots[JobCtx->Handle.Index];
                if (Slot.Alive && Slot.Generation == JobCtx->Handle.Generation) {
                    if (Ok) {
                        const core::Uuid HashUuid = Parsed->ContentHash;
                        Slot.Data = std::move(Parsed);
                        Slot.State = AssetLoadState::Ready;
                        if (HashUuid.IsValid()) {
                            Impl->MaterialByKey.try_emplace(HashUuid.ToString(), JobCtx->Handle);
                        }
                    } else {
                        Slot.State = AssetLoadState::Failed;
                    }
                }
            }
        }

        if (Ok) {
            Impl->CompletedAsyncLoads.fetch_add(1, std::memory_order_relaxed);
        } else {
            Impl->FailedLoads.fetch_add(1, std::memory_order_relaxed);
            PLANA_LOG_WARN(
                "AssetManager",
                "Failed to load material '{}' (cooked='{}')",
                JobCtx->Key,
                JobCtx->CookedPath
            );
        }
        Impl->PendingAsyncLoads.fetch_sub(1, std::memory_order_release);
    });

    {
        std::scoped_lock Lock(Impl->TableMutex);
        if (Handle.Index < Impl->MaterialSlots.size()) {
            AssetSlot<MaterialAssetData>& Slot = Impl->MaterialSlots[Handle.Index];
            if (Slot.Alive && Slot.Generation == Handle.Generation) {
                Slot.LoadJob = Job;
            }
        }
    }
    Impl->TrackJob(Job);
    return Handle;
}

MaterialAssetHandle AssetManager::LoadMaterialSync(std::string_view LogicalOrHashKey) {
    const MaterialAssetHandle Handle = RequestMaterialAsync(LogicalOrHashKey);
    if (!Handle.IsValid()) {
        return {};
    }
    while (GetMaterialState(Handle) == AssetLoadState::Loading) {
        core::JobHandle SlotJob{};
        {
            std::scoped_lock Lock(Impl->TableMutex);
            if (Handle.Index < Impl->MaterialSlots.size()) {
                const AssetSlot<MaterialAssetData>& Slot = Impl->MaterialSlots[Handle.Index];
                if (Slot.Alive && Slot.Generation == Handle.Generation) {
                    SlotJob = Slot.LoadJob;
                }
            }
        }
        if (SlotJob.IsValid()) {
            Impl->Jobs->Wait(SlotJob);
        } else {
            std::this_thread::yield();
        }
    }
    return Handle;
}

MaterialAssetHandle AssetManager::RegisterMemoryMaterial(std::string_view LogicalKey, MaterialAssetData Data) {
    if (!IsInitialized() || !Impl->AcceptingRequests.load(std::memory_order_acquire)) {
        return {};
    }

    const std::string Key = NormalizeAssetKey(LogicalKey);
    if (Key.empty()) {
        return {};
    }
    Data.LogicalPath = Key;
    auto Shared = std::make_shared<const MaterialAssetData>(std::move(Data));

    std::scoped_lock Lock(Impl->TableMutex);
    if (const auto Existing = Impl->MaterialByKey.find(Key); Existing != Impl->MaterialByKey.end()) {
        const u32 ExistingIdx = Existing->second.Index;
        AssetSlot<MaterialAssetData>& Slot = Impl->MaterialSlots[ExistingIdx];
        ++Slot.Generation;
        if (Slot.Generation == 0) {
            Slot.Generation = 1;
        }
        ++Slot.RefCount;
        Slot.LoadJob = {};
        Slot.Data = std::move(Shared);
        Slot.State = AssetLoadState::Ready;
        const MaterialAssetHandle Updated{.Index = ExistingIdx, .Generation = Slot.Generation};
        for (auto& [AliasKey, AliasHandle] : Impl->MaterialByKey) {
            if (AliasHandle.Index == ExistingIdx) {
                AliasHandle = Updated;
            }
        }
        return Updated;
    }

    u32 SlotIndex = 0;
    if (!Impl->FreeMaterialIndices.empty()) {
        SlotIndex = Impl->FreeMaterialIndices.back();
        Impl->FreeMaterialIndices.pop_back();
    } else {
        SlotIndex = static_cast<u32>(Impl->MaterialSlots.size());
        Impl->MaterialSlots.emplace_back();
    }

    AssetSlot<MaterialAssetData>& Slot = Impl->MaterialSlots[SlotIndex];
    Slot.Key = Key;
    Slot.RefCount = 1;
    Slot.State = AssetLoadState::Ready;
    Slot.Alive = true;
    Slot.Data = std::move(Shared);

    const MaterialAssetHandle Handle{.Index = SlotIndex, .Generation = Slot.Generation};
    Impl->MaterialByKey[Key] = Handle;
    return Handle;
}

void AssetManager::RetainMaterial(MaterialAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    if (Handle.IsValid() && Handle.Index < Impl->MaterialSlots.size()) {
        AssetSlot<MaterialAssetData>& Slot = Impl->MaterialSlots[Handle.Index];
        if (Slot.Alive && Slot.Generation == Handle.Generation) {
            ++Slot.RefCount;
        }
    }
}

void AssetManager::ReleaseMaterial(MaterialAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    if (Handle.IsValid() && Handle.Index < Impl->MaterialSlots.size()) {
        AssetSlot<MaterialAssetData>& Slot = Impl->MaterialSlots[Handle.Index];
        if (Slot.Alive && Slot.Generation == Handle.Generation && Slot.RefCount > 0) {
            --Slot.RefCount;
        }
    }
}

AssetLoadState AssetManager::GetMaterialState(MaterialAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    if (!Handle.IsValid() || Handle.Index >= Impl->MaterialSlots.size()) {
        return AssetLoadState::Unloaded;
    }
    const AssetSlot<MaterialAssetData>& Slot = Impl->MaterialSlots[Handle.Index];
    return (Slot.Alive && Slot.Generation == Handle.Generation) ? Slot.State : AssetLoadState::Unloaded;
}

MaterialAssetPtr AssetManager::GetMaterial(MaterialAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    if (!Handle.IsValid() || Handle.Index >= Impl->MaterialSlots.size()) {
        return nullptr;
    }
    const AssetSlot<MaterialAssetData>& Slot = Impl->MaterialSlots[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation || Slot.State != AssetLoadState::Ready) {
        return nullptr;
    }
    return Slot.Data;
}

u32 AssetManager::GetMaterialRefCount(MaterialAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    if (!Handle.IsValid() || Handle.Index >= Impl->MaterialSlots.size()) {
        return 0;
    }
    const AssetSlot<MaterialAssetData>& Slot = Impl->MaterialSlots[Handle.Index];
    return (Slot.Alive && Slot.Generation == Handle.Generation) ? Slot.RefCount : 0u;
}

SkeletonAssetHandle AssetManager::RequestSkeletonAsync(std::string_view LogicalOrHashKey) {
    if (!IsInitialized() || !Impl->AcceptingRequests.load(std::memory_order_acquire)) {
        return {};
    }
    std::string Key = NormalizeAssetKey(LogicalOrHashKey);
    if (Key.empty()) {
        return {};
    }

    SkeletonAssetHandle Handle{};
    std::string CookedPath;
    {
        std::scoped_lock Lock(Impl->TableMutex);
        if (const auto Existing = Impl->SkeletonByKey.find(Key); Existing != Impl->SkeletonByKey.end()) {
            AssetSlot<SkeletonAssetData>& Slot = Impl->SkeletonSlots[Existing->second.Index];
            if (Slot.Alive && Slot.Generation == Existing->second.Generation) {
                ++Slot.RefCount;
                return Existing->second;
            }
        }
        CookedPath = Impl->ResolveCookedUnlocked(Key);
        if (const auto ExistingCooked = Impl->SkeletonByKey.find(CookedPath);
            ExistingCooked != Impl->SkeletonByKey.end()) {
            AssetSlot<SkeletonAssetData>& Slot = Impl->SkeletonSlots[ExistingCooked->second.Index];
            if (Slot.Alive && Slot.Generation == ExistingCooked->second.Generation) {
                ++Slot.RefCount;
                Impl->SkeletonByKey[Key] = ExistingCooked->second;
                return ExistingCooked->second;
            }
        }

        u32 SlotIndex = 0;
        if (!Impl->FreeSkeletonIndices.empty()) {
            SlotIndex = Impl->FreeSkeletonIndices.back();
            Impl->FreeSkeletonIndices.pop_back();
        } else {
            SlotIndex = static_cast<u32>(Impl->SkeletonSlots.size());
            Impl->SkeletonSlots.emplace_back();
        }
        AssetSlot<SkeletonAssetData>& Slot = Impl->SkeletonSlots[SlotIndex];
        Slot.Key = Key;
        Slot.RefCount = 1;
        Slot.State = AssetLoadState::Loading;
        Slot.Alive = true;
        Slot.LoadJob = {};
        Slot.Data.reset();
        Handle = SkeletonAssetHandle{.Index = SlotIndex, .Generation = Slot.Generation};
        Impl->SkeletonByKey[Key] = Handle;
        if (!CookedPath.empty()) {
            Impl->SkeletonByKey[CookedPath] = Handle;
        }
    }

    struct SkelJobPayload {
        std::string Key;
        std::string CookedPath;
        SkeletonAssetHandle Handle;
    };
    auto JobCtx = std::make_shared<SkelJobPayload>(SkelJobPayload{
        .Key = std::move(Key),
        .CookedPath = std::move(CookedPath),
        .Handle = Handle,
    });
    Impl->PendingAsyncLoads.fetch_add(1, std::memory_order_relaxed);
    platform::VirtualFileSystem* VfsPtr = Impl->Vfs;

    core::JobHandle Job = Impl->Jobs->Dispatch([this, VfsPtr, JobCtx]() {
        auto Parsed = std::make_shared<SkeletonAssetData>();
        const bool Ok = ParseSkeletonContainerFromVfs(*VfsPtr, JobCtx->Key, JobCtx->CookedPath, *Parsed);
        {
            std::scoped_lock Lock(Impl->TableMutex);
            if (JobCtx->Handle.Index < Impl->SkeletonSlots.size()) {
                AssetSlot<SkeletonAssetData>& Slot = Impl->SkeletonSlots[JobCtx->Handle.Index];
                if (Slot.Alive && Slot.Generation == JobCtx->Handle.Generation) {
                    if (Ok) {
                        const core::Uuid HashUuid = Parsed->ContentHash;
                        Slot.Data = std::move(Parsed);
                        Slot.State = AssetLoadState::Ready;
                        if (HashUuid.IsValid()) {
                            Impl->SkeletonByKey.try_emplace(HashUuid.ToString(), JobCtx->Handle);
                        }
                    } else {
                        Slot.State = AssetLoadState::Failed;
                    }
                }
            }
        }
        if (Ok) {
            Impl->CompletedAsyncLoads.fetch_add(1, std::memory_order_relaxed);
        } else {
            Impl->FailedLoads.fetch_add(1, std::memory_order_relaxed);
        }
        Impl->PendingAsyncLoads.fetch_sub(1, std::memory_order_release);
    });

    {
        std::scoped_lock Lock(Impl->TableMutex);
        if (Handle.Index < Impl->SkeletonSlots.size()) {
            AssetSlot<SkeletonAssetData>& Slot = Impl->SkeletonSlots[Handle.Index];
            if (Slot.Alive && Slot.Generation == Handle.Generation) {
                Slot.LoadJob = Job;
            }
        }
    }
    Impl->TrackJob(Job);
    return Handle;
}

SkeletonAssetHandle AssetManager::LoadSkeletonSync(std::string_view LogicalOrHashKey) {
    const SkeletonAssetHandle Handle = RequestSkeletonAsync(LogicalOrHashKey);
    if (!Handle.IsValid()) {
        return {};
    }
    while (GetSkeletonState(Handle) == AssetLoadState::Loading) {
        core::JobHandle SlotJob{};
        {
            std::scoped_lock Lock(Impl->TableMutex);
            if (Handle.Index < Impl->SkeletonSlots.size()) {
                const AssetSlot<SkeletonAssetData>& Slot = Impl->SkeletonSlots[Handle.Index];
                if (Slot.Alive && Slot.Generation == Handle.Generation) {
                    SlotJob = Slot.LoadJob;
                }
            }
        }
        if (SlotJob.IsValid()) {
            Impl->Jobs->Wait(SlotJob);
        } else {
            std::this_thread::yield();
        }
    }
    return Handle;
}

SkeletonAssetHandle AssetManager::RegisterMemorySkeleton(std::string_view LogicalKey, SkeletonAssetData Data) {
    if (!IsInitialized() || !Impl->AcceptingRequests.load(std::memory_order_acquire)) {
        return {};
    }
    const std::string Key = NormalizeAssetKey(LogicalKey);
    if (Key.empty()) {
        return {};
    }
    Data.LogicalPath = Key;
    auto Shared = std::make_shared<const SkeletonAssetData>(std::move(Data));

    std::scoped_lock Lock(Impl->TableMutex);
    if (const auto Existing = Impl->SkeletonByKey.find(Key); Existing != Impl->SkeletonByKey.end()) {
        const u32 ExistingIdx = Existing->second.Index;
        AssetSlot<SkeletonAssetData>& Slot = Impl->SkeletonSlots[ExistingIdx];
        ++Slot.Generation;
        if (Slot.Generation == 0) {
            Slot.Generation = 1;
        }
        ++Slot.RefCount;
        Slot.LoadJob = {};
        Slot.Data = std::move(Shared);
        Slot.State = AssetLoadState::Ready;
        const SkeletonAssetHandle Updated{.Index = ExistingIdx, .Generation = Slot.Generation};
        for (auto& [AliasKey, AliasHandle] : Impl->SkeletonByKey) {
            if (AliasHandle.Index == ExistingIdx) {
                AliasHandle = Updated;
            }
        }
        return Updated;
    }

    u32 SlotIndex = 0;
    if (!Impl->FreeSkeletonIndices.empty()) {
        SlotIndex = Impl->FreeSkeletonIndices.back();
        Impl->FreeSkeletonIndices.pop_back();
    } else {
        SlotIndex = static_cast<u32>(Impl->SkeletonSlots.size());
        Impl->SkeletonSlots.emplace_back();
    }
    AssetSlot<SkeletonAssetData>& Slot = Impl->SkeletonSlots[SlotIndex];
    Slot.Key = Key;
    Slot.RefCount = 1;
    Slot.State = AssetLoadState::Ready;
    Slot.Alive = true;
    Slot.Data = std::move(Shared);
    const SkeletonAssetHandle Handle{.Index = SlotIndex, .Generation = Slot.Generation};
    Impl->SkeletonByKey[Key] = Handle;
    return Handle;
}

void AssetManager::RetainSkeleton(SkeletonAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    if (Handle.IsValid() && Handle.Index < Impl->SkeletonSlots.size()) {
        AssetSlot<SkeletonAssetData>& Slot = Impl->SkeletonSlots[Handle.Index];
        if (Slot.Alive && Slot.Generation == Handle.Generation) {
            ++Slot.RefCount;
        }
    }
}

void AssetManager::ReleaseSkeleton(SkeletonAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    if (Handle.IsValid() && Handle.Index < Impl->SkeletonSlots.size()) {
        AssetSlot<SkeletonAssetData>& Slot = Impl->SkeletonSlots[Handle.Index];
        if (Slot.Alive && Slot.Generation == Handle.Generation && Slot.RefCount > 0) {
            --Slot.RefCount;
        }
    }
}

AssetLoadState AssetManager::GetSkeletonState(SkeletonAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    if (!Handle.IsValid() || Handle.Index >= Impl->SkeletonSlots.size()) {
        return AssetLoadState::Unloaded;
    }
    const AssetSlot<SkeletonAssetData>& Slot = Impl->SkeletonSlots[Handle.Index];
    return (Slot.Alive && Slot.Generation == Handle.Generation) ? Slot.State : AssetLoadState::Unloaded;
}

SkeletonAssetPtr AssetManager::GetSkeleton(SkeletonAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    if (!Handle.IsValid() || Handle.Index >= Impl->SkeletonSlots.size()) {
        return nullptr;
    }
    const AssetSlot<SkeletonAssetData>& Slot = Impl->SkeletonSlots[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation || Slot.State != AssetLoadState::Ready) {
        return nullptr;
    }
    return Slot.Data;
}

u32 AssetManager::GetSkeletonRefCount(SkeletonAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    if (!Handle.IsValid() || Handle.Index >= Impl->SkeletonSlots.size()) {
        return 0;
    }
    const AssetSlot<SkeletonAssetData>& Slot = Impl->SkeletonSlots[Handle.Index];
    return (Slot.Alive && Slot.Generation == Handle.Generation) ? Slot.RefCount : 0u;
}

AnimationAssetHandle AssetManager::RequestAnimationAsync(std::string_view LogicalOrHashKey) {
    if (!IsInitialized() || !Impl->AcceptingRequests.load(std::memory_order_acquire)) {
        return {};
    }
    std::string Key = NormalizeAssetKey(LogicalOrHashKey);
    if (Key.empty()) {
        return {};
    }

    AnimationAssetHandle Handle{};
    std::string CookedPath;
    {
        std::scoped_lock Lock(Impl->TableMutex);
        if (const auto Existing = Impl->AnimationByKey.find(Key); Existing != Impl->AnimationByKey.end()) {
            AssetSlot<AnimationAssetData>& Slot = Impl->AnimationSlots[Existing->second.Index];
            if (Slot.Alive && Slot.Generation == Existing->second.Generation) {
                ++Slot.RefCount;
                return Existing->second;
            }
        }
        CookedPath = Impl->ResolveCookedUnlocked(Key);
        if (const auto ExistingCooked = Impl->AnimationByKey.find(CookedPath);
            ExistingCooked != Impl->AnimationByKey.end()) {
            AssetSlot<AnimationAssetData>& Slot = Impl->AnimationSlots[ExistingCooked->second.Index];
            if (Slot.Alive && Slot.Generation == ExistingCooked->second.Generation) {
                ++Slot.RefCount;
                Impl->AnimationByKey[Key] = ExistingCooked->second;
                return ExistingCooked->second;
            }
        }

        u32 SlotIndex = 0;
        if (!Impl->FreeAnimationIndices.empty()) {
            SlotIndex = Impl->FreeAnimationIndices.back();
            Impl->FreeAnimationIndices.pop_back();
        } else {
            SlotIndex = static_cast<u32>(Impl->AnimationSlots.size());
            Impl->AnimationSlots.emplace_back();
        }
        AssetSlot<AnimationAssetData>& Slot = Impl->AnimationSlots[SlotIndex];
        Slot.Key = Key;
        Slot.RefCount = 1;
        Slot.State = AssetLoadState::Loading;
        Slot.Alive = true;
        Slot.LoadJob = {};
        Slot.Data.reset();
        Handle = AnimationAssetHandle{.Index = SlotIndex, .Generation = Slot.Generation};
        Impl->AnimationByKey[Key] = Handle;
        if (!CookedPath.empty()) {
            Impl->AnimationByKey[CookedPath] = Handle;
        }
    }

    struct AnimJobPayload {
        std::string Key;
        std::string CookedPath;
        AnimationAssetHandle Handle;
    };
    auto JobCtx = std::make_shared<AnimJobPayload>(AnimJobPayload{
        .Key = std::move(Key),
        .CookedPath = std::move(CookedPath),
        .Handle = Handle,
    });
    Impl->PendingAsyncLoads.fetch_add(1, std::memory_order_relaxed);
    platform::VirtualFileSystem* VfsPtr = Impl->Vfs;

    core::JobHandle Job = Impl->Jobs->Dispatch([this, VfsPtr, JobCtx]() {
        auto Parsed = std::make_shared<AnimationAssetData>();
        const bool Ok = ParseAnimationContainerFromVfs(*VfsPtr, JobCtx->Key, JobCtx->CookedPath, *Parsed);
        {
            std::scoped_lock Lock(Impl->TableMutex);
            if (JobCtx->Handle.Index < Impl->AnimationSlots.size()) {
                AssetSlot<AnimationAssetData>& Slot = Impl->AnimationSlots[JobCtx->Handle.Index];
                if (Slot.Alive && Slot.Generation == JobCtx->Handle.Generation) {
                    if (Ok) {
                        const core::Uuid HashUuid = Parsed->ContentHash;
                        Slot.Data = std::move(Parsed);
                        Slot.State = AssetLoadState::Ready;
                        if (HashUuid.IsValid()) {
                            Impl->AnimationByKey.try_emplace(HashUuid.ToString(), JobCtx->Handle);
                        }
                    } else {
                        Slot.State = AssetLoadState::Failed;
                    }
                }
            }
        }
        if (Ok) {
            Impl->CompletedAsyncLoads.fetch_add(1, std::memory_order_relaxed);
        } else {
            Impl->FailedLoads.fetch_add(1, std::memory_order_relaxed);
        }
        Impl->PendingAsyncLoads.fetch_sub(1, std::memory_order_release);
    });

    {
        std::scoped_lock Lock(Impl->TableMutex);
        if (Handle.Index < Impl->AnimationSlots.size()) {
            AssetSlot<AnimationAssetData>& Slot = Impl->AnimationSlots[Handle.Index];
            if (Slot.Alive && Slot.Generation == Handle.Generation) {
                Slot.LoadJob = Job;
            }
        }
    }
    Impl->TrackJob(Job);
    return Handle;
}

AnimationAssetHandle AssetManager::LoadAnimationSync(std::string_view LogicalOrHashKey) {
    const AnimationAssetHandle Handle = RequestAnimationAsync(LogicalOrHashKey);
    if (!Handle.IsValid()) {
        return {};
    }
    while (GetAnimationState(Handle) == AssetLoadState::Loading) {
        core::JobHandle SlotJob{};
        {
            std::scoped_lock Lock(Impl->TableMutex);
            if (Handle.Index < Impl->AnimationSlots.size()) {
                const AssetSlot<AnimationAssetData>& Slot = Impl->AnimationSlots[Handle.Index];
                if (Slot.Alive && Slot.Generation == Handle.Generation) {
                    SlotJob = Slot.LoadJob;
                }
            }
        }
        if (SlotJob.IsValid()) {
            Impl->Jobs->Wait(SlotJob);
        } else {
            std::this_thread::yield();
        }
    }
    return Handle;
}

AnimationAssetHandle AssetManager::RegisterMemoryAnimation(std::string_view LogicalKey, AnimationAssetData Data) {
    if (!IsInitialized() || !Impl->AcceptingRequests.load(std::memory_order_acquire)) {
        return {};
    }
    const std::string Key = NormalizeAssetKey(LogicalKey);
    if (Key.empty()) {
        return {};
    }
    Data.LogicalPath = Key;
    auto Shared = std::make_shared<const AnimationAssetData>(std::move(Data));

    std::scoped_lock Lock(Impl->TableMutex);
    if (const auto Existing = Impl->AnimationByKey.find(Key); Existing != Impl->AnimationByKey.end()) {
        const u32 ExistingIdx = Existing->second.Index;
        AssetSlot<AnimationAssetData>& Slot = Impl->AnimationSlots[ExistingIdx];
        ++Slot.Generation;
        if (Slot.Generation == 0) {
            Slot.Generation = 1;
        }
        ++Slot.RefCount;
        Slot.LoadJob = {};
        Slot.Data = std::move(Shared);
        Slot.State = AssetLoadState::Ready;
        const AnimationAssetHandle Updated{.Index = ExistingIdx, .Generation = Slot.Generation};
        for (auto& [AliasKey, AliasHandle] : Impl->AnimationByKey) {
            if (AliasHandle.Index == ExistingIdx) {
                AliasHandle = Updated;
            }
        }
        return Updated;
    }

    u32 SlotIndex = 0;
    if (!Impl->FreeAnimationIndices.empty()) {
        SlotIndex = Impl->FreeAnimationIndices.back();
        Impl->FreeAnimationIndices.pop_back();
    } else {
        SlotIndex = static_cast<u32>(Impl->AnimationSlots.size());
        Impl->AnimationSlots.emplace_back();
    }
    AssetSlot<AnimationAssetData>& Slot = Impl->AnimationSlots[SlotIndex];
    Slot.Key = Key;
    Slot.RefCount = 1;
    Slot.State = AssetLoadState::Ready;
    Slot.Alive = true;
    Slot.Data = std::move(Shared);
    const AnimationAssetHandle Handle{.Index = SlotIndex, .Generation = Slot.Generation};
    Impl->AnimationByKey[Key] = Handle;
    return Handle;
}

void AssetManager::RetainAnimation(AnimationAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    if (Handle.IsValid() && Handle.Index < Impl->AnimationSlots.size()) {
        AssetSlot<AnimationAssetData>& Slot = Impl->AnimationSlots[Handle.Index];
        if (Slot.Alive && Slot.Generation == Handle.Generation) {
            ++Slot.RefCount;
        }
    }
}

void AssetManager::ReleaseAnimation(AnimationAssetHandle Handle) {
    std::scoped_lock Lock(Impl->TableMutex);
    if (Handle.IsValid() && Handle.Index < Impl->AnimationSlots.size()) {
        AssetSlot<AnimationAssetData>& Slot = Impl->AnimationSlots[Handle.Index];
        if (Slot.Alive && Slot.Generation == Handle.Generation && Slot.RefCount > 0) {
            --Slot.RefCount;
        }
    }
}

AssetLoadState AssetManager::GetAnimationState(AnimationAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    if (!Handle.IsValid() || Handle.Index >= Impl->AnimationSlots.size()) {
        return AssetLoadState::Unloaded;
    }
    const AssetSlot<AnimationAssetData>& Slot = Impl->AnimationSlots[Handle.Index];
    return (Slot.Alive && Slot.Generation == Handle.Generation) ? Slot.State : AssetLoadState::Unloaded;
}

AnimationAssetPtr AssetManager::GetAnimation(AnimationAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    if (!Handle.IsValid() || Handle.Index >= Impl->AnimationSlots.size()) {
        return nullptr;
    }
    const AssetSlot<AnimationAssetData>& Slot = Impl->AnimationSlots[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation || Slot.State != AssetLoadState::Ready) {
        return nullptr;
    }
    return Slot.Data;
}

u32 AssetManager::GetAnimationRefCount(AnimationAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    if (!Handle.IsValid() || Handle.Index >= Impl->AnimationSlots.size()) {
        return 0;
    }
    const AssetSlot<AnimationAssetData>& Slot = Impl->AnimationSlots[Handle.Index];
    return (Slot.Alive && Slot.Generation == Handle.Generation) ? Slot.RefCount : 0u;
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
    while (Impl->PendingAsyncLoads.load(std::memory_order_acquire) > 0) {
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
    u32 Evicted = 0;

    auto EvictSlots = [&]<typename DataType, typename HandleType>(
                          std::vector<AssetSlot<DataType>>& Slots,
                          std::vector<u32>& FreeList,
                          std::unordered_map<std::string, HandleType>& KeyMap
                      ) {
        for (u32 Index = 0; Index < static_cast<u32>(Slots.size()); ++Index) {
            AssetSlot<DataType>& Slot = Slots[Index];
            if (!Slot.Alive || Slot.RefCount > 0 || Slot.State == AssetLoadState::Loading) {
                continue;
            }
            std::erase_if(KeyMap, [&](const auto& Pair) {
                return Pair.second.Index == Index;
            });
            Slot.Data.reset();
            Slot.Key.clear();
            Slot.State = AssetLoadState::Unloaded;
            Slot.Alive = false;
            ++Slot.Generation;
            if (Slot.Generation == 0) {
                Slot.Generation = 1;
            }
            FreeList.push_back(Index);
            ++Evicted;
        }
    };

    EvictSlots(Impl->MeshSlots, Impl->FreeMeshIndices, Impl->MeshByKey);
    EvictSlots(Impl->TextureSlots, Impl->FreeTextureIndices, Impl->TextureByKey);
    EvictSlots(Impl->MaterialSlots, Impl->FreeMaterialIndices, Impl->MaterialByKey);
    EvictSlots(Impl->SkeletonSlots, Impl->FreeSkeletonIndices, Impl->SkeletonByKey);
    EvictSlots(Impl->AnimationSlots, Impl->FreeAnimationIndices, Impl->AnimationByKey);
    return Evicted;
}

u32 AssetManager::GetPendingAsyncCount() const noexcept {
    return Impl ? Impl->PendingAsyncLoads.load(std::memory_order_acquire) : 0u;
}

nlohmann::json AssetManager::Inspect() const {
    if (!Impl) {
        return nlohmann::json{{"subsystem", "plana::asset::AssetManager"}, {"initialized", false}};
    }

    std::scoped_lock Lock(Impl->TableMutex);
    u32 AliveMeshes = 0;
    for (const auto& Slot : Impl->MeshSlots) {
        if (Slot.Alive) {
            ++AliveMeshes;
        }
    }
    u32 AliveTextures = 0;
    for (const auto& Slot : Impl->TextureSlots) {
        if (Slot.Alive) {
            ++AliveTextures;
        }
    }
    u32 AliveMaterials = 0;
    for (const auto& Slot : Impl->MaterialSlots) {
        if (Slot.Alive) {
            ++AliveMaterials;
        }
    }
    u32 AliveSkeletons = 0;
    for (const auto& Slot : Impl->SkeletonSlots) {
        if (Slot.Alive) {
            ++AliveSkeletons;
        }
    }
    u32 AliveAnimations = 0;
    for (const auto& Slot : Impl->AnimationSlots) {
        if (Slot.Alive) {
            ++AliveAnimations;
        }
    }

    return nlohmann::json{
        {"subsystem", "plana::asset::AssetManager"},
        {"initialized", Impl->Initialized.load(std::memory_order_acquire)},
        {"manifest_routes", Impl->LogicalToCookedPath.size()},
        {"model_prefabs", Impl->ModelPrefabs.size()},
        {"alive_meshes", AliveMeshes},
        {"alive_textures", AliveTextures},
        {"alive_materials", AliveMaterials},
        {"alive_skeletons", AliveSkeletons},
        {"alive_animations", AliveAnimations},
        {"pending_async_loads", Impl->PendingAsyncLoads.load(std::memory_order_relaxed)},
        {"completed_async_loads", Impl->CompletedAsyncLoads.load(std::memory_order_relaxed)},
        {"failed_loads", Impl->FailedLoads.load(std::memory_order_relaxed)},
    };
}

namespace {

void RetainTypedHandle(AssetManager& Manager, MeshAssetHandle Handle) {
    Manager.RetainMesh(Handle);
}
void RetainTypedHandle(AssetManager& Manager, TextureAssetHandle Handle) {
    Manager.RetainTexture(Handle);
}
void RetainTypedHandle(AssetManager& Manager, MaterialAssetHandle Handle) {
    Manager.RetainMaterial(Handle);
}
void RetainTypedHandle(AssetManager& Manager, SkeletonAssetHandle Handle) {
    Manager.RetainSkeleton(Handle);
}
void RetainTypedHandle(AssetManager& Manager, AnimationAssetHandle Handle) {
    Manager.RetainAnimation(Handle);
}

void ReleaseTypedHandle(AssetManager& Manager, MeshAssetHandle Handle) {
    Manager.ReleaseMesh(Handle);
}
void ReleaseTypedHandle(AssetManager& Manager, TextureAssetHandle Handle) {
    Manager.ReleaseTexture(Handle);
}
void ReleaseTypedHandle(AssetManager& Manager, MaterialAssetHandle Handle) {
    Manager.ReleaseMaterial(Handle);
}
void ReleaseTypedHandle(AssetManager& Manager, SkeletonAssetHandle Handle) {
    Manager.ReleaseSkeleton(Handle);
}
void ReleaseTypedHandle(AssetManager& Manager, AnimationAssetHandle Handle) {
    Manager.ReleaseAnimation(Handle);
}

}  // namespace

template <typename HandleType>
AssetLease<HandleType>::AssetLease(const AssetLease& Other)
    : ManagerToken(Other.ManagerToken)
    , Handle(Other.Handle) {
    if (Handle.IsValid()) {
        if (const std::shared_ptr<AssetManager*> Locked = ManagerToken.lock(); Locked && *Locked != nullptr) {
            RetainTypedHandle(**Locked, Handle);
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
            if (const std::shared_ptr<AssetManager*> Locked = ManagerToken.lock(); Locked && *Locked != nullptr) {
                ReleaseTypedHandle(**Locked, Handle);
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

MeshLease AssetManager::AdoptLease(MeshAssetHandle Handle) noexcept {
    if (!IsInitialized() || !Handle.IsValid()) {
        return {};
    }
    return {Impl->LeaseToken, Handle};
}

TextureLease AssetManager::AdoptLease(TextureAssetHandle Handle) noexcept {
    if (!IsInitialized() || !Handle.IsValid()) {
        return {};
    }
    return {Impl->LeaseToken, Handle};
}

MaterialLease AssetManager::AdoptLease(MaterialAssetHandle Handle) noexcept {
    if (!IsInitialized() || !Handle.IsValid()) {
        return {};
    }
    return {Impl->LeaseToken, Handle};
}

SkeletonLease AssetManager::AdoptLease(SkeletonAssetHandle Handle) noexcept {
    if (!IsInitialized() || !Handle.IsValid()) {
        return {};
    }
    return {Impl->LeaseToken, Handle};
}

AnimationLease AssetManager::AdoptLease(AnimationAssetHandle Handle) noexcept {
    if (!IsInitialized() || !Handle.IsValid()) {
        return {};
    }
    return {Impl->LeaseToken, Handle};
}

}  // namespace plana::asset
