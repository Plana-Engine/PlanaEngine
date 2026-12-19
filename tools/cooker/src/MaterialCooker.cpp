#include "plana/cooker/MaterialCooker.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "CookerFiles.h"
#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetTypes.h"
#include "plana/asset/MaterialRule.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/core/AsciiText.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Uuid.h"

namespace plana::cooker {

namespace {

inline constexpr std::string_view MaterialFileSuffix = ".material.json";
inline constexpr u32 MaterialInstanceSchemaVersion = 1u;
inline constexpr usize MaxParentDepth = 16u;

inline constexpr std::array<std::string_view, 23> MaterialInstanceOwnKeys = {
    "schema_version",
    "parent",
    "base_color",
    "emissive",
    "metallic",
    "roughness",
    "normal_scale",
    "occlusion_strength",
    "alpha_mode",
    "alpha_cutoff",
    "double_sided",
    "custom_shader",
    "albedo_texture",
    "normal_texture",
    "orm_texture",
    "emissive_texture",
    "custom_texture",
    "ramp_texture",
    "face_sdf_texture",
    "matcap_texture",
    "detail_normal_texture",
    "toon_control_texture",
    "source_name",
};

[[nodiscard]] bool IsKnownMaterialInstanceKey(std::string_view Key) noexcept {
    if (asset::IsMaterialRuleField(Key)) {
        return true;
    }
    return std::ranges::find(MaterialInstanceOwnKeys, Key) != MaterialInstanceOwnKeys.end();
}

[[nodiscard]] core::Result<core::Json> ParseJsonFile(const std::filesystem::path& FilePath) {
    std::ifstream Input(FilePath, std::ios::binary);
    if (!Input.is_open()) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("Cannot open material file '{}'", PathToUtf8(FilePath))
        );
    }
    std::string Text((std::istreambuf_iterator<char>(Input)), std::istreambuf_iterator<char>());
    std::string ParseError;
    std::optional<core::Json> Parsed = core::Json::Parse(Text, &ParseError);
    if (!Parsed) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("Invalid JSON in '{}': {}", PathToUtf8(FilePath), ParseError)
        );
    }
    if (!Parsed->IsObject()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("Material file '{}' must contain a JSON object", PathToUtf8(FilePath))
        );
    }
    return std::move(*Parsed);
}

void ReadColorArray(core::JsonObjectReader& Reader, std::string_view Key, std::span<f32> OutValues, usize MinCount) {
    std::optional<std::vector<f32>> Values;
    Reader.Read(Key, Values);
    if (!Values) {
        return;
    }
    if (Values->size() < MinCount || Values->size() > OutValues.size()) {
        Reader.Fail(Key, std::format("must have {} to {} numbers", MinCount, OutValues.size()));
        return;
    }
    for (usize Index = 0; Index < Values->size(); ++Index) {
        if (!std::isfinite((*Values)[Index])) {
            Reader.Fail(Key, "must contain finite numbers");
            return;
        }
        OutValues[Index] = (*Values)[Index];
    }
}

void ReadTexturePathField(core::JsonObjectReader& Reader, std::string_view Key, std::string& OutPath) {
    std::optional<std::string> Path;
    Reader.Read(Key, Path);
    if (!Path) {
        return;
    }
    if (Path->empty()) {
        OutPath.clear();
        return;
    }
    if (const std::string Problem = core::CheckAssetPathForm(core::AssetPathKind::Texture, *Path); !Problem.empty()) {
        Reader.Fail(Key, Problem);
        return;
    }
    OutPath = std::move(*Path);
}

