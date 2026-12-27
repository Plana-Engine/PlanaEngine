#include "plana/asset/AssetManager.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AssetManifest.h"
#include "AssetTable.h"
#include "CookedAssetReaders.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/core/Result.h"
#include "plana/core/TransparentStringHash.h"

namespace plana::asset {

struct AssetManager::MovedKeysInUse {
    std::vector<std::string> Meshes;
    std::vector<std::string> Textures;
    std::vector<std::string> Materials;
    std::vector<std::string> Skeletons;
    std::vector<std::string> Animations;
    std::vector<std::string> Terrains;
};

// What a manifest named when it was last read: a key it stops naming goes away with the next read.
struct AssetManager::ManifestKeys {
    std::vector<std::string> Assets;
    std::vector<std::string> Models;
};

struct AssetManager::ImplState {
    platform::VirtualFileSystem* Vfs = nullptr;
    core::JobPool* Jobs = nullptr;
    std::atomic<bool> Initialized{false};
    std::atomic<bool> AcceptingRequests{false};
    std::shared_ptr<AssetManagerToken> LeaseToken;

    mutable std::shared_mutex TableMutex;

    std::unordered_map<std::string, CookedAssetEntry> CookedAssets;
    std::unordered_map<
        std::string,
        std::unique_ptr<const CookedModelEntry>,
        core::TransparentStringHash,
        std::equal_to<>>
        CookedModels;
    std::unordered_map<std::string, ManifestKeys> KeysByManifest;
    std::vector<std::unique_ptr<const CookedModelEntry>> RetiredCookedModels;
    std::unordered_map<std::string, HumanoidAvatarPtr> AvatarsByKey;
    std::unordered_map<std::string, HumanoidAvatarPtr> AvatarsAwaitingSkeleton;
    std::unordered_map<std::string, HumanoidAvatarPtr> MemoryAvatars;

    AssetTable<MeshAssetData, MeshAssetHandle> Meshes;
    AssetTable<TextureAssetData, TextureAssetHandle> Textures;
    AssetTable<MaterialAssetData, MaterialAssetHandle> Materials;
    AssetTable<SkeletonAssetData, SkeletonAssetHandle> Skeletons;
    AssetTable<AnimationAssetData, AnimationAssetHandle> Animations;
    AssetTable<TerrainAssetData, TerrainAssetHandle> Terrains;

    mutable std::mutex JobsMutex;
    std::vector<core::JobHandle> ActiveJobs;
    std::atomic<u32> PendingAsyncLoads{0};
    std::atomic<u64> CompletedAsyncLoads{0};
    std::atomic<u64> FailedLoads{0};
    std::atomic<u64> ManifestRevision{0};

    template <typename HandleType>
    [[nodiscard]] auto& TableOf(this auto& Self, HandleType /*Handle*/) noexcept {
        if constexpr (std::is_same_v<HandleType, MeshAssetHandle>) {
            return Self.Meshes;
        } else if constexpr (std::is_same_v<HandleType, TextureAssetHandle>) {
            return Self.Textures;
        } else if constexpr (std::is_same_v<HandleType, MaterialAssetHandle>) {
            return Self.Materials;
        } else if constexpr (std::is_same_v<HandleType, SkeletonAssetHandle>) {
            return Self.Skeletons;
        } else if constexpr (std::is_same_v<HandleType, AnimationAssetHandle>) {
            return Self.Animations;
        } else {
            static_assert(std::is_same_v<HandleType, TerrainAssetHandle>);
            return Self.Terrains;
        }
    }

    [[nodiscard]] MovedKeysInUse FreeMoved(const std::vector<MovedAssetRoute>& Moved) {
        return MovedKeysInUse{
            .Meshes = Meshes.FreeMoved(Moved),
            .Textures = Textures.FreeMoved(Moved),
            .Materials = Materials.FreeMoved(Moved),
            .Skeletons = Skeletons.FreeMoved(Moved),
            .Animations = Animations.FreeMoved(Moved),
            .Terrains = Terrains.FreeMoved(Moved),
        };
    }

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
        std::string CleanKey(CheckAssetKey(RawKey));
        if (CleanKey.empty()) {
            return {};
        }
        if (const auto Found = CookedAssets.find(CleanKey); Found != CookedAssets.end()) {
            return Found->second.CookedPath;
        }
        return CleanKey;
    }

