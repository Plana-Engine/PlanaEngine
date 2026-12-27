#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetTypes.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/JobPool.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/FileSystem.h"

namespace plana::asset {

class AssetManager;

using AssetManagerToken = std::atomic<AssetManager*>;

template <typename HandleType>
class AssetLease {
public:
    AssetLease() = default;

    ~AssetLease() noexcept {
        Reset();
    }

    AssetLease(AssetLease&& Other) noexcept
        : ManagerToken(std::move(Other.ManagerToken))
        , Handle(Other.Handle) {
        Other.Handle = HandleType{};
    }

    AssetLease& operator=(AssetLease&& Other) noexcept {
        if (this != &Other) {
            Reset();
            ManagerToken = std::move(Other.ManagerToken);
            Handle = Other.Handle;
            Other.Handle = HandleType{};
        }
        return *this;
    }

    AssetLease(const AssetLease& Other);
    AssetLease& operator=(const AssetLease& Other);

    void Reset() noexcept;

    [[nodiscard]] constexpr HandleType Get() const& noexcept {
        return Handle;
    }
    [[nodiscard]] HandleType Get() const&& = delete;
    [[nodiscard]] constexpr bool HoldsSlot() const noexcept {
        return Handle.IsValid();
    }

private:
    friend class AssetManager;
    AssetLease(std::weak_ptr<AssetManagerToken> InManagerToken, HandleType InHandle) noexcept
        : ManagerToken(std::move(InManagerToken))
        , Handle(InHandle) {}

    std::weak_ptr<AssetManagerToken> ManagerToken;
    HandleType Handle{};
};

using MeshLease = AssetLease<MeshAssetHandle>;
// A handle taken by accident would outlive its lease.
static_assert(!std::is_convertible_v<const MeshLease&, MeshAssetHandle>);
using TextureLease = AssetLease<TextureAssetHandle>;
using MaterialLease = AssetLease<MaterialAssetHandle>;
using SkeletonLease = AssetLease<SkeletonAssetHandle>;
using AnimationLease = AssetLease<AnimationAssetHandle>;
using TerrainLease = AssetLease<TerrainAssetHandle>;

class AssetManager {
public:
    static constexpr std::string_view ServiceName = "AssetManager";
    static constexpr bool OutsideSimulation = true;

    AssetManager();
    ~AssetManager();

    AssetManager(const AssetManager&) = delete;
    AssetManager& operator=(const AssetManager&) = delete;

    [[nodiscard]] bool Initialize(
        platform::VirtualFileSystem& InVfs,
        core::JobPool& InJobs,
        std::string_view ManifestLogicalPath = "cooked/asset_manifest.json"
    );
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;

    // An asset in use whose cooked file changed is swapped: its old leases read Unloaded and the new one is ready.
    [[nodiscard]] core::Result<void> ReloadManifest(
        std::string_view ManifestLogicalPath = "cooked/asset_manifest.json"
    );
    // Moves with every ReloadManifest: what was worked out from assets before it can be out of date.
    [[nodiscard]] u64 GetManifestRevision() const noexcept;

    core::JobHandle ReadChunkAsync(
        std::string_view LogicalOrPhysicalPath,
        u64 OffsetBytes,
        usize SizeBytes,
        const std::function<void(ChunkReadResult&&)>& CompletionCallback
    );

    [[nodiscard]] std::optional<std::string> FindCookedPath(std::string_view AssetKey) const;
    // Several keys may name one cooked file.
    [[nodiscard]] bool IsSameAsset(std::string_view AssetKey, std::string_view OtherKey) const;
    // Unknown when no asset manifest lists the key.
    [[nodiscard]] AssetKind GetCookedKind(std::string_view AssetKey) const;
    [[nodiscard]] const CookedModelEntry* FindCookedModel(std::string_view SourceLogicalPath) const;
    // Models cooked with a mesh and a humanoid avatar, in order of their keys.
    [[nodiscard]] std::vector<CookedModelEntry> ListHumanoidModels() const;

    [[nodiscard]] HumanoidAvatarPtr FindOrLoadAvatar(std::string_view AvatarOrSkeletonKey);
    void RegisterMemoryAvatar(std::string_view LogicalKey, HumanoidAvatarData Avatar);

    [[nodiscard]] MeshLease LoadMeshAsync(std::string_view AssetKey);
    [[nodiscard]] MeshLease LoadMeshSync(std::string_view AssetKey);
    MeshLease RegisterMemoryMesh(std::string_view LogicalKey, MeshAssetData Data);
    [[nodiscard]] MeshAssetPtr TryGetMesh(MeshAssetHandle Handle) const;

    [[nodiscard]] TextureLease LoadTextureAsync(std::string_view AssetKey);
    [[nodiscard]] TextureLease LoadTextureSync(std::string_view AssetKey);
    TextureLease RegisterMemoryTexture(std::string_view LogicalKey, TextureAssetData Data);
    [[nodiscard]] TextureAssetPtr TryGetTexture(TextureAssetHandle Handle) const;

    [[nodiscard]] MaterialLease LoadMaterialAsync(std::string_view AssetKey);
    [[nodiscard]] MaterialLease LoadMaterialSync(std::string_view AssetKey);
    MaterialLease RegisterMemoryMaterial(std::string_view LogicalKey, MaterialAssetData Data);
    [[nodiscard]] MaterialAssetPtr TryGetMaterial(MaterialAssetHandle Handle) const;

    [[nodiscard]] SkeletonLease LoadSkeletonAsync(std::string_view AssetKey);
    [[nodiscard]] SkeletonLease LoadSkeletonSync(std::string_view AssetKey);
    SkeletonLease RegisterMemorySkeleton(std::string_view LogicalKey, SkeletonAssetData Data);
    [[nodiscard]] SkeletonAssetPtr TryGetSkeleton(SkeletonAssetHandle Handle) const;

    [[nodiscard]] AnimationLease LoadAnimationAsync(std::string_view AssetKey);
    [[nodiscard]] AnimationLease LoadAnimationSync(std::string_view AssetKey);
    AnimationLease RegisterMemoryAnimation(std::string_view LogicalKey, AnimationAssetData Data);
    [[nodiscard]] AnimationAssetPtr TryGetAnimation(AnimationAssetHandle Handle) const;

    [[nodiscard]] TerrainLease LoadTerrainAsync(std::string_view AssetKey);
    [[nodiscard]] TerrainLease LoadTerrainSync(std::string_view AssetKey);
    TerrainLease RegisterMemoryTerrain(std::string_view LogicalKey, TerrainAssetData Data);
    [[nodiscard]] TerrainAssetPtr TryGetTerrain(TerrainAssetHandle Handle) const;

    template <typename HandleType>
    [[nodiscard]] AssetLoadState GetState(HandleType Handle) const;
    template <typename HandleType>
    [[nodiscard]] u32 GetRefCount(HandleType Handle) const;

    template <typename HandleType>
    void Wait(HandleType Handle);
    void WaitAllPending();

    u32 CollectUnreferenced();

    [[nodiscard]] u32 GetPendingAsyncCount() const noexcept;
    [[nodiscard]] core::Json Inspect() const;

private:
    template <typename HandleType>
    friend class AssetLease;

    template <typename HandleType>
    void Retain(HandleType Handle);
    template <typename HandleType>
    void Release(HandleType Handle);
    template <typename HandleType>
    [[nodiscard]] AssetLease<HandleType> Adopt(HandleType Handle) const noexcept;

    struct MovedKeysInUse;
    struct ManifestKeys;
    void LoadMoved(const MovedKeysInUse& InUse);

    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::asset
