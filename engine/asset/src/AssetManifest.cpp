#include "AssetManifest.h"

#include <format>
#include <mutex>
#include <optional>
#include <unordered_set>
#include <utility>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Log.h"

namespace plana::asset {

namespace {

[[nodiscard]] std::string_view ManifestRootOf(std::string_view ManifestLogicalPath) {
    const usize FileSlash = ManifestLogicalPath.rfind('/');
    if (FileSlash == std::string_view::npos) {
        return {};
    }
    const usize FolderSlash = ManifestLogicalPath.substr(0, FileSlash).rfind('/');
    return FolderSlash == std::string_view::npos ? std::string_view{} : ManifestLogicalPath.substr(0, FolderSlash + 1);
}

void ReadManifestAssets(
    core::JsonObjectReader& Assets,
    std::string_view ManifestRoot,
    std::unordered_map<std::string, CookedAssetEntry>& OutAssets
) {
    for (const std::string& Key : Assets.Keys()) {
        CookedAssetEntry Asset;
        if (const core::Json* Value = Assets.Take(Key); Value != nullptr && Value->IsObject()) {
            Assets.ReadObject(Key, [&Asset](core::JsonObjectReader& Entry) {
                std::string ContentHash;
                std::string Kind;
                Entry.ReadRequired("cooked_path", Asset.CookedPath);
                Entry.Read("content_hash", ContentHash);
                Entry.Read("kind", Kind);
                Asset.Kind = core::EnumFromName<AssetKind>(Kind).value_or(AssetKind::Unknown);
            });
        } else {
            Assets.Read(Key, Asset.CookedPath);
        }
        if (const std::string_view AssetKey = CheckAssetKey(Key); !AssetKey.empty() && !Asset.CookedPath.empty()) {
            Asset.CookedPath.insert(0, ManifestRoot);
            OutAssets[std::string(AssetKey)] = std::move(Asset);
        }
    }
}

void ReadManifestModelNode(core::JsonObjectReader& Reader, CookedModelNodeDescription& Out) {
    Reader.Read("name", Out.Name);
    Reader.Read("mesh", Out.MeshLogicalPath);
    Reader.Read("skeleton", Out.SkeletonLogicalPath);
    Reader.Read("materials", Out.MaterialSlotPaths);
    std::optional<std::vector<f32>> Matrix;
    Reader.Read("matrix", Matrix);
    if (Matrix) {
        if (Matrix->size() != 16u) {
            Reader.Fail("matrix", "must hold 16 numbers (column-major 4x4)");
            return;
        }
        for (usize Index = 0; Index < 16u; ++Index) {
            Out.LocalToModel[static_cast<glm::length_t>(Index / 4u)][static_cast<glm::length_t>(Index % 4u)] =
                (*Matrix)[Index];
        }
    }
}

void ReadManifestModels(core::JsonObjectReader& Models, std::unordered_map<std::string, CookedModelEntry>& OutModels) {
    for (const std::string& ModelKey : Models.Keys()) {
        CookedModelEntry Entry{};
        Models.ReadObject(ModelKey, [&Entry](core::JsonObjectReader& Model) {
            Model.Read("skeleton", Entry.SkeletonLogicalPath);
            Model.Read("avatar", Entry.AvatarLogicalPath);
            Model.Read("animations", Entry.AnimationLogicalPaths);
            Model.ReadRequiredArray("nodes", Entry.Nodes, ReadManifestModelNode);
        });
        Entry.SourceLogicalPath = CheckAssetKey(ModelKey);
        Entry.SkeletonLogicalPath = CheckAssetKey(Entry.SkeletonLogicalPath);
        Entry.AvatarLogicalPath = CheckAssetKey(Entry.AvatarLogicalPath);
        for (std::string& Animation : Entry.AnimationLogicalPaths) {
            Animation = CheckAssetKey(Animation);
        }
        for (CookedModelNodeDescription& Node : Entry.Nodes) {
            Node.MeshLogicalPath = CheckAssetKey(Node.MeshLogicalPath);
            Node.SkeletonLogicalPath = Node.SkeletonLogicalPath.empty() ? std::string_view(Entry.SkeletonLogicalPath)
                                                                        : CheckAssetKey(Node.SkeletonLogicalPath);
            for (std::string& Material : Node.MaterialSlotPaths) {
                Material = CheckAssetKey(Material);
            }
        }
        OutModels[Entry.SourceLogicalPath] = std::move(Entry);
    }
}

}  // namespace

std::string_view CheckAssetKey(std::string_view Key) {
    if (Key.empty()) {
        return {};
    }
    const bool HasRoot =
        (Key.starts_with("engine://") && Key.size() > 9u) || (Key.starts_with("game://") && Key.size() > 7u);
    if (HasRoot && Key.find('\\') == std::string_view::npos) {
        return Key;
    }
    static std::mutex WarnedMutex;
    static std::unordered_set<std::string> Warned;
    {
        std::scoped_lock Lock(WarnedMutex);
        if (Warned.size() < 256u && Warned.emplace(Key).second) {
            PLANA_LOG_ERROR(
                "Asset key '{}' does not name its content root; write it as 'engine://models/<model file>/...' "
                "or 'game://...' (python scripts/content/migrate_scenes.py converts old scenes)",
                Key
            );
        }
    }
    return {};
}

core::Result<AssetManifest> ReadAssetManifest(
    const platform::VirtualFileSystem& Vfs,
    std::string_view ManifestLogicalPath
) {
    const core::Result<core::Json> Root = Vfs.ReadJson(ManifestLogicalPath);
    if (!Root) {
        return core::Fail(Root.error().WithContext("asset manifest"));
    }
    core::JsonObjectReader Reader(*Root, "asset manifest");
    u32 SchemaVersion = 0;
    Reader.Read("schema_version", SchemaVersion);
    if (!Reader.HasError() && SchemaVersion != AssetManifestSchemaVersion) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            std::format(
                "asset manifest '{}' is schema_version {} (expected {}); build again to recook the assets",
                ManifestLogicalPath,
                SchemaVersion,
                AssetManifestSchemaVersion
            )
        );
    }

    AssetManifest Manifest;
    Reader.ReadObject("assets", [&Manifest, ManifestLogicalPath](core::JsonObjectReader& Assets) {
        ReadManifestAssets(Assets, ManifestRootOf(ManifestLogicalPath), Manifest.AssetsByKey);
    });
    Reader.ReadObject("models", [&Manifest](core::JsonObjectReader& Models) {
        ReadManifestModels(Models, Manifest.ModelsByKey);
    });
    if (const core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(Read.error().WithContext(std::format("malformed asset manifest '{}'", ManifestLogicalPath)));
    }
    return Manifest;
}

}  // namespace plana::asset
