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

bool ReadContainerHeaderAndDirectory(const platform::VirtualFileSystem& Vfs,
                                     std::string_view CookedPath, AssetContainerHeader& OutHeader,
                                     std::vector<AssetChunkEntry>& OutChunks) {
    u64 ActualFileBytes = 0;
    if (!Vfs.GetFileSize(CookedPath, ActualFileBytes) ||
        ActualFileBytes < sizeof(AssetContainerHeader)) {
        return false;
    }

    // Stage 1: Read fixed 64-byte container header via VFS::ReadRange.
    std::array<u8, sizeof(AssetContainerHeader)> HeaderBuf{};
    usize BytesRead = 0;
    if (!Vfs.ReadRange(CookedPath, 0, HeaderBuf.size(), HeaderBuf, BytesRead) ||
        BytesRead != HeaderBuf.size()) {
        return false;
    }

    AssetContainerHeader Probe{};
    std::memcpy(&Probe, HeaderBuf.data(), sizeof(AssetContainerHeader));
    if (Probe.Magic != AssetContainerMagic || Probe.SchemaVersion != AssetSchemaVersion ||
        Probe.ChunkCount > 4096u || Probe.TotalFileBytes > ActualFileBytes) {
        return false;
    }

    // Stage 2: Read exact header + chunk directory prefix via VFS::ReadRange.
    const usize PrefixSize = sizeof(AssetContainerHeader) +
                             static_cast<usize>(Probe.ChunkCount) * sizeof(AssetChunkEntry);
    if (PrefixSize > ActualFileBytes) {
        return false;
    }
    std::vector<u8> PrefixBytes(PrefixSize);
    if (!Vfs.ReadRange(CookedPath, 0, PrefixSize, PrefixBytes, BytesRead) ||
        BytesRead != PrefixSize) {
        return false;
    }

    return ParseAssetContainerDirectory(PrefixBytes, OutHeader, OutChunks) &&
           OutHeader.TotalFileBytes <= ActualFileBytes;
}

bool ReadSingleChunkRange(const platform::VirtualFileSystem& Vfs, std::string_view CookedPath,
                          const AssetChunkEntry& Entry, std::vector<u8>& OutPayload) {
    OutPayload.assign(static_cast<usize>(Entry.SizeBytes), 0u);
    if (Entry.SizeBytes == 0) {
        return true;
    }
    usize BytesRead = 0;
    return Vfs.ReadRange(CookedPath, Entry.OffsetBytes, static_cast<usize>(Entry.SizeBytes),
                         OutPayload, BytesRead) &&
           BytesRead == static_cast<usize>(Entry.SizeBytes);
}

