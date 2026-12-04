#pragma once

#include <functional>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "plana/asset/AssetTypes.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Types.h"
#include "plana/platform/FileSystem.h"

namespace plana::asset {

class AssetManager;

// RAII strong reference lease over an AssetManager handle. Automatically retains on copy,
// releases on Reset()/destruction, and safely becomes a no-op if AssetManager shuts down first.
template <typename HandleType>
class AssetLease {
public:
    AssetLease() = default;
    AssetLease(std::weak_ptr<AssetManager*> InManagerToken, HandleType InHandle) noexcept
        : ManagerToken(std::move(InManagerToken))
        , Handle(InHandle) {}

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
    std::weak_ptr<AssetManager*> ManagerToken;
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

    // Reloads cooked/asset_manifest.json mapping logical source/hash keys to cooked .passet files.
    [[nodiscard]] bool ReloadManifest(std::string_view ManifestLogicalPath = "cooked/asset_manifest.json");

    // Chunked asynchronous byte range read via VirtualFileSystem::ReadRange on JobSystem workers.
    core::JobHandle ReadChunkAsync(
        std::string_view LogicalOrPhysicalPath,
        u64 OffsetBytes,
        usize SizeBytes,
        std::function<void(ChunkReadResult&&)> CompletionCallback
    );

    // Resolves a logical path or ContentHash UUID string to a VFS-readable cooked container path.
    [[nodiscard]] std::string ResolveCookedPath(std::string_view LogicalOrHashKey) const;
    [[nodiscard]] const CookedModelEntry* FindModelPrefab(std::string_view SourceLogicalPath) const;

    // --- Humanoid Avatar Metadata (.avatar.json + heuristic skeleton fallback) ---
    [[nodiscard]] HumanoidAvatarPtr FindOrLoadAvatar(std::string_view AvatarOrSkeletonKey);
    void RegisterMemoryAvatar(std::string_view LogicalKey, HumanoidAvatarData Avatar);
    void ClearAvatarCache();

    // --- Mesh Assets ---
    [[nodiscard]] MeshAssetHandle RequestMeshAsync(std::string_view LogicalOrHashKey);
    [[nodiscard]] MeshAssetHandle LoadMeshSync(std::string_view LogicalOrHashKey);
    [[nodiscard]] MeshAssetHandle RegisterMemoryMesh(std::string_view LogicalKey, MeshAssetData Data);
    void RetainMesh(MeshAssetHandle Handle);
    void ReleaseMesh(MeshAssetHandle Handle);
    [[nodiscard]] AssetLoadState GetMeshState(MeshAssetHandle Handle) const;
    [[nodiscard]] MeshAssetPtr GetMesh(MeshAssetHandle Handle) const;
    [[nodiscard]] u32 GetMeshRefCount(MeshAssetHandle Handle) const;

    // --- Texture Assets ---
    [[nodiscard]] TextureAssetHandle RequestTextureAsync(std::string_view LogicalOrHashKey);
    [[nodiscard]] TextureAssetHandle LoadTextureSync(std::string_view LogicalOrHashKey);
    [[nodiscard]] TextureAssetHandle RegisterMemoryTexture(std::string_view LogicalKey, TextureAssetData Data);
    void RetainTexture(TextureAssetHandle Handle);
    void ReleaseTexture(TextureAssetHandle Handle);
    [[nodiscard]] AssetLoadState GetTextureState(TextureAssetHandle Handle) const;
    [[nodiscard]] TextureAssetPtr GetTexture(TextureAssetHandle Handle) const;
    [[nodiscard]] u32 GetTextureRefCount(TextureAssetHandle Handle) const;

    // --- Material Assets ---
    [[nodiscard]] MaterialAssetHandle RequestMaterialAsync(std::string_view LogicalOrHashKey);
    [[nodiscard]] MaterialAssetHandle LoadMaterialSync(std::string_view LogicalOrHashKey);
    [[nodiscard]] MaterialAssetHandle RegisterMemoryMaterial(std::string_view LogicalKey, MaterialAssetData Data);
    void RetainMaterial(MaterialAssetHandle Handle);
    void ReleaseMaterial(MaterialAssetHandle Handle);
    [[nodiscard]] AssetLoadState GetMaterialState(MaterialAssetHandle Handle) const;
    [[nodiscard]] MaterialAssetPtr GetMaterial(MaterialAssetHandle Handle) const;
    [[nodiscard]] u32 GetMaterialRefCount(MaterialAssetHandle Handle) const;

    // --- Skeleton Assets (plana::anim) ---
    [[nodiscard]] SkeletonAssetHandle RequestSkeletonAsync(std::string_view LogicalOrHashKey);
    [[nodiscard]] SkeletonAssetHandle LoadSkeletonSync(std::string_view LogicalOrHashKey);
    [[nodiscard]] SkeletonAssetHandle RegisterMemorySkeleton(std::string_view LogicalKey, SkeletonAssetData Data);
    void RetainSkeleton(SkeletonAssetHandle Handle);
    void ReleaseSkeleton(SkeletonAssetHandle Handle);
    [[nodiscard]] AssetLoadState GetSkeletonState(SkeletonAssetHandle Handle) const;
    [[nodiscard]] SkeletonAssetPtr GetSkeleton(SkeletonAssetHandle Handle) const;
    [[nodiscard]] u32 GetSkeletonRefCount(SkeletonAssetHandle Handle) const;

    // --- Animation Clip Assets (plana::anim) ---
    [[nodiscard]] AnimationAssetHandle RequestAnimationAsync(std::string_view LogicalOrHashKey);
    [[nodiscard]] AnimationAssetHandle LoadAnimationSync(std::string_view LogicalOrHashKey);
    [[nodiscard]] AnimationAssetHandle RegisterMemoryAnimation(std::string_view LogicalKey, AnimationAssetData Data);
    void RetainAnimation(AnimationAssetHandle Handle);
    void ReleaseAnimation(AnimationAssetHandle Handle);
    [[nodiscard]] AssetLoadState GetAnimationState(AnimationAssetHandle Handle) const;
    [[nodiscard]] AnimationAssetPtr GetAnimation(AnimationAssetHandle Handle) const;
    [[nodiscard]] u32 GetAnimationRefCount(AnimationAssetHandle Handle) const;

    // Wraps an already-retained handle (from Load*Sync / Request*Async / RegisterMemory*) into an
    // RAII AssetLease without incrementing its reference count a second time.
    [[nodiscard]] MeshLease AdoptLease(MeshAssetHandle Handle) noexcept;
    [[nodiscard]] TextureLease AdoptLease(TextureAssetHandle Handle) noexcept;
    [[nodiscard]] MaterialLease AdoptLease(MaterialAssetHandle Handle) noexcept;
    [[nodiscard]] SkeletonLease AdoptLease(SkeletonAssetHandle Handle) noexcept;
    [[nodiscard]] AnimationLease AdoptLease(AnimationAssetHandle Handle) noexcept;

    // Waits for all in-flight async asset read/parse jobs to finish (used in deterministic tests).
    void WaitAllPending();

    // Evicts Ready/Failed assets whose reference count dropped to 0. Returns evicted asset count.
    u32 CollectUnreferenced();

    [[nodiscard]] u32 GetPendingAsyncCount() const noexcept;
    [[nodiscard]] nlohmann::json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::asset