    [[nodiscard]] SkeletonAssetPtr FindReadySkeletonUnlocked(const std::string& Key) const {
        if (SkeletonAssetPtr Direct = Skeletons.FindReady(Key); Direct != nullptr) {
            return Direct;
        }
        const std::string CookedKey = ResolveCookedUnlocked(Key);
        return CookedKey.empty() ? nullptr : Skeletons.FindReady(CookedKey);
    }

    struct AvatarSources {
        std::vector<std::string> FilePaths;
        std::string SkeletonKey;
    };

    // The key names the avatar itself, or a skeleton or mesh of the model that has it.
    [[nodiscard]] AvatarSources ListAvatarSourcesUnlocked(const std::string& Key) const {
        std::string ModelKey = Key;
        if (const usize Slash = Key.rfind('/'); Slash != std::string::npos) {
            const std::string_view Tail = std::string_view(Key).substr(Slash + 1u);
            if (Tail == "skeleton" || Tail.starts_with("skeleton_") || Tail == "avatar" || Tail.starts_with("mesh_")) {
                ModelKey.resize(Slash);
            }
        }

        AvatarSources Sources{.SkeletonKey = Key};
        const auto AddFilePath = [&Sources](std::string Path) {
            if (Path.ends_with(".json") && !std::ranges::contains(Sources.FilePaths, Path)) {
                Sources.FilePaths.push_back(std::move(Path));
            }
        };
        if (Key.ends_with(".avatar.json")) {
            AddFilePath(Key);
        }
        AddFilePath(ResolveCookedUnlocked(Key));
        if (ModelKey.empty()) {
            return Sources;
        }
        if (const auto Model = CookedModels.find(ModelKey); Model != CookedModels.end()) {
            AddFilePath(ResolveCookedUnlocked(Model->second->AvatarLogicalPath));
            AddFilePath(Model->second->AvatarLogicalPath);
            if (!Model->second->SkeletonLogicalPath.empty()) {
                Sources.SkeletonKey = Model->second->SkeletonLogicalPath;
            }
        }
        AddFilePath(ResolveCookedUnlocked(ModelKey + "/avatar"));
        if (Sources.SkeletonKey == Key && !Key.contains("/skeleton")) {
            Sources.SkeletonKey = ModelKey + "/skeleton";
        }
        return Sources;
    }

    // An avatar read before its skeleton gets its joint indices once the skeleton is ready.
    [[nodiscard]] HumanoidAvatarPtr ResolvePendingAvatarUnlocked(const std::string& Key, SkeletonAssetPtr Skeleton) {
        const auto Found = AvatarsAwaitingSkeleton.find(Key);
        if (Found == AvatarsAwaitingSkeleton.end()) {
            return nullptr;
        }
        HumanoidAvatarPtr Unresolved = Found->second;
        if (Skeleton == nullptr && !Unresolved->SkeletonLogicalPath.empty()) {
            Skeleton = FindReadySkeletonUnlocked(Unresolved->SkeletonLogicalPath);
        }
        if (Skeleton == nullptr) {
            return Unresolved;
        }
        HumanoidAvatarData Resolved = *Unresolved;
        Resolved.ResolveJointIndices(*Skeleton);
        auto Avatar = std::make_shared<const HumanoidAvatarData>(std::move(Resolved));
        AvatarsByKey[Key] = Avatar;
        AvatarsAwaitingSkeleton.erase(Found);
        return Avatar;
    }

    [[nodiscard]] std::optional<HumanoidAvatarData> ReadAvatarFile(
        const std::string& Path,
        const SkeletonAssetPtr& Skeleton
    ) {
        if (!Vfs->Exists(Path)) {
            return std::nullopt;
        }
        const core::Result<std::string> JsonText = Vfs->ReadText(Path);
        if (!JsonText) {
            PLANA_LOG_WARN("Humanoid avatar '{}': {}", Path, JsonText.error().Message);
            return std::nullopt;
        }
        core::Result<HumanoidAvatarData> Avatar = HumanoidAvatarFromJsonText(*JsonText, Skeleton.get());
        if (!Avatar) {
            PLANA_LOG_WARN("Humanoid avatar '{}': {}", Path, Avatar.error().Message);
            return std::nullopt;
        }
        if (Skeleton == nullptr && !Avatar->SkeletonLogicalPath.empty()) {
            std::shared_lock Lock(TableMutex);
            if (const SkeletonAssetPtr Named = FindReadySkeletonUnlocked(Avatar->SkeletonLogicalPath)) {
                Avatar->ResolveJointIndices(*Named);
            }
        }
        return *std::move(Avatar);
    }