bool ParseMeshContainerFromVfs(const platform::VirtualFileSystem& Vfs, std::string_view LogicalKey,
                               std::string_view CookedPath, MeshAssetData& OutMesh) {
    PLANA_PROFILE_SCOPE("Asset::ParseMeshContainer");
    AssetContainerHeader Header{};
    std::vector<AssetChunkEntry> Chunks;
    if (!ReadContainerHeaderAndDirectory(Vfs, CookedPath, Header, Chunks) ||
        Header.Kind != AssetKind::Mesh) {
        return false;
    }

    const AssetChunkEntry* MeshHdrChunk = FindChunkEntry(Chunks, ChunkMeshHeader);
    const AssetChunkEntry* SubmeshChunk = FindChunkEntry(Chunks, ChunkSubmeshTable);
    const AssetChunkEntry* VtxBaseChunk = FindChunkEntry(Chunks, ChunkVertexBase);
    const AssetChunkEntry* IndexChunk = FindChunkEntry(Chunks, ChunkIndexU32);
    if (MeshHdrChunk == nullptr || SubmeshChunk == nullptr || VtxBaseChunk == nullptr ||
        IndexChunk == nullptr) {
        return false;
    }

    std::vector<u8> HdrBytes;
    if (!ReadSingleChunkRange(Vfs, CookedPath, *MeshHdrChunk, HdrBytes) ||
        HdrBytes.size() != sizeof(MeshHeaderBinaryDesc)) {
        return false;
    }

    MeshHeaderBinaryDesc MeshHdr{};
    std::memcpy(&MeshHdr, HdrBytes.data(), sizeof(MeshHeaderBinaryDesc));

    if (SubmeshChunk->SizeBytes !=
            static_cast<u64>(MeshHdr.SubmeshCount) * sizeof(SubmeshBinaryDesc) ||
        VtxBaseChunk->SizeBytes !=
            static_cast<u64>(MeshHdr.TotalVertexCount) * sizeof(PbrStaticVertex) ||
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
            ExtraChunk->SizeBytes !=
                static_cast<u64>(MeshHdr.TotalVertexCount) * sizeof(ExtraMeshVertex)) {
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

    if (const AssetChunkEntry* MatRefChunk = FindChunkEntry(Chunks, ChunkMaterialRefTable);
        MatRefChunk != nullptr && MatRefChunk->SizeBytes > 0) {
        std::vector<u8> MatJsonBytes;
        if (ReadSingleChunkRange(Vfs, CookedPath, *MatRefChunk, MatJsonBytes)) {
            const std::string JsonText(reinterpret_cast<const char*>(MatJsonBytes.data()),
                                       MatJsonBytes.size());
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

bool ParseTextureContainerFromVfs(const platform::VirtualFileSystem& Vfs,
                                  std::string_view LogicalKey, std::string_view CookedPath,
                                  TextureAssetData& OutTex) {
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
    if (TexHdr.Width == 0 || TexHdr.Width > 65535u || TexHdr.Height == 0 ||
        TexHdr.Height > 65535u || TexHdr.MipLevels == 0 || TexHdr.MipLevels > 32u ||
        TexHdr.ArrayLayers == 0 || TexHdr.ArrayLayers > 2048u || BytesPerPixel == 0) {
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
        if ((MipWidth != 0u && MipWidth != ExpectedW) ||
            (MipHeight != 0u && MipHeight != ExpectedH)) {
            return false;
        }

        TextureMipPayload Subresource{};
        Subresource.MipLevel = MipLevel;
        Subresource.ArrayLayer = ArrayLayer;
        Subresource.Width = ExpectedW;
        Subresource.Height = ExpectedH;
        const u64 ExpectedBytes = static_cast<u64>(Subresource.Width) *
                                  static_cast<u64>(Subresource.Height) * BytesPerPixel;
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

bool ParseMaterialContainerFromVfs(const platform::VirtualFileSystem& Vfs,
                                   std::string_view LogicalKey, std::string_view CookedPath,
                                   MaterialAssetData& OutMat) {
    PLANA_PROFILE_SCOPE("Asset::ParseMaterialContainer");
    AssetContainerHeader Header{};
    std::vector<AssetChunkEntry> Chunks;
    if (!ReadContainerHeaderAndDirectory(Vfs, CookedPath, Header, Chunks) ||
        Header.Kind != AssetKind::Material) {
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

    if (const AssetChunkEntry* MetaChunk = FindChunkEntry(Chunks, ChunkJsonMetadata);
        MetaChunk != nullptr && MetaChunk->SizeBytes > 0) {
        std::vector<u8> MetaBytes;
        if (ReadSingleChunkRange(Vfs, CookedPath, *MetaChunk, MetaBytes)) {
            const std::string MetaText(reinterpret_cast<const char*>(MetaBytes.data()),
                                       MetaBytes.size());
            const nlohmann::json MetaJson = nlohmann::json::parse(MetaText, nullptr, false);
            if (MetaJson.is_object()) {
                OutMat.AlbedoTexturePath = MetaJson.value("albedo_path", OutMat.AlbedoTexturePath);
                OutMat.NormalTexturePath = MetaJson.value("normal_path", OutMat.NormalTexturePath);
                OutMat.OrmTexturePath = MetaJson.value("orm_path", OutMat.OrmTexturePath);
                OutMat.EmissiveTexturePath =
                    MetaJson.value("emissive_path", OutMat.EmissiveTexturePath);
                OutMat.CustomTexturePath = MetaJson.value("custom_path", OutMat.CustomTexturePath);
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

    mutable std::mutex TableMutex;

    std::unordered_map<std::string, std::string> LogicalToCookedPath;
    std::unordered_map<std::string, CookedModelEntry> ModelPrefabs;

    std::vector<AssetSlot<MeshAssetData>> MeshSlots;
    std::vector<u32> FreeMeshIndices;
    std::unordered_map<std::string, MeshAssetHandle> MeshByKey;

    std::vector<AssetSlot<TextureAssetData>> TextureSlots;
    std::vector<u32> FreeTextureIndices;
    std::unordered_map<std::string, TextureAssetHandle> TextureByKey;

    std::vector<AssetSlot<MaterialAssetData>> MaterialSlots;
    std::vector<u32> FreeMaterialIndices;
    std::unordered_map<std::string, MaterialAssetHandle> MaterialByKey;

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
        std::erase_if(ActiveJobs, [](const core::JobHandle& Item) { return Item.IsComplete(); });
        ActiveJobs.push_back(std::move(Handle));
    }

    [[nodiscard]] std::string ResolveCookedUnlocked(std::string_view RawKey) const {
        std::string CleanKey = NormalizeAssetKey(RawKey);
        if (CleanKey.empty()) {
            return {};
        }

        if (const auto Found = LogicalToCookedPath.find(CleanKey);
            Found != LogicalToCookedPath.end()) {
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

AssetManager::AssetManager() : Impl(std::make_unique<ImplState>()) {}

AssetManager::~AssetManager() {
    try {
        Shutdown();
    } catch (...) {
        std::fputs("[ERROR][AssetManager] Exception during destructor Shutdown\n", stderr);
    }
}

bool AssetManager::Initialize(platform::VirtualFileSystem& InVfs, core::JobSystem& InJobs,
                              std::string_view ManifestLogicalPath) {
    if (Impl->Initialized.load(std::memory_order_acquire)) {
        return true;
    }
    Impl->Vfs = &InVfs;
    Impl->Jobs = &InJobs;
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
        Impl->MeshSlots.clear();
        Impl->FreeMeshIndices.clear();
        Impl->MeshByKey.clear();
        Impl->TextureSlots.clear();
        Impl->FreeTextureIndices.clear();
        Impl->TextureByKey.clear();
        Impl->MaterialSlots.clear();
        Impl->FreeMaterialIndices.clear();
        Impl->MaterialByKey.clear();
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
            } else if (Value.is_object() && Value.contains("cooked_path") &&
                       Value["cooked_path"].is_string()) {
                const std::string Cooked =
                    NormalizeAssetKey(Value["cooked_path"].get<std::string>());
                NewRoutes[NormKey] = Cooked;
                if (Value.contains("content_hash") && Value["content_hash"].is_string()) {
                    NewRoutes[NormalizeAssetKey(Value["content_hash"].get<std::string>())] = Cooked;
                }
            }
        }
    }

    if (Root.contains("models") && Root["models"].is_object()) {
        for (const auto& [ModelKey, ModelVal] : Root["models"].items()) {
            if (!ModelVal.is_object() || !ModelVal.contains("nodes") ||
                !ModelVal["nodes"].is_array()) {
                continue;
            }
            CookedModelEntry Entry{};
            Entry.SourceLogicalPath = NormalizeAssetKey(ModelKey);
            for (const auto& NodeJson : ModelVal["nodes"]) {
                if (!NodeJson.is_object()) {
                    continue;
                }
                CookedModelNodeDesc Node{};
                Node.Name = NodeJson.value("name", std::string{});
                Node.MeshLogicalPath = NormalizeAssetKey(NodeJson.value("mesh", std::string{}));
                if (NodeJson.contains("materials") && NodeJson["materials"].is_array()) {
                    for (const auto& MatItem : NodeJson["materials"]) {
                        if (MatItem.is_string()) {
                            Node.MaterialSlotPaths.push_back(
                                NormalizeAssetKey(MatItem.get<std::string>()));
                        }
                    }
                }
                if (NodeJson.contains("matrix") && NodeJson["matrix"].is_array() &&
                    NodeJson["matrix"].size() == 16) {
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

        // Purge any previously Failed slots so newly cooked assets automatically retry on demand.
        auto PurgeFailedSlots = [&]<typename DataType, typename HandleType>(
                                    std::vector<AssetSlot<DataType>>& Slots,
                                    std::vector<u32>& FreeList,
                                    std::unordered_map<std::string, HandleType>& KeyMap) {
            for (u32 Index = 0; Index < static_cast<u32>(Slots.size()); ++Index) {
                AssetSlot<DataType>& Slot = Slots[Index];
                if (!Slot.Alive || Slot.State != AssetLoadState::Failed) {
                    continue;
                }
                std::erase_if(KeyMap, [&](const auto& Pair) { return Pair.second.Index == Index; });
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
    }

    return true;
}

core::JobHandle AssetManager::ReadChunkAsync(
    std::string_view LogicalOrPhysicalPath, u64 OffsetBytes, usize SizeBytes,
    std::function<void(ChunkReadResult&&)> CompletionCallback) {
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

MeshAssetHandle AssetManager::RequestMeshAsync(std::string_view LogicalOrHashKey) {
    if (!IsInitialized() || !Impl->AcceptingRequests.load(std::memory_order_acquire) ||
        LogicalOrHashKey.empty()) {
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
        const bool Ok =
            ParseMeshContainerFromVfs(*VfsPtr, JobCtx->Key, JobCtx->CookedPath, *Parsed);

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
            PLANA_LOG_WARN("AssetManager", "Failed to load mesh '{}' (cooked='{}')", JobCtx->Key,
                           JobCtx->CookedPath);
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
    return (Slot.Alive && Slot.Generation == Handle.Generation) ? Slot.State
                                                                : AssetLoadState::Unloaded;
}

MeshAssetPtr AssetManager::GetMesh(MeshAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    if (!Handle.IsValid() || Handle.Index >= Impl->MeshSlots.size()) {
        return nullptr;
    }
    const AssetSlot<MeshAssetData>& Slot = Impl->MeshSlots[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation ||
        Slot.State != AssetLoadState::Ready) {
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
    if (!IsInitialized() || !Impl->AcceptingRequests.load(std::memory_order_acquire) ||
        LogicalOrHashKey.empty()) {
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
        if (const auto Existing = Impl->TextureByKey.find(Key);
            Existing != Impl->TextureByKey.end()) {
            AssetSlot<TextureAssetData>& Slot = Impl->TextureSlots[Existing->second.Index];
            ++Slot.RefCount;
            return Existing->second;
        }

        CookedPath = Impl->ResolveCookedUnlocked(Key);
        if (!CookedPath.empty()) {
            if (const auto ExistingByCooked = Impl->TextureByKey.find(CookedPath);
                ExistingByCooked != Impl->TextureByKey.end()) {
                AssetSlot<TextureAssetData>& Slot =
                    Impl->TextureSlots[ExistingByCooked->second.Index];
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
        const bool Ok =
            ParseTextureContainerFromVfs(*VfsPtr, JobCtx->Key, JobCtx->CookedPath, *Parsed);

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
            PLANA_LOG_WARN("AssetManager", "Failed to load texture '{}' (cooked='{}')", JobCtx->Key,
                           JobCtx->CookedPath);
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

TextureAssetHandle AssetManager::RegisterMemoryTexture(std::string_view LogicalKey,
                                                       TextureAssetData Data) {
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
    return (Slot.Alive && Slot.Generation == Handle.Generation) ? Slot.State
                                                                : AssetLoadState::Unloaded;
}

TextureAssetPtr AssetManager::GetTexture(TextureAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    if (!Handle.IsValid() || Handle.Index >= Impl->TextureSlots.size()) {
        return nullptr;
    }
    const AssetSlot<TextureAssetData>& Slot = Impl->TextureSlots[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation ||
        Slot.State != AssetLoadState::Ready) {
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
    if (!IsInitialized() || !Impl->AcceptingRequests.load(std::memory_order_acquire) ||
        LogicalOrHashKey.empty()) {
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
        if (const auto Existing = Impl->MaterialByKey.find(Key);
            Existing != Impl->MaterialByKey.end()) {
            AssetSlot<MaterialAssetData>& Slot = Impl->MaterialSlots[Existing->second.Index];
            ++Slot.RefCount;
            return Existing->second;
        }

        CookedPath = Impl->ResolveCookedUnlocked(Key);
        if (!CookedPath.empty()) {
            if (const auto ExistingByCooked = Impl->MaterialByKey.find(CookedPath);
                ExistingByCooked != Impl->MaterialByKey.end()) {
                AssetSlot<MaterialAssetData>& Slot =
                    Impl->MaterialSlots[ExistingByCooked->second.Index];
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
        const bool Ok =
            ParseMaterialContainerFromVfs(*VfsPtr, JobCtx->Key, JobCtx->CookedPath, *Parsed);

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
            PLANA_LOG_WARN("AssetManager", "Failed to load material '{}' (cooked='{}')",
                           JobCtx->Key, JobCtx->CookedPath);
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

MaterialAssetHandle AssetManager::RegisterMemoryMaterial(std::string_view LogicalKey,
                                                         MaterialAssetData Data) {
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
    if (const auto Existing = Impl->MaterialByKey.find(Key);
        Existing != Impl->MaterialByKey.end()) {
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
    return (Slot.Alive && Slot.Generation == Handle.Generation) ? Slot.State
                                                                : AssetLoadState::Unloaded;
}

MaterialAssetPtr AssetManager::GetMaterial(MaterialAssetHandle Handle) const {
    std::scoped_lock Lock(Impl->TableMutex);
    if (!Handle.IsValid() || Handle.Index >= Impl->MaterialSlots.size()) {
        return nullptr;
    }
    const AssetSlot<MaterialAssetData>& Slot = Impl->MaterialSlots[Handle.Index];
    if (!Slot.Alive || Slot.Generation != Handle.Generation ||
        Slot.State != AssetLoadState::Ready) {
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
    std::erase_if(Impl->ActiveJobs, [](const core::JobHandle& Item) { return Item.IsComplete(); });
}

u32 AssetManager::CollectUnreferenced() {
    if (!IsInitialized()) {
        return 0;
    }

    std::scoped_lock Lock(Impl->TableMutex);
    u32 Evicted = 0;

    auto EvictSlots = [&]<typename DataType, typename HandleType>(
                          std::vector<AssetSlot<DataType>>& Slots, std::vector<u32>& FreeList,
                          std::unordered_map<std::string, HandleType>& KeyMap) {
        for (u32 Index = 0; Index < static_cast<u32>(Slots.size()); ++Index) {
            AssetSlot<DataType>& Slot = Slots[Index];
            if (!Slot.Alive || Slot.RefCount > 0 || Slot.State == AssetLoadState::Loading) {
                continue;
            }
            std::erase_if(KeyMap, [&](const auto& Pair) { return Pair.second.Index == Index; });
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

    return nlohmann::json{
        {"subsystem", "plana::asset::AssetManager"},
        {"initialized", Impl->Initialized.load(std::memory_order_acquire)},
        {"manifest_routes", Impl->LogicalToCookedPath.size()},
        {"model_prefabs", Impl->ModelPrefabs.size()},
        {"alive_meshes", AliveMeshes},
        {"alive_textures", AliveTextures},
        {"alive_materials", AliveMaterials},
        {"pending_async_loads", Impl->PendingAsyncLoads.load(std::memory_order_relaxed)},
        {"completed_async_loads", Impl->CompletedAsyncLoads.load(std::memory_order_relaxed)},
        {"failed_loads", Impl->FailedLoads.load(std::memory_order_relaxed)},
    };
}

}  // namespace plana::asset