void ReadCustomShaderField(core::JsonObjectReader& Reader, std::string& OutPath) {
    std::optional<std::string> Path;
    Reader.Read("custom_shader", Path);
    if (!Path) {
        return;
    }
    if (Path->empty()) {
        OutPath.clear();
        return;
    }
    if (!HasContentRoot(*Path)) {
        Reader.Fail("custom_shader", MissingContentRootError(*Path));
        return;
    }
    if (Path->find('\\') != std::string::npos || Path->find("..") != std::string::npos) {
        Reader.Fail("custom_shader", "must use forward slashes without '..'");
        return;
    }
    const std::string Lower = ToLowerAscii(*Path);
    if (!Lower.ends_with(".slang")) {
        Reader.Fail("custom_shader", "must name a .slang file");
        return;
    }
    OutPath = std::move(*Path);
}

void ApplyScalarAndAlphaFields(core::JsonObjectReader& Reader, asset::MaterialBinaryDescription& Description) {
    ReadColorArray(Reader, "base_color", Description.BaseColorFactor, 3u);
    ReadColorArray(Reader, "emissive", Description.EmissiveFactor, 3u);
    Reader.Read("metallic", Description.MetallicFactor);
    Reader.Read("roughness", Description.RoughnessFactor);
    Reader.Read("normal_scale", Description.NormalScale);
    Reader.Read("occlusion_strength", Description.OcclusionStrength);
    Reader.Read("alpha_cutoff", Description.AlphaCutoff);

    std::optional<bool> DoubleSided;
    Reader.Read("double_sided", DoubleSided);
    if (DoubleSided) {
        Description.DoubleSided = *DoubleSided ? 1u : 0u;
    }

    std::optional<std::string> AlphaModeName;
    Reader.Read("alpha_mode", AlphaModeName);
    if (AlphaModeName) {
        const std::string LowerMode = ToLowerAscii(*AlphaModeName);
        if (LowerMode == "opaque") {
            Description.AlphaMode = asset::MaterialAlphaMode::Opaque;
        } else if (LowerMode == "mask") {
            Description.AlphaMode = asset::MaterialAlphaMode::Mask;
        } else if (LowerMode == "blend") {
            Description.AlphaMode = asset::MaterialAlphaMode::Blend;
        } else {
            Reader.Fail("alpha_mode", "must be Opaque, Mask or Blend");
        }
    }
}

[[nodiscard]] core::Result<void> ApplyMaterialInstanceJson(
    const core::Json& Document,
    std::string_view ErrorPath,
    asset::MaterialAssetData& InOutMaterial
) {
    for (const auto& [Key, Value] : Document.Members()) {
        (void)Value;
        if (!IsKnownMaterialInstanceKey(Key)) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("{}: unknown key '{}'", ErrorPath, Key));
        }
    }

    core::JsonObjectReader Reader(Document, std::string(ErrorPath), core::JsonObjectReader::UnknownKeys::Allow);
    std::optional<u32> SchemaVersion;
    Reader.Read("schema_version", SchemaVersion);
    if (SchemaVersion && *SchemaVersion != MaterialInstanceSchemaVersion) {
        Reader.Fail(
            "schema_version",
            std::format("unsupported schema_version {} (expected {})", *SchemaVersion, MaterialInstanceSchemaVersion)
        );
    }

    Reader.Read("source_name", InOutMaterial.SourceName);
    ApplyScalarAndAlphaFields(Reader, InOutMaterial.Description);
    ReadCustomShaderField(Reader, InOutMaterial.CustomShaderPath);

    ReadTexturePathField(Reader, "albedo_texture", InOutMaterial.AlbedoTexturePath);
    ReadTexturePathField(Reader, "normal_texture", InOutMaterial.NormalTexturePath);
    ReadTexturePathField(Reader, "orm_texture", InOutMaterial.OrmTexturePath);
    ReadTexturePathField(Reader, "emissive_texture", InOutMaterial.EmissiveTexturePath);
    ReadTexturePathField(Reader, "custom_texture", InOutMaterial.CustomTexturePath);
    ReadTexturePathField(Reader, "ramp_texture", InOutMaterial.RampTexturePath);
    ReadTexturePathField(Reader, "face_sdf_texture", InOutMaterial.FaceSdfTexturePath);
    ReadTexturePathField(Reader, "matcap_texture", InOutMaterial.MatCapTexturePath);
    ReadTexturePathField(Reader, "detail_normal_texture", InOutMaterial.DetailNormalTexturePath);
    ReadTexturePathField(Reader, "toon_control_texture", InOutMaterial.ToonControlTexturePath);

    if (core::Result<void> Status = Reader.Finish(); !Status) {
        return Status;
    }

    core::Result<asset::MaterialBinaryDescription> WithRules =
        asset::ApplyMaterialRuleFields(Document, InOutMaterial.Description, ErrorPath);
    if (!WithRules) {
        return core::Fail(std::move(WithRules).error());
    }
    InOutMaterial.Description = *WithRules;
    return {};
}

