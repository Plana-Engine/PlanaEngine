#pragma once

#include <set>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "plana/asset/AssetManager.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/World.h"

namespace plana::runtime {

// Every engine:// and game:// path the entities name, sorted, each once.
[[nodiscard]] std::vector<std::string> CollectWorldAssetPaths(const world::World& SourceWorld);

// Loads what a scene names before the scene uses it: what its entities name, and what the files behind that name in
// turn (a prefab's mesh, the mesh's materials, their textures). Holds all of it while the scene is open.
class SceneAssets {
public:
    SceneAssets(const platform::VirtualFileSystem& InVfs, asset::AssetManager& InAssets)
        : Vfs(InVfs)
        , Assets(InAssets) {}

    void Clear();
    void AddWorld(const world::World& SourceWorld);

    // True once nothing is loading. An asset that failed to load is not waited for.
    [[nodiscard]] bool Update();

    // The materials' own shaders, as far as the materials are loaded.
    [[nodiscard]] const std::vector<std::string>& GetCustomShaders() const noexcept {
        return CustomShaders;
    }

    [[nodiscard]] u32 GetCount() const noexcept {
        return static_cast<u32>(Loading.size() + Loaded.size());
    }
    [[nodiscard]] u32 GetLoadedCount() const noexcept {
        return static_cast<u32>(Loaded.size());
    }

private:
    using Lease = std::variant<
        asset::MeshLease,
        asset::TextureLease,
        asset::MaterialLease,
        asset::SkeletonLease,
        asset::AnimationLease,
        asset::TerrainLease>;

    void Add(std::string_view Path);
    void AddModel(const asset::CookedModelEntry& Model);
    void AddFrom(const core::Json& Value);
    void AddWhatIsNamedBy(const Lease& Asset);

    const platform::VirtualFileSystem& Vfs;
    asset::AssetManager& Assets;
    std::set<std::string, std::less<>> SeenPaths;
    std::vector<Lease> Loading;
    std::vector<Lease> Loaded;
    std::vector<std::string> CustomShaders;
};

}  // namespace plana::runtime
