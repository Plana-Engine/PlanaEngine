#include "CookerFiles.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>

#include "plana/core/CanonicalJson.h"

namespace plana::cooker {

std::string ToLowerAscii(std::string_view Text) {
    std::string Lower(Text);
    std::ranges::transform(Lower, Lower.begin(), [](unsigned char Ch) {
        return static_cast<char>(std::tolower(Ch));
    });
    return Lower;
}

std::string ResolveModelPrefix(std::string_view Requested, const std::filesystem::path& ModelPath) {
    std::string Prefix = Requested.empty() ? ("models/" + PathToUtf8(ModelPath.stem())) : std::string(Requested);
    std::ranges::replace(Prefix, '\\', '/');
    while (!Prefix.empty() && Prefix.back() == '/') {
        Prefix.pop_back();
    }
    return Prefix;
}

std::string CookedMeshKey(std::string_view ModelPrefix, usize MeshIndex) {
    return std::format("{}/mesh_{}", ModelPrefix, MeshIndex);
}

std::string CookedFileName(const core::Uuid& ContentHash) {
    return ContentHash.ToString() + ".passet";
}

CookedFileWrite WriteCookedFile(
    const std::filesystem::path& OutputDirectory,
    const core::Uuid& ContentHash,
    std::span<const u8> ContainerBytes,
    bool Force
) {
    const std::filesystem::path PhysicalOut = OutputDirectory / CookedFileName(ContentHash);
    std::error_code Ec;
    if (!Force && std::filesystem::exists(PhysicalOut, Ec) &&
        std::filesystem::file_size(PhysicalOut, Ec) == ContainerBytes.size()) {
        return CookedFileWrite::SkippedUpToDate;
    }
    return WriteFileAtomic(PhysicalOut, ContainerBytes) ? CookedFileWrite::Written : CookedFileWrite::Failed;
}

std::filesystem::path ManifestPathIn(const std::filesystem::path& OutputDirectory) {
    return OutputDirectory / "asset_manifest.json";
}

nlohmann::json LoadManifest(const std::filesystem::path& ManifestFile) {
    nlohmann::json Manifest{
        {"schema_version", 1},
        {"assets", nlohmann::json::object()},
        {"models", nlohmann::json::object()},
    };
    std::error_code Ec;
    if (!std::filesystem::exists(ManifestFile, Ec)) {
        return Manifest;
    }
    std::ifstream Existing(ManifestFile);
    if (!Existing.is_open()) {
        return Manifest;
    }
    const nlohmann::json Parsed = nlohmann::json::parse(Existing, nullptr, false);
    if (Parsed.is_object()) {
        for (const char* Key : {"assets", "models"}) {
            if (Parsed.contains(Key) && Parsed[Key].is_object()) {
                Manifest[Key] = Parsed[Key];
            }
        }
    }
    return Manifest;
}

nlohmann::json ManifestAssetEntry(const core::Uuid& ContentHash, asset::AssetKind Kind) {
    return {
        {"cooked_path", "cooked/" + CookedFileName(ContentHash)},
        {"content_hash", ContentHash.ToString()},
        {"kind", asset::AssetKindToString(Kind)},
    };
}

bool WriteManifest(const std::filesystem::path& ManifestFile, const nlohmann::json& Manifest) {
    const std::string Text = core::ToCanonicalJsonText(Manifest);
    return WriteFileAtomic(ManifestFile, std::span(reinterpret_cast<const u8*>(Text.data()), Text.size()));
}

CookedFileResult WriteCookedAsset(
    const std::filesystem::path& OutputDirectory,
    std::string_view LogicalKey,
    asset::AssetKind Kind,
    const core::Uuid& ContentHash,
    std::span<const u8> ContainerBytes,
    bool Force
) {
    CookedFileResult Result{};
    const CookedFileWrite Write = WriteCookedFile(OutputDirectory, ContentHash, ContainerBytes, Force);
    if (Write == CookedFileWrite::Failed) {
        Result.ErrorMessage =
            "failed writing cooked file: " + PathToUtf8(OutputDirectory / CookedFileName(ContentHash));
        return Result;
    }
    Result.SkippedUpToDate = (Write == CookedFileWrite::SkippedUpToDate);
    Result.CookedRelativePath = "cooked/" + CookedFileName(ContentHash);

    const std::filesystem::path ManifestFile = ManifestPathIn(OutputDirectory);
    Result.ManifestPath = PathToUtf8(ManifestFile);
    nlohmann::json Manifest = LoadManifest(ManifestFile);
    Manifest["assets"][std::string(LogicalKey)] = ManifestAssetEntry(ContentHash, Kind);
    if (!WriteManifest(ManifestFile, Manifest)) {
        Result.ErrorMessage = "failed writing manifest: " + Result.ManifestPath;
        return Result;
    }
    Result.Success = true;
    return Result;
}

}  // namespace plana::cooker