    template <typename DataType, typename HandleType, typename ReadFunction>
    [[nodiscard]] HandleType RequestAsync(
        AssetTable<DataType, HandleType>& Table,
        std::string_view RawKey,
        const char* KindName,
        ReadFunction Read
    ) {
        if (!Initialized.load(std::memory_order_acquire) || !TryReservePendingLoad()) {
            return {};
        }
        const std::string Key(CheckAssetKey(RawKey));
        if (Key.empty()) {
            ReleasePendingLoad();
            return {};
        }

        HandleType Handle{};
        core::JobHandle Job{};
        {
            std::unique_lock Lock(TableMutex);
            if (const HandleType Cached = Table.Acquire(Key); Cached.IsValid()) {
                ReleasePendingLoad();
                return Cached;
            }
            const std::string CookedPath = ResolveCookedUnlocked(Key);
            if (!CookedPath.empty()) {
                if (const HandleType Cached = Table.Acquire(CookedPath, Key); Cached.IsValid()) {
                    ReleasePendingLoad();
                    return Cached;
                }
            }
            Handle = Table.BeginLoad(Key, CookedPath);

            Job = Jobs->Dispatch([this, &Table, Key, CookedPath, Handle, KindName, Read]() {
                core::Result<DataType> Loaded = Read(*Vfs, Key, CookedPath);
                core::Uuid ContentHash;
                std::shared_ptr<const DataType> Data;
                if (Loaded) {
                    ContentHash = Loaded->ContentHash;
                    Data = std::make_shared<const DataType>(*std::move(Loaded));
                    CompletedAsyncLoads.fetch_add(1, std::memory_order_relaxed);
                } else {
                    FailedLoads.fetch_add(1, std::memory_order_relaxed);
                    PLANA_LOG_WARN(
                        "Failed to load {} '{}' (cooked='{}'): {}",
                        KindName,
                        Key,
                        CookedPath,
                        Loaded.error().Message
                    );
                }
                {
                    std::unique_lock TableLock(TableMutex);
                    Table.CompleteLoad(Handle, std::move(Data), ContentHash);
                }
                ReleasePendingLoad();
            });

            if (Job.IsValid()) {
                Table.SetLoadJob(Handle, Job);
            } else {
                Table.CompleteLoad(Handle, nullptr, core::Uuid{});
            }
        }

        if (!Job.IsValid()) {
            FailedLoads.fetch_add(1, std::memory_order_relaxed);
            PLANA_LOG_WARN("Job pool refused the load of {} '{}'", KindName, Key);
            ReleasePendingLoad();
            return Handle;
        }
        TrackJob(Job);
        return Handle;
    }

