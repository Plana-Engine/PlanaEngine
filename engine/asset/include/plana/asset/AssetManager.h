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

    [[nodiscard]] core::Result<void> ReloadManifest(
        std::string_view ManifestLogicalPath = "cooked/asset_manifest.json"
    );

    core::JobHandle ReadChunkAsync(
        std::string_view LogicalOrPhysicalPath,
        u64 OffsetBytes,
        usize SizeBytes,
        std::function<void(ChunkReadResult&&)> CompletionCallback
    );

    [[nodiscard]] std::string ResolveCookedPath(std::string_view LogicalOrHashKey) const;
    [[nodiscard]] const CookedModelEntry* FindModelPrefab(std::string_view SourceLogicalPath) const;

    [[nodiscard]] HumanoidAvatarPtr FindOrLoadAvatar(std::string_view AvatarOrSkeletonKey);
    void RegisterMemoryAvatar(std::string_view LogicalKey, HumanoidAvatarData Avatar);

    [[nodiscard]] MeshLease LoadMeshAsync(std::string_view LogicalOrHashKey);
    [[nodiscard]] MeshLease LoadMeshSync(std::string_view LogicalOrHashKey);
    [[nodiscard]] MeshLease RegisterMemoryMesh(std::string_view LogicalKey, MeshAssetData Data);
    [[nodiscard]] AssetLoadState GetMeshState(MeshAssetHandle Handle) const;
    [[nodiscard]] MeshAssetPtr GetMesh(MeshAssetHandle Handle) const;
    [[nodiscard]] u32 GetMeshRefCount(MeshAssetHandle Handle) const;

    [[nodiscard]] TextureLease LoadTextureAsync(std::string_view LogicalOrHashKey);
    [[nodiscard]] TextureLease LoadTextureSync(std::string_view LogicalOrHashKey);
    [[nodiscard]] TextureLease RegisterMemoryTexture(std::string_view LogicalKey, TextureAssetData Data);
    [[nodiscard]] AssetLoadState GetTextureState(TextureAssetHandle Handle) const;
    [[nodiscard]] TextureAssetPtr GetTexture(TextureAssetHandle Handle) const;
    [[nodiscard]] u32 GetTextureRefCount(TextureAssetHandle Handle) const;

    [[nodiscard]] MaterialLease LoadMaterialAsync(std::string_view LogicalOrHashKey);
    [[nodiscard]] MaterialLease LoadMaterialSync(std::string_view LogicalOrHashKey);
    [[nodiscard]] MaterialLease RegisterMemoryMaterial(std::string_view LogicalKey, MaterialAssetData Data);
    [[nodiscard]] AssetLoadState GetMaterialState(MaterialAssetHandle Handle) const;
    [[nodiscard]] MaterialAssetPtr GetMaterial(MaterialAssetHandle Handle) const;
    [[nodiscard]] u32 GetMaterialRefCount(MaterialAssetHandle Handle) const;

    [[nodiscard]] SkeletonLease LoadSkeletonAsync(std::string_view LogicalOrHashKey);
    [[nodiscard]] SkeletonLease LoadSkeletonSync(std::string_view LogicalOrHashKey);
    [[nodiscard]] SkeletonLease RegisterMemorySkeleton(std::string_view LogicalKey, SkeletonAssetData Data);
    [[nodiscard]] AssetLoadState GetSkeletonState(SkeletonAssetHandle Handle) const;
    [[nodiscard]] SkeletonAssetPtr GetSkeleton(SkeletonAssetHandle Handle) const;
    [[nodiscard]] u32 GetSkeletonRefCount(SkeletonAssetHandle Handle) const;

    [[nodiscard]] AnimationLease LoadAnimationAsync(std::string_view LogicalOrHashKey);
    [[nodiscard]] AnimationLease LoadAnimationSync(std::string_view LogicalOrHashKey);
    [[nodiscard]] AnimationLease RegisterMemoryAnimation(std::string_view LogicalKey, AnimationAssetData Data);
    [[nodiscard]] AssetLoadState GetAnimationState(AnimationAssetHandle Handle) const;
    [[nodiscard]] AnimationAssetPtr GetAnimation(AnimationAssetHandle Handle) const;
    [[nodiscard]] u32 GetAnimationRefCount(AnimationAssetHandle Handle) const;

    void Wait(MeshAssetHandle Handle);
    void Wait(TextureAssetHandle Handle);
    void Wait(MaterialAssetHandle Handle);
    void Wait(SkeletonAssetHandle Handle);
    void Wait(AnimationAssetHandle Handle);
    void WaitAllPending();

    u32 CollectUnreferenced();

    [[nodiscard]] u32 GetPendingAsyncCount() const noexcept;
    [[nodiscard]] core::Json Inspect() const;

private:
    template <typename HandleType>
    friend class AssetLease;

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
