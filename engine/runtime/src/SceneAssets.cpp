#include "SceneAssets.h"

#include <algorithm>
#include <iterator>
#include <utility>

#include "plana/asset/AssetFormat.h"
#include "plana/core/Profiler.h"
#include "plana/core/Reflection.h"

namespace plana::runtime {

namespace {

[[nodiscard]] bool IsAssetPath(std::string_view Text) {
    return Text.starts_with("engine://") || Text.starts_with("game://");
}

void CollectAssetPaths(const core::Json& Value, std::vector<std::string>& OutPaths) {
    if (const std::string* Text = Value.AsString(); Text != nullptr && IsAssetPath(*Text)) {
        OutPaths.push_back(*Text);
    }
    for (const core::Json& Element : Value.Elements()) {
        CollectAssetPaths(Element, OutPaths);
    }
    for (const auto& [Key, Member] : Value.Members()) {
        CollectAssetPaths(Member, OutPaths);
    }
}

// Another scene is loaded only when the game goes there, and the UI has its own copies of its images.
[[nodiscard]] bool NamesAssetsOfThisScene(std::string_view Path) {
    return Path.ends_with(".json") && !Path.ends_with(".scene.json") && !Path.ends_with(".ui.json");
}

}  // namespace

std::vector<std::string> CollectWorldAssetPaths(const world::World& SourceWorld) {
    std::vector<std::string> Paths;
    for (const world::EntityId Entity : SourceWorld.GetAliveEntitiesSorted()) {
        CollectAssetPaths(SourceWorld.SerializeEntity(Entity, core::FieldFilter::Saved), Paths);
    }
    std::ranges::sort(Paths);
    const auto [First, Last] = std::ranges::unique(Paths);
    Paths.erase(First, Last);
    return Paths;
}

void SceneAssets::Clear() {
    SeenPaths.clear();
    Loading.clear();
    Loaded.clear();
    CustomShaders.clear();
}

void SceneAssets::AddWorld(const world::World& SourceWorld) {
    PLANA_PROFILE_SCOPE("SceneAssets::AddWorld");
    for (const std::string& Path : CollectWorldAssetPaths(SourceWorld)) {
        Add(Path);
    }
}

void SceneAssets::Add(std::string_view Path) {
    if (!IsAssetPath(Path) || !SeenPaths.emplace(Path).second) {
        return;
    }
    switch (Assets.GetCookedKind(Path)) {
        case asset::AssetKind::Mesh:
            Loading.emplace_back(Assets.LoadMeshAsync(Path));
            return;
        case asset::AssetKind::Texture:
            Loading.emplace_back(Assets.LoadTextureAsync(Path));
            return;
        case asset::AssetKind::Material:
            Loading.emplace_back(Assets.LoadMaterialAsync(Path));
            return;
        case asset::AssetKind::Skeleton:
            Loading.emplace_back(Assets.LoadSkeletonAsync(Path));
            return;
        case asset::AssetKind::Animation:
            Loading.emplace_back(Assets.LoadAnimationAsync(Path));
            return;
        case asset::AssetKind::Terrain:
            Loading.emplace_back(Assets.LoadTerrainAsync(Path));
            return;
        case asset::AssetKind::Unknown:
        case asset::AssetKind::Environment:
        case asset::AssetKind::Audio:
        case asset::AssetKind::Video:
        case asset::AssetKind::WaterFlow:
        case asset::AssetKind::SeaShore:
            break;
    }
    if (const asset::CookedModelEntry* const Model = Assets.FindCookedModel(Path)) {
        AddModel(*Model);
        return;
    }
    if (!NamesAssetsOfThisScene(Path)) {
        return;
    }
    // Whoever uses the file reports what is wrong with it.
    if (const core::Result<core::Json> Root = Vfs.ReadJson(Path)) {
        AddFrom(*Root);
    }
}

// The model's animations are left to who plays them by name: a character library has hundreds.
void SceneAssets::AddModel(const asset::CookedModelEntry& Model) {
    Add(Model.SkeletonLogicalPath);
    for (const asset::CookedModelNodeDescription& Node : Model.Nodes) {
        Add(Node.MeshLogicalPath);
        Add(Node.SkeletonLogicalPath);
        for (const std::string& Path : Node.MaterialSlotPaths) {
            Add(Path);
        }
    }
}

void SceneAssets::AddFrom(const core::Json& Value) {
    std::vector<std::string> Paths;
    CollectAssetPaths(Value, Paths);
    for (const std::string& Path : Paths) {
        Add(Path);
    }
}

void SceneAssets::AddWhatIsNamedBy(const Lease& Asset) {
    if (const auto* const Mesh = std::get_if<asset::MeshLease>(&Asset)) {
        if (const asset::MeshAssetPtr Data = Assets.TryGetMesh(Mesh->Get())) {
            for (const std::string& Path : Data->MaterialSlotPaths) {
                Add(Path);
            }
        }
    } else if (const auto* const Material = std::get_if<asset::MaterialLease>(&Asset)) {
        if (const asset::MaterialAssetPtr Data = Assets.TryGetMaterial(Material->Get())) {
            for (const std::string& Path : Data->TexturePaths.BySlot) {
                Add(Path);
            }
            const std::string& Shader = Data->CustomShaderPath;
            if (!Shader.empty() && !std::ranges::contains(CustomShaders, Shader)) {
                CustomShaders.push_back(Shader);
            }
        }
    }
}

bool SceneAssets::Update() {
    std::vector<Lease> Done;
    do {
        const auto [First, Last] = std::ranges::partition(Loading, [this](const Lease& Asset) {
            return std::visit(
                [this](const auto& Held) {
                    return Assets.GetState(Held.Get()) == asset::AssetLoadState::Loading;
                },
                Asset
            );
        });
        Done.assign(std::make_move_iterator(First), std::make_move_iterator(Last));
        Loading.erase(First, Last);
        for (Lease& Asset : Done) {
            AddWhatIsNamedBy(Asset);
            Loaded.push_back(std::move(Asset));
        }
    } while (!Done.empty());
    return Loading.empty();
}

}  // namespace plana::runtime
