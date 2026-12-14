#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "plana/asset/AssetTypes.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/FileSystem.h"

namespace plana::asset {

class AssetManager;

// Shared by an AssetManager and its leases; Shutdown clears it while leases on other threads may read it.
using AssetManagerToken = std::atomic<AssetManager*>;

// The one way to hold an asset: AssetManager's Load*/RegisterMemory* return a lease, which keeps the asset's
// reference while it lives. Copying retains, Reset()/destruction releases, and it becomes a no-op if the
// AssetManager shuts down first. Pass Get() (or the lease itself) to AssetManager::Get*/Get*State.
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

    [[nodiscard]] constexpr HandleType Get() const noexcept {
        return Handle;
    }
    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Handle.IsValid();
    }
    constexpr operator HandleType() const noexcept {
        return Handle;
    }

private:
    friend class AssetManager;
    // Takes over a reference AssetManager already counted for this handle.
    AssetLease(std::weak_ptr<AssetManagerToken> InManagerToken, HandleType InHandle) noexcept
        : ManagerToken(std::move(InManagerToken))
        , Handle(InHandle) {}

    std::weak_ptr<AssetManagerToken> ManagerToken;
    HandleType Handle{};
};

using MeshLease = AssetLease<MeshAssetHandle>;
using TextureLease = AssetLease<TextureAssetHandle>;
using MaterialLease = AssetLease<MaterialAssetHandle>;
using SkeletonLease = AssetLease<SkeletonAssetHandle>;
using AnimationLease = AssetLease<AnimationAssetHandle>;

// CPU-only asynchronous runtime asset loader & reference-counted cache (plana::asset).
// Depends solely on plana::core and plana::platform (zero RHI/Vulkan dependency) so GPU-less
// Dedicated Servers and pure headless builds load collision/mesh/audio metadata identically.
class AssetManager {
public:
    // An engine service (plana/world/EngineService.h): systems declare it in their view to use it.
    static constexpr std::string_view ServiceName = "AssetManager";

    AssetManager();
    ~AssetManager();

    AssetManager(const AssetManager&) = delete;
    AssetManager& operator=(const AssetManager&) = delete;

    [[nodiscard]] bool Initialize(
        platform::VirtualFileSystem& InVfs,
        core::JobSystem& InJobs,
        std::string_view ManifestLogicalPath = "cooked/asset_manifest.json"
    );
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;

    // Reads a manifest mapping asset keys to cooked .passet files and adds its routes to those already read; a cooked
    // path is read from the folder above the manifest's own ("game://cooked/asset_manifest.json" -> "game://cooked/").
    [[nodiscard]] core::Result<void> ReloadManifest(
        std::string_view ManifestLogicalPath = "cooked/asset_manifest.json"
    );

    // Chunked asynchronous byte range read via VirtualFileSystem::ReadRange on JobSystem workers.
    core::JobHandle ReadChunkAsync(
        std::string_view LogicalOrPhysicalPath,
        u64 OffsetBytes,
        usize SizeBytes,
        std::function<void(ChunkReadResult&&)> CompletionCallback
    );

    // Resolves a logical path or ContentHash UUID string to a VFS-readable cooked container path.
    [[nodiscard]] std::string ResolveCookedPath(std::string_view LogicalOrHashKey) const;
    // The cooked model entry of a source model, or null. The entry never changes and stays valid until Shutdown, also
    // across ReloadManifest (which adds a new entry for a model it cooked again).
    [[nodiscard]] const CookedModelEntry* FindModelPrefab(std::string_view SourceLogicalPath) const;

    // --- Humanoid Avatar Metadata (.avatar.json + heuristic skeleton fallback) ---
    [[nodiscard]] HumanoidAvatarPtr FindOrLoadAvatar(std::string_view AvatarOrSkeletonKey);
    void RegisterMemoryAvatar(std::string_view LogicalKey, HumanoidAvatarData Avatar);

    // --- Mesh Assets ---
    [[nodiscard]] MeshLease LoadMeshAsync(std::string_view LogicalOrHashKey);
    [[nodiscard]] MeshLease LoadMeshSync(std::string_view LogicalOrHashKey);
    [[nodiscard]] MeshLease RegisterMemoryMesh(std::string_view LogicalKey, MeshAssetData Data);
    [[nodiscard]] AssetLoadState GetMeshState(MeshAssetHandle Handle) const;
    [[nodiscard]] MeshAssetPtr GetMesh(MeshAssetHandle Handle) const;
    [[nodiscard]] u32 GetMeshRefCount(MeshAssetHandle Handle) const;

