#include "CookerFiles.h"

#include <atomic>
#include <fstream>
#include <nlohmann/json.hpp>

#include "plana/core/CanonicalJson.h"

namespace plana::cooker {

namespace {

std::atomic<u64> TempFileCounter{1};

}  // namespace

std::filesystem::path Utf8ToPath(std::string_view Utf8) {
    const std::u8string_view U8View(reinterpret_cast<const char8_t*>(Utf8.data()), Utf8.size());
    return {U8View};
}

std::string PathToUtf8(const std::filesystem::path& Path) {
    const std::u8string U8Str = Path.generic_u8string();
    return {reinterpret_cast<const char*>(U8Str.data()), U8Str.size()};
}

bool WriteFileAtomic(const std::filesystem::path& TargetPath, std::span<const u8> Bytes) {
    std::error_code Ec;
    if (TargetPath.has_parent_path()) {
        std::filesystem::create_directories(TargetPath.parent_path(), Ec);
    }
    std::filesystem::path TempPath = TargetPath;
    TempPath += ".tmp.cook." + std::to_string(TempFileCounter.fetch_add(1, std::memory_order_relaxed));
    {
        std::ofstream Out(TempPath, std::ios::binary | std::ios::trunc);
        if (!Out.is_open()) {
            return false;
        }
        Out.write(reinterpret_cast<const char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
        if (!Out.good()) {
            Out.close();
            std::filesystem::remove(TempPath, Ec);
            return false;
        }
    }
    std::filesystem::rename(TempPath, TargetPath, Ec);
    if (Ec) {
        std::filesystem::remove(TargetPath, Ec);
        Ec.clear();
        std::filesystem::rename(TempPath, TargetPath, Ec);
        if (Ec) {
            std::filesystem::remove(TempPath, Ec);
            return false;
        }
    }
    return true;
}

CookedFileResult WriteCookedAsset(
    const std::filesystem::path& OutputDir,
    std::string_view LogicalKey,
    asset::AssetKind Kind,
    const core::Uuid& ContentHash,
    std::span<const u8> ContainerBytes,
    bool Force
) {
    CookedFileResult Result{};
    const std::string FileName = ContentHash.ToString() + ".passet";
    const std::filesystem::path PhysicalOut = OutputDir / FileName;
    std::error_code Ec;
    if (!Force && std::filesystem::exists(PhysicalOut, Ec) &&
        std::filesystem::file_size(PhysicalOut, Ec) == ContainerBytes.size()) {
        Result.SkippedUpToDate = true;
    } else if (!WriteFileAtomic(PhysicalOut, ContainerBytes)) {
        Result.ErrorMessage = "failed writing cooked file: " + PathToUtf8(PhysicalOut);
        return Result;
    }
    Result.CookedRelativePath = "cooked/" + FileName;

    // Same layout as the glTF cooker's manifest: assets / models.
    const std::filesystem::path ManifestFile = OutputDir / "asset_manifest.json";
    Result.ManifestPath = PathToUtf8(ManifestFile);
    nlohmann::json Manifest{
        {"schema_version", 1},
        {"assets", nlohmann::json::object()},
        {"models", nlohmann::json::object()},
    };
    if (std::filesystem::exists(ManifestFile, Ec)) {
        std::ifstream Existing(ManifestFile);
        const nlohmann::json Parsed = nlohmann::json::parse(Existing, nullptr, false);
        if (Parsed.is_object()) {
            for (const char* Key : {"assets", "models"}) {
                if (Parsed.contains(Key) && Parsed[Key].is_object()) {
                    Manifest[Key] = Parsed[Key];
                }
            }
        }
    }
    Manifest["assets"][std::string(LogicalKey)] = {
        {"cooked_path", Result.CookedRelativePath},
        {"content_hash", ContentHash.ToString()},
        {"kind", asset::AssetKindToString(Kind)},
    };
    const std::string ManifestText = core::ToCanonicalJsonText(Manifest);
    if (!WriteFileAtomic(
            ManifestFile,
            std::span(reinterpret_cast<const u8*>(ManifestText.data()), ManifestText.size())
        )) {
        Result.ErrorMessage = "failed writing manifest: " + Result.ManifestPath;
        return Result;
    }
    Result.Success = true;
    return Result;
}

}  // namespace plana::cooker
