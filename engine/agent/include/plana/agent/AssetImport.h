#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/asset/AssetTypes.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::agent {

enum class AssetImportKind : u8 {
    Model,
    Image,
    Sound,
    Video,
};

struct AssetImportParams {
    std::string SourcePath;
    std::string Target;
    bool Replace = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// One file on its way into the open game's content: copied, cooked, loaded, and a model given a prefab. Dropping it
// before it ended stops the cook and takes the copies back.
class AssetImport {
public:
    [[nodiscard]] static core::Result<AssetImport> Start(
        runtime::Runtime& TargetRuntime,
        const AssetImportParams& Params
    );
    // What was made, once the cook ended; empty while it runs.
    [[nodiscard]] std::optional<core::Result<core::Json>> TryFinish();

    AssetImport(const AssetImport&) = delete;
    AssetImport& operator=(const AssetImport&) = delete;
    AssetImport(AssetImport&&) noexcept;
    AssetImport& operator=(AssetImport&&) noexcept;
    ~AssetImport();

private:
    struct State;
    explicit AssetImport(std::unique_ptr<State> InSelf);

    std::unique_ptr<State> Self;
};

[[nodiscard]] std::optional<AssetImportKind> FindAssetImportKind(std::string_view Extension);
[[nodiscard]] std::string ExplainRefusedImport(std::string_view Extension);
[[nodiscard]] std::string ListAssetImportExtensions();
// The asset a file imported to Target (no extension) becomes.
[[nodiscard]] std::string MakeImportedAssetPath(std::string_view SourcePath, std::string_view Target);
// The files below a .gltf's folder that it names, which come with it.
[[nodiscard]] core::Result<std::vector<std::string>> ListGltfCompanions(const std::filesystem::path& Source);
[[nodiscard]] std::span<const std::string_view> ListAssetImportFolders(AssetImportKind Kind) noexcept;
[[nodiscard]] std::string MakeDefaultImportTarget(std::string_view SourcePath, AssetImportKind Kind);
// The components that show a cooked model: a skinned one plays its first clip, any other one can be stood on.
[[nodiscard]] core::Json MakeModelComponents(std::string_view Key, const asset::CookedModelEntry& Model);
[[nodiscard]] std::string_view AssetImportKindName(AssetImportKind Kind) noexcept;

}  // namespace plana::agent