[[nodiscard]] std::filesystem::path FindContentRootAncestor(const std::filesystem::path& FilePath) {
    std::filesystem::path Current = FilePath.parent_path();
    while (!Current.empty()) {
        if (Current.filename() == "content") {
            return Current;
        }
        const std::filesystem::path Parent = Current.parent_path();
        if (Parent == Current) {
            break;
        }
        Current = Parent;
    }
    return {};
}

[[nodiscard]] core::Result<std::filesystem::path> ResolveParentMaterialPath(
    const std::filesystem::path& ChildPath,
    std::string_view ParentReference
) {
    if (ParentReference.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "parent must not be empty");
    }
    if (ParentReference.find('\\') != std::string_view::npos) {
        return core::Fail(core::ErrorCode::InvalidData, "parent must use forward slashes");
    }

    constexpr std::string_view GamePrefix = "game://";
    constexpr std::string_view EnginePrefix = "engine://";
    if (ParentReference.starts_with(GamePrefix) || ParentReference.starts_with(EnginePrefix)) {
        const std::string_view Relative = ParentReference.starts_with(GamePrefix)
            ? ParentReference.substr(GamePrefix.size())
            : ParentReference.substr(EnginePrefix.size());
        if (Relative.find("..") != std::string_view::npos) {
            return core::Fail(core::ErrorCode::InvalidData, "parent must not contain '..'");
        }
        const std::filesystem::path ContentRoot = FindContentRootAncestor(ChildPath);
        if (ContentRoot.empty()) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format(
                    "Cannot resolve '{}' because '{}' is not inside a content/ directory",
                    ParentReference,
                    PathToUtf8(ChildPath)
                )
            );
        }
        std::filesystem::path Candidate = ContentRoot / Utf8ToPath(Relative);
        if (!IsMaterialInstanceFileName(PathToUtf8(Candidate.filename()))) {
            Candidate += MaterialFileSuffix;
        }
        return Candidate;
    }

    const std::filesystem::path RelativePath = Utf8ToPath(ParentReference);
    if (RelativePath.is_absolute()) {
        return core::Fail(core::ErrorCode::InvalidData, "parent must be a relative path or content:// path");
    }
    std::filesystem::path Candidate = ChildPath.parent_path() / RelativePath;
    if (!IsMaterialInstanceFileName(PathToUtf8(Candidate.filename()))) {
        Candidate += MaterialFileSuffix;
    }
    return Candidate;
}

