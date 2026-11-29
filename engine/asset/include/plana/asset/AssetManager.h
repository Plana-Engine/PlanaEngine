#pragma once

#include <functional>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "plana/asset/AssetTypes.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Types.h"
#include "plana/platform/FileSystem.h"

namespace plana::asset {

// CPU-only asynchronous runtime asset loader & reference-counted cache (plana::asset).
// Depends solely on plana::core and plana::platform (zero RHI/Vulkan dependency) so GPU-less
// Dedicated Servers and pure headless builds load collision/mesh/audio metadata identically.
class AssetManager {
public:
    AssetManager();
    ~AssetManager();

    AssetManager(const AssetManager&) = delete;
    AssetManager& operator=(const AssetManager&) = delete;

    bool Initialize(platform::VirtualFileSystem& InVfs, core::JobSystem& InJobs,
                    std::string_view ManifestLogicalPath = "cooked/asset_manifest.json");
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;

    // Reloads cooked/asset_manifest.json mapping logical source/hash keys to cooked .passet files.
    bool ReloadManifest(std::string_view ManifestLogicalPath = "cooked/asset_manifest.json");

    // Chunked asynchronous byte range read via VirtualFileSystem::ReadRange on JobSystem workers.
    core::JobHandle ReadChunkAsync(std::string_view LogicalOrPhysicalPath, u64 OffsetBytes,
                                   usize SizeBytes,
                                   std::function<void(ChunkReadResult&&)> CompletionCallback);

    // Resolves a logical path or ContentHash UUID string to a VFS-readable cooked container path.
    [[nodiscard]] std::string ResolveCookedPath(std::string_view LogicalOrHashKey) const;
    [[nodiscard]] const CookedModelEntry* FindModelPrefab(std::string_view SourceLogicalPath) const;

    // --- Mesh Assets ---
    [[nodiscard]] MeshAssetHandle RequestMeshAsync(std::string_view LogicalOrHashKey);
    [[nodiscard]] MeshAssetHandle LoadMeshSync(std::string_view LogicalOrHashKey);
    [[nodiscard]] MeshAssetHandle RegisterMemoryMesh(std::string_view LogicalKey,
                                                     MeshAssetData Data);
    void RetainMesh(MeshAssetHandle Handle);
    void ReleaseMesh(MeshAssetHandle Handle);
    [[nodiscard]] AssetLoadState GetMeshState(MeshAssetHandle Handle) const;
    [[nodiscard]] MeshAssetPtr GetMesh(MeshAssetHandle Handle) const;
    [[nodiscard]] u32 GetMeshRefCount(MeshAssetHandle Handle) const;

    // --- Texture Assets ---
    [[nodiscard]] TextureAssetHandle RequestTextureAsync(std::string_view LogicalOrHashKey);
    [[nodiscard]] TextureAssetHandle LoadTextureSync(std::string_view LogicalOrHashKey);
    [[nodiscard]] TextureAssetHandle RegisterMemoryTexture(std::string_view LogicalKey,
                                                           TextureAssetData Data);
    void RetainTexture(TextureAssetHandle Handle);
    void ReleaseTexture(TextureAssetHandle Handle);
    [[nodiscard]] AssetLoadState GetTextureState(TextureAssetHandle Handle) const;
    [[nodiscard]] TextureAssetPtr GetTexture(TextureAssetHandle Handle) const;
    [[nodiscard]] u32 GetTextureRefCount(TextureAssetHandle Handle) const;

    // --- Material Assets ---
    [[nodiscard]] MaterialAssetHandle RequestMaterialAsync(std::string_view LogicalOrHashKey);
    [[nodiscard]] MaterialAssetHandle LoadMaterialSync(std::string_view LogicalOrHashKey);
    [[nodiscard]] MaterialAssetHandle RegisterMemoryMaterial(std::string_view LogicalKey,
                                                             MaterialAssetData Data);
    void RetainMaterial(MaterialAssetHandle Handle);
    void ReleaseMaterial(MaterialAssetHandle Handle);
    [[nodiscard]] AssetLoadState GetMaterialState(MaterialAssetHandle Handle) const;
    [[nodiscard]] MaterialAssetPtr GetMaterial(MaterialAssetHandle Handle) const;
    [[nodiscard]] u32 GetMaterialRefCount(MaterialAssetHandle Handle) const;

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