    // --- Texture Assets ---
    [[nodiscard]] TextureLease LoadTextureAsync(std::string_view LogicalOrHashKey);
    [[nodiscard]] TextureLease LoadTextureSync(std::string_view LogicalOrHashKey);
    [[nodiscard]] TextureLease RegisterMemoryTexture(std::string_view LogicalKey, TextureAssetData Data);
    [[nodiscard]] AssetLoadState GetTextureState(TextureAssetHandle Handle) const;
    [[nodiscard]] TextureAssetPtr GetTexture(TextureAssetHandle Handle) const;
    [[nodiscard]] u32 GetTextureRefCount(TextureAssetHandle Handle) const;

    // --- Material Assets ---
    [[nodiscard]] MaterialLease LoadMaterialAsync(std::string_view LogicalOrHashKey);
    [[nodiscard]] MaterialLease LoadMaterialSync(std::string_view LogicalOrHashKey);
    [[nodiscard]] MaterialLease RegisterMemoryMaterial(std::string_view LogicalKey, MaterialAssetData Data);
    [[nodiscard]] AssetLoadState GetMaterialState(MaterialAssetHandle Handle) const;
    [[nodiscard]] MaterialAssetPtr GetMaterial(MaterialAssetHandle Handle) const;
    [[nodiscard]] u32 GetMaterialRefCount(MaterialAssetHandle Handle) const;

    // --- Skeleton Assets (plana::anim) ---
    [[nodiscard]] SkeletonLease LoadSkeletonAsync(std::string_view LogicalOrHashKey);
    [[nodiscard]] SkeletonLease LoadSkeletonSync(std::string_view LogicalOrHashKey);
    [[nodiscard]] SkeletonLease RegisterMemorySkeleton(std::string_view LogicalKey, SkeletonAssetData Data);
    [[nodiscard]] AssetLoadState GetSkeletonState(SkeletonAssetHandle Handle) const;
    [[nodiscard]] SkeletonAssetPtr GetSkeleton(SkeletonAssetHandle Handle) const;
    [[nodiscard]] u32 GetSkeletonRefCount(SkeletonAssetHandle Handle) const;

    // --- Animation Clip Assets (plana::anim) ---
    [[nodiscard]] AnimationLease LoadAnimationAsync(std::string_view LogicalOrHashKey);
    [[nodiscard]] AnimationLease LoadAnimationSync(std::string_view LogicalOrHashKey);
    [[nodiscard]] AnimationLease RegisterMemoryAnimation(std::string_view LogicalKey, AnimationAssetData Data);
    [[nodiscard]] AssetLoadState GetAnimationState(AnimationAssetHandle Handle) const;
    [[nodiscard]] AnimationAssetPtr GetAnimationEngine(AnimationAssetHandle Handle) const;
    [[nodiscard]] u32 GetAnimationRefCount(AnimationAssetHandle Handle) const;

    // Waits for all in-flight async asset read/parse jobs to finish (used in deterministic tests).
    void WaitAllPending();

    // Evicts Ready/Failed assets whose reference count dropped to 0. Returns evicted asset count.
    u32 CollectUnreferenced();

    [[nodiscard]] u32 GetPendingAsyncCount() const noexcept;
    [[nodiscard]] core::Json Inspect() const;

private:
    template <typename HandleType>
    friend class AssetLease;

    // Reference counting is the lease's job only: callers never retain or release by hand.
    void Retain(MeshAssetHandle Handle);
    void Retain(TextureAssetHandle Handle);
    void Retain(MaterialAssetHandle Handle);
    void Retain(SkeletonAssetHandle Handle);
    void Retain(AnimationAssetHandle Handle);
    void Release(MeshAssetHandle Handle);
    void Release(TextureAssetHandle Handle);
    void Release(MaterialAssetHandle Handle);
    void Release(SkeletonAssetHandle Handle);
    void Release(AnimationAssetHandle Handle);
    template <typename HandleType>
    [[nodiscard]] AssetLease<HandleType> Adopt(HandleType Handle) const noexcept;

    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::asset