[[nodiscard]] core::Result<void> LoadMaterialHierarchy(
    const std::filesystem::path& FilePath,
    usize Depth,
    std::set<std::string, std::less<>>& ActiveChain,
    asset::MaterialAssetData& InOutMaterial
) {
    if (Depth > MaxParentDepth) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("Material parent chain exceeds maximum depth of {}", MaxParentDepth)
        );
    }

    std::error_code Ec;
    const std::filesystem::path CanonicalPath = std::filesystem::weakly_canonical(FilePath, Ec);
    const std::string CanonicalKey = PathToUtf8(Ec ? FilePath : CanonicalPath);
    if (!ActiveChain.insert(CanonicalKey).second) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("Circular material parent reference involving '{}'", PathToUtf8(FilePath))
        );
    }

    const core::Result<core::Json> Document = ParseJsonFile(FilePath);
    if (!Document) {
        return core::Fail(Document.error());
    }

    if (const core::Json* ParentValue = Document->Find("parent"); ParentValue != nullptr && !ParentValue->IsNull()) {
        const std::string* ParentText = ParentValue->AsString();
        if (ParentText == nullptr) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("{}: 'parent' must be a string", PathToUtf8(FilePath))
            );
        }
        const core::Result<std::filesystem::path> ParentPath = ResolveParentMaterialPath(FilePath, *ParentText);
        if (!ParentPath) {
            return core::Fail(ParentPath.error().WithContext(PathToUtf8(FilePath)));
        }
        if (core::Result<void> ParentLoaded =
                LoadMaterialHierarchy(*ParentPath, Depth + 1u, ActiveChain, InOutMaterial);
            !ParentLoaded) {
            return ParentLoaded;
        }
    }

    const core::Result<void> Applied = ApplyMaterialInstanceJson(*Document, PathToUtf8(FilePath), InOutMaterial);
    ActiveChain.erase(CanonicalKey);
    return Applied;
}

[[nodiscard]] std::string StemWithoutMaterialSuffix(const std::filesystem::path& FilePath) {
    const std::string FileName = PathToUtf8(FilePath.filename());
    if (IsMaterialInstanceFileName(FileName) && FileName.size() > MaterialFileSuffix.size()) {
        return FileName.substr(0, FileName.size() - MaterialFileSuffix.size());
    }
    return PathToUtf8(FilePath.stem());
}

}  // namespace

bool IsMaterialInstanceFileName(std::string_view FileName) noexcept {
    const std::string Lower = ToLowerAscii(FileName);
    return Lower.size() > MaterialFileSuffix.size() && Lower.ends_with(MaterialFileSuffix);
}

core::Result<MaterialCookSummary> CookMaterialFile(
    std::string_view InputMaterialPath,
    std::string_view OutputCookedDirectory,
    const MaterialCookOptions& Options
) {
    const std::filesystem::path InPath = Utf8ToPath(InputMaterialPath);
    std::error_code Ec;
    if (!std::filesystem::is_regular_file(InPath, Ec)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("Material file not found: '{}'", InputMaterialPath));
    }

    const std::string Stem = StemWithoutMaterialSuffix(InPath);
    const std::string LogicalKey =
        Options.LogicalKey.empty() ? std::format("engine://materials/{}", Stem) : Options.LogicalKey;
    if (!HasContentRoot(LogicalKey)) {
        return core::Fail(core::ErrorCode::InvalidData, MissingContentRootError(LogicalKey));
    }

    asset::MaterialAssetData Material{};
    Material.LogicalPath = LogicalKey;
    Material.SourceName = Stem;

    std::set<std::string, std::less<>> ActiveChain;
    if (core::Result<void> Loaded = LoadMaterialHierarchy(InPath, 0u, ActiveChain, Material); !Loaded) {
        return core::Fail(std::move(Loaded).error());
    }

    const core::Result<CookedMaterial> Cooked = CookMaterialData(Material, core::Uuid::FromName(LogicalKey));
    if (!Cooked) {
        return core::Fail(Cooked.error());
    }

    const core::Result<CookedFile> Written = WriteCookedAsset(
        Utf8ToPath(OutputCookedDirectory),
        LogicalKey,
        asset::AssetKind::Material,
        Cooked->ContentHash,
        Cooked->ContainerBytes,
        Options.ForceRecook
    );
    if (!Written) {
        return core::Fail(Written.error());
    }

    return MaterialCookSummary{
        .LogicalKey = LogicalKey,
        .CookedRelativePath = Written->CookedRelativePath,
        .ManifestPath = Written->ManifestPath,
        .CustomShaderPath = Material.CustomShaderPath,
        .SkippedUpToDate = Written->SkippedUpToDate,
    };
}

}  // namespace plana::cooker