    template <typename DataType, typename HandleType>
    void WaitUntilLoaded(const AssetTable<DataType, HandleType>& Table, HandleType Handle) {
        if (!Initialized.load(std::memory_order_acquire) || Jobs == nullptr || !Handle.IsValid()) {
            return;
        }
        core::JobHandle SlotJob{};
        {
            std::shared_lock Lock(TableMutex);
            if (Table.GetState(Handle) != AssetLoadState::Loading) {
                return;
            }
            SlotJob = Table.GetLoadJob(Handle);
        }
        if (SlotJob.IsValid()) {
            Jobs->Wait(SlotJob);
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
        const std::string Key(CheckAssetKey(LogicalKey));
        if (Key.empty()) {
            return {};
        }
        Data.LogicalPath = Key;
        auto Shared = std::make_shared<const DataType>(std::move(Data));

        std::unique_lock Lock(TableMutex);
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
    core::JobPool& InJobs,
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
            PLANA_LOG_ERROR("{}; cooked assets do not load", Loaded.error().Message);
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
        std::unique_lock Lock(Impl->TableMutex);
        Impl->CookedAssets.clear();
        Impl->CookedModels.clear();
        Impl->KeysByManifest.clear();
        Impl->RetiredCookedModels.clear();
        Impl->AvatarsByKey.clear();
        Impl->AvatarsAwaitingSkeleton.clear();
        Impl->MemoryAvatars.clear();
        Impl->Meshes.Clear();
        Impl->Textures.Clear();
        Impl->Materials.Clear();
        Impl->Skeletons.Clear();
        Impl->Animations.Clear();
        Impl->Terrains.Clear();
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

    core::Result<AssetManifest> Manifest = ReadAssetManifest(*Impl->Vfs, ManifestLogicalPath);
    if (!Manifest) {
        return core::Fail(std::move(Manifest).error());
    }

    std::vector<MovedAssetRoute> Moved;
    MovedKeysInUse InUse;
    {
        std::unique_lock Lock(Impl->TableMutex);
        ManifestKeys& Keys = Impl->KeysByManifest[std::string(ManifestLogicalPath)];
        for (const std::string& Key : Keys.Assets) {
            if (Manifest->AssetsByKey.contains(Key)) {
                continue;
            }
            if (auto Gone = Impl->CookedAssets.extract(Key)) {
                Moved.push_back(MovedAssetRoute{.Key = Key, .OldCookedPath = std::move(Gone.mapped().CookedPath)});
            }
        }
        for (const std::string& Key : Keys.Models) {
            if (Manifest->ModelsByKey.contains(Key)) {
                continue;
            }
            if (auto Model = Impl->CookedModels.extract(Key)) {
                Impl->RetiredCookedModels.push_back(std::move(Model.mapped()));
            }
        }
        Keys = {};
        for (auto& [Key, Cooked] : Manifest->AssetsByKey) {
            Keys.Assets.push_back(Key);
            CookedAssetEntry& Known = Impl->CookedAssets[Key];
            if (!Known.CookedPath.empty() && Known.CookedPath != Cooked.CookedPath) {
                Moved.push_back(MovedAssetRoute{.Key = Key, .OldCookedPath = std::move(Known.CookedPath)});
            }
            Known = std::move(Cooked);
        }
        std::ranges::sort(Moved, {}, &MovedAssetRoute::Key);
        for (auto& [Key, Model] : Manifest->ModelsByKey) {
            Keys.Models.push_back(Key);
            std::unique_ptr<const CookedModelEntry>& Slot = Impl->CookedModels[Key];
            if (Slot != nullptr) {
                Impl->RetiredCookedModels.push_back(std::move(Slot));
            }
            Slot = std::make_unique<const CookedModelEntry>(std::move(Model));
        }
        Impl->AvatarsByKey.clear();
        Impl->AvatarsAwaitingSkeleton.clear();
        InUse = Impl->FreeMoved(Moved);

        Impl->Meshes.PurgeFailed();
        Impl->Textures.PurgeFailed();
        Impl->Materials.PurgeFailed();
        Impl->Skeletons.PurgeFailed();
        Impl->Animations.PurgeFailed();
        Impl->Terrains.PurgeFailed();
    }
    LoadMoved(InUse);
    Impl->ManifestRevision.fetch_add(1, std::memory_order_release);
    return {};
}

// Every part of a changed model is ready before the next frame asks for it, so the frame never mixes old and new parts.
void AssetManager::LoadMoved(const MovedKeysInUse& InUse) {
    const auto LoadAll = [this](const std::vector<std::string>& Keys, auto LoadAsync) {
        std::vector<decltype((this->*LoadAsync)(std::string_view{}))> Leases;
        Leases.reserve(Keys.size());
        for (const std::string& Key : Keys) {
            Leases.push_back((this->*LoadAsync)(Key));
        }
        return Leases;
    };
    const auto WaitAll = [this](const auto& Leases) {
        for (const auto& Lease : Leases) {
            Wait(Lease.Get());
        }
    };
    const auto Meshes = LoadAll(InUse.Meshes, &AssetManager::LoadMeshAsync);
    const auto Textures = LoadAll(InUse.Textures, &AssetManager::LoadTextureAsync);
    const auto Materials = LoadAll(InUse.Materials, &AssetManager::LoadMaterialAsync);
    const auto Skeletons = LoadAll(InUse.Skeletons, &AssetManager::LoadSkeletonAsync);
    const auto Animations = LoadAll(InUse.Animations, &AssetManager::LoadAnimationAsync);
    const auto Terrains = LoadAll(InUse.Terrains, &AssetManager::LoadTerrainAsync);
    WaitAll(Meshes);
    WaitAll(Textures);
    WaitAll(Materials);
    WaitAll(Skeletons);
    WaitAll(Animations);
    WaitAll(Terrains);
}

u64 AssetManager::GetManifestRevision() const noexcept {
    return Impl->ManifestRevision.load(std::memory_order_acquire);
}

core::JobHandle AssetManager::ReadChunkAsync(
    std::string_view LogicalOrPhysicalPath,
    u64 OffsetBytes,
    usize SizeBytes,
    const std::function<void(ChunkReadResult&&)>& CompletionCallback
) {
    if (!IsInitialized() || !Impl->TryReservePendingLoad()) {
        if (CompletionCallback) {
            CompletionCallback(ChunkReadResult{});
        }
        return {};
    }

    const std::string Path(LogicalOrPhysicalPath);
    core::JobHandle Handle = Impl->Jobs->Dispatch([this, Path, CompletionCallback, OffsetBytes, SizeBytes] {
        PLANA_PROFILE_SCOPE("Asset::ReadChunkAsync");
        ChunkReadResult Result{};
        Result.OffsetBytes = OffsetBytes;
        Result.Bytes.resize(SizeBytes);

        if (const core::Result<usize> BytesRead = Impl->Vfs->ReadRange(Path, OffsetBytes, SizeBytes, Result.Bytes);
            BytesRead) {
            Result.Bytes.resize(*BytesRead);
            Result.Success = true;
        } else {
            PLANA_LOG_WARN("Chunk read failed: {}", BytesRead.error().Message);
            Result.Bytes.clear();
        }

        Impl->ReleasePendingLoad();
        if (CompletionCallback) {
            CompletionCallback(std::move(Result));
        }
    });

    if (!Handle.IsValid()) {
        PLANA_LOG_WARN("Job pool refused the chunk read of '{}'", Path);
        Impl->ReleasePendingLoad();
        if (CompletionCallback) {
            CompletionCallback(ChunkReadResult{.OffsetBytes = OffsetBytes});
        }
        return {};
    }
    Impl->TrackJob(Handle);
    return Handle;
}

std::optional<std::string> AssetManager::FindCookedPath(std::string_view AssetKey) const {
    if (!IsInitialized()) {
        return std::nullopt;
    }
    std::shared_lock Lock(Impl->TableMutex);
    const auto Found = Impl->CookedAssets.find(std::string(CheckAssetKey(AssetKey)));
    return Found != Impl->CookedAssets.end() ? std::optional(Found->second.CookedPath) : std::nullopt;
}

bool AssetManager::IsSameAsset(std::string_view AssetKey, std::string_view OtherKey) const {
    if (!IsInitialized()) {
        return AssetKey == OtherKey;
    }
    std::shared_lock Lock(Impl->TableMutex);
    return Impl->ResolveCookedUnlocked(AssetKey) == Impl->ResolveCookedUnlocked(OtherKey);
}

AssetKind AssetManager::GetCookedKind(std::string_view AssetKey) const {
    std::shared_lock Lock(Impl->TableMutex);
    const auto Found = Impl->CookedAssets.find(std::string(AssetKey));
    return Found != Impl->CookedAssets.end() ? Found->second.Kind : AssetKind::Unknown;
}

const CookedModelEntry* AssetManager::FindCookedModel(std::string_view SourceLogicalPath) const {
    if (!IsInitialized()) {
        return nullptr;
    }
    std::shared_lock Lock(Impl->TableMutex);
    const auto Found = Impl->CookedModels.find(CheckAssetKey(SourceLogicalPath));
    return Found != Impl->CookedModels.end() ? Found->second.get() : nullptr;
}

std::vector<CookedModelEntry> AssetManager::ListHumanoidModels() const {
    std::vector<CookedModelEntry> Humanoids;
    if (!IsInitialized()) {
        return Humanoids;
    }
    std::shared_lock Lock(Impl->TableMutex);
    for (const auto& [Key, Model] : Impl->CookedModels) {
        const bool HasMesh = std::ranges::any_of(Model->Nodes, [](const CookedModelNodeDescription& Node) {
            return !Node.MeshLogicalPath.empty();
        });
        if (HasMesh && !Model->AvatarLogicalPath.empty() && !Model->SkeletonLogicalPath.empty()) {
            Humanoids.push_back(*Model);
        }
    }
    std::ranges::sort(Humanoids, {}, &CookedModelEntry::SourceLogicalPath);
    return Humanoids;
}

HumanoidAvatarPtr AssetManager::FindOrLoadAvatar(std::string_view AvatarOrSkeletonKey) {
    if (!IsInitialized() || AvatarOrSkeletonKey.empty()) {
        return nullptr;
    }
    const std::string Clean(CheckAssetKey(AvatarOrSkeletonKey));
    if (Clean.empty()) {
        return nullptr;
    }

    std::vector<std::string> FilePaths;
    SkeletonAssetPtr Skeleton;
    {
        std::unique_lock Lock(Impl->TableMutex);
        if (const auto Found = Impl->MemoryAvatars.find(Clean); Found != Impl->MemoryAvatars.end()) {
            return Found->second;
        }
        if (const auto Found = Impl->AvatarsByKey.find(Clean); Found != Impl->AvatarsByKey.end()) {
            return Found->second;
        }
        ImplState::AvatarSources Sources = Impl->ListAvatarSourcesUnlocked(Clean);
        FilePaths = std::move(Sources.FilePaths);
        Skeleton = Impl->FindReadySkeletonUnlocked(Clean);
        if (Skeleton == nullptr) {
            Skeleton = Impl->FindReadySkeletonUnlocked(Sources.SkeletonKey);
        }
        if (HumanoidAvatarPtr Avatar = Impl->ResolvePendingAvatarUnlocked(Clean, Skeleton)) {
            return Avatar;
        }
    }

    for (const std::string& Path : FilePaths) {
        std::optional<HumanoidAvatarData> Read = Impl->ReadAvatarFile(Path, Skeleton);
        if (!Read) {
            continue;
        }
        Read->LogicalPath = Clean;
        const bool HasUnresolvedJoint = Read->HasUnresolvedJoint();
        auto Avatar = std::make_shared<const HumanoidAvatarData>(*std::move(Read));
        std::unique_lock Lock(Impl->TableMutex);
        if (HasUnresolvedJoint) {
            Impl->AvatarsAwaitingSkeleton[Clean] = Avatar;
        } else {
            Impl->AvatarsByKey[Clean] = Avatar;
            Impl->AvatarsAwaitingSkeleton.erase(Clean);
        }
        return Avatar;
    }

    if (Skeleton == nullptr) {
        return nullptr;
    }
    HumanoidAvatarData Guessed = BuildHeuristicAvatarFromSkeleton(*Skeleton);
    Guessed.LogicalPath = Clean;
    auto Avatar = std::make_shared<const HumanoidAvatarData>(std::move(Guessed));
    std::unique_lock Lock(Impl->TableMutex);
    Impl->AvatarsByKey[Clean] = Avatar;
    return Avatar;
}

void AssetManager::RegisterMemoryAvatar(std::string_view LogicalKey, HumanoidAvatarData Avatar) {
    if (!IsInitialized() || LogicalKey.empty()) {
        return;
    }
    const std::string Clean(CheckAssetKey(LogicalKey));
    Avatar.LogicalPath = Clean;
    auto Ptr = std::make_shared<const HumanoidAvatarData>(std::move(Avatar));
    std::unique_lock Lock(Impl->TableMutex);
    Impl->MemoryAvatars[Clean] = Ptr;
    Impl->AvatarsByKey[Clean] = Ptr;
    Impl->AvatarsAwaitingSkeleton.erase(Clean);
}

template <typename HandleType>
AssetLease<HandleType> AssetManager::Adopt(HandleType Handle) const noexcept {
    if (!IsInitialized() || !Handle.IsValid()) {
        return {};
    }
    return {Impl->LeaseToken, Handle};
}

MeshLease AssetManager::LoadMeshAsync(std::string_view AssetKey) {
    return Adopt(Impl->RequestAsync(Impl->Meshes, AssetKey, "mesh", &ReadCookedMesh));
}

MeshLease AssetManager::LoadMeshSync(std::string_view AssetKey) {
    MeshLease Lease = LoadMeshAsync(AssetKey);
    Wait(Lease.Get());
    return Lease;
}

MeshLease AssetManager::RegisterMemoryMesh(std::string_view LogicalKey, MeshAssetData Data) {
    return Adopt(Impl->RegisterMemory(Impl->Meshes, LogicalKey, std::move(Data)));
}

MeshAssetPtr AssetManager::TryGetMesh(MeshAssetHandle Handle) const {
    std::shared_lock Lock(Impl->TableMutex);
    return Impl->Meshes.Get(Handle);
}

TextureLease AssetManager::LoadTextureAsync(std::string_view AssetKey) {
    return Adopt(Impl->RequestAsync(Impl->Textures, AssetKey, "texture", &ReadCookedTexture));
}

TextureLease AssetManager::LoadTextureSync(std::string_view AssetKey) {
    TextureLease Lease = LoadTextureAsync(AssetKey);
    Wait(Lease.Get());
    return Lease;
}

TextureLease AssetManager::RegisterMemoryTexture(std::string_view LogicalKey, TextureAssetData Data) {
    return Adopt(Impl->RegisterMemory(Impl->Textures, LogicalKey, std::move(Data)));
}

TextureAssetPtr AssetManager::TryGetTexture(TextureAssetHandle Handle) const {
    std::shared_lock Lock(Impl->TableMutex);
    return Impl->Textures.Get(Handle);
}

MaterialLease AssetManager::LoadMaterialAsync(std::string_view AssetKey) {
    return Adopt(Impl->RequestAsync(Impl->Materials, AssetKey, "material", &ReadCookedMaterial));
}

MaterialLease AssetManager::LoadMaterialSync(std::string_view AssetKey) {
    MaterialLease Lease = LoadMaterialAsync(AssetKey);
    Wait(Lease.Get());
    return Lease;
}

MaterialLease AssetManager::RegisterMemoryMaterial(std::string_view LogicalKey, MaterialAssetData Data) {
    return Adopt(Impl->RegisterMemory(Impl->Materials, LogicalKey, std::move(Data)));
}

MaterialAssetPtr AssetManager::TryGetMaterial(MaterialAssetHandle Handle) const {
    std::shared_lock Lock(Impl->TableMutex);
    return Impl->Materials.Get(Handle);
}

SkeletonLease AssetManager::LoadSkeletonAsync(std::string_view AssetKey) {
    return Adopt(Impl->RequestAsync(Impl->Skeletons, AssetKey, "skeleton", &ReadCookedSkeleton));
}

SkeletonLease AssetManager::LoadSkeletonSync(std::string_view AssetKey) {
    SkeletonLease Lease = LoadSkeletonAsync(AssetKey);
    Wait(Lease.Get());
    return Lease;
}

SkeletonLease AssetManager::RegisterMemorySkeleton(std::string_view LogicalKey, SkeletonAssetData Data) {
    return Adopt(Impl->RegisterMemory(Impl->Skeletons, LogicalKey, std::move(Data)));
}

SkeletonAssetPtr AssetManager::TryGetSkeleton(SkeletonAssetHandle Handle) const {
    std::shared_lock Lock(Impl->TableMutex);
    return Impl->Skeletons.Get(Handle);
}

AnimationLease AssetManager::LoadAnimationAsync(std::string_view AssetKey) {
    return Adopt(Impl->RequestAsync(Impl->Animations, AssetKey, "animation", &ReadCookedAnimation));
}

AnimationLease AssetManager::LoadAnimationSync(std::string_view AssetKey) {
    AnimationLease Lease = LoadAnimationAsync(AssetKey);
    Wait(Lease.Get());
    return Lease;
}

AnimationLease AssetManager::RegisterMemoryAnimation(std::string_view LogicalKey, AnimationAssetData Data) {
    return Adopt(Impl->RegisterMemory(Impl->Animations, LogicalKey, std::move(Data)));
}

AnimationAssetPtr AssetManager::TryGetAnimation(AnimationAssetHandle Handle) const {
    std::shared_lock Lock(Impl->TableMutex);
    return Impl->Animations.Get(Handle);
}

TerrainLease AssetManager::LoadTerrainAsync(std::string_view AssetKey) {
    return Adopt(Impl->RequestAsync(Impl->Terrains, AssetKey, "terrain", &ReadCookedTerrain));
}

TerrainLease AssetManager::LoadTerrainSync(std::string_view AssetKey) {
    TerrainLease Lease = LoadTerrainAsync(AssetKey);
    Wait(Lease.Get());
    return Lease;
}

TerrainLease AssetManager::RegisterMemoryTerrain(std::string_view LogicalKey, TerrainAssetData Data) {
    return Adopt(Impl->RegisterMemory(Impl->Terrains, LogicalKey, std::move(Data)));
}

TerrainAssetPtr AssetManager::TryGetTerrain(TerrainAssetHandle Handle) const {
    std::shared_lock Lock(Impl->TableMutex);
    return Impl->Terrains.Get(Handle);
}

template <typename HandleType>
void AssetManager::Wait(HandleType Handle) {
    Impl->WaitUntilLoaded(Impl->TableOf(Handle), Handle);
}

template <typename HandleType>
AssetLoadState AssetManager::GetState(HandleType Handle) const {
    std::shared_lock Lock(Impl->TableMutex);
    return Impl->TableOf(Handle).GetState(Handle);
}

template <typename HandleType>
u32 AssetManager::GetRefCount(HandleType Handle) const {
    std::shared_lock Lock(Impl->TableMutex);
    return Impl->TableOf(Handle).GetRefCount(Handle);
}

template <typename HandleType>
void AssetManager::Retain(HandleType Handle) {
    std::unique_lock Lock(Impl->TableMutex);
    Impl->TableOf(Handle).Retain(Handle);
}

template <typename HandleType>
void AssetManager::Release(HandleType Handle) {
    std::unique_lock Lock(Impl->TableMutex);
    Impl->TableOf(Handle).Release(Handle);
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

    std::unique_lock Lock(Impl->TableMutex);
    return Impl->Meshes.CollectUnreferenced() + Impl->Textures.CollectUnreferenced() +
        Impl->Materials.CollectUnreferenced() + Impl->Skeletons.CollectUnreferenced() +
        Impl->Animations.CollectUnreferenced() + Impl->Terrains.CollectUnreferenced();
}

u32 AssetManager::GetPendingAsyncCount() const noexcept {
    return Impl ? Impl->PendingAsyncLoads.load(std::memory_order_acquire) : 0u;
}

core::Json AssetManager::Inspect() const {
    if (!Impl) {
        return core::Json{{"Subsystem", "plana::asset::AssetManager"}, {"Initialized", false}};
    }

    std::shared_lock Lock(Impl->TableMutex);
    return core::Json{
        {"Subsystem", "plana::asset::AssetManager"},
        {"Initialized", Impl->Initialized.load(std::memory_order_acquire)},
        {"ManifestRoutes", Impl->CookedAssets.size()},
        {"ModelPrefabs", Impl->CookedModels.size()},
        {"AliveMeshes", Impl->Meshes.CountAlive()},
        {"AliveTextures", Impl->Textures.CountAlive()},
        {"AliveMaterials", Impl->Materials.CountAlive()},
        {"AliveSkeletons", Impl->Skeletons.CountAlive()},
        {"AliveAnimations", Impl->Animations.CountAlive()},
        {"AliveTerrains", Impl->Terrains.CountAlive()},
        {"PendingAsyncLoads", Impl->PendingAsyncLoads.load(std::memory_order_relaxed)},
        {"CompletedAsyncLoads", Impl->CompletedAsyncLoads.load(std::memory_order_relaxed)},
        {"FailedLoads", Impl->FailedLoads.load(std::memory_order_relaxed)},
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
template void AssetManager::Wait(MeshAssetHandle);
template AssetLoadState AssetManager::GetState(MeshAssetHandle) const;
template u32 AssetManager::GetRefCount(MeshAssetHandle) const;

template class AssetLease<TextureAssetHandle>;
template void AssetManager::Wait(TextureAssetHandle);
template AssetLoadState AssetManager::GetState(TextureAssetHandle) const;
template u32 AssetManager::GetRefCount(TextureAssetHandle) const;

template class AssetLease<MaterialAssetHandle>;
template void AssetManager::Wait(MaterialAssetHandle);
template AssetLoadState AssetManager::GetState(MaterialAssetHandle) const;
template u32 AssetManager::GetRefCount(MaterialAssetHandle) const;

template class AssetLease<SkeletonAssetHandle>;
template void AssetManager::Wait(SkeletonAssetHandle);
template AssetLoadState AssetManager::GetState(SkeletonAssetHandle) const;
template u32 AssetManager::GetRefCount(SkeletonAssetHandle) const;

template class AssetLease<AnimationAssetHandle>;
template void AssetManager::Wait(AnimationAssetHandle);
template AssetLoadState AssetManager::GetState(AnimationAssetHandle) const;
template u32 AssetManager::GetRefCount(AnimationAssetHandle) const;

template class AssetLease<TerrainAssetHandle>;
template void AssetManager::Wait(TerrainAssetHandle);
template AssetLoadState AssetManager::GetState(TerrainAssetHandle) const;
template u32 AssetManager::GetRefCount(TerrainAssetHandle) const;

}  // namespace plana::asset
