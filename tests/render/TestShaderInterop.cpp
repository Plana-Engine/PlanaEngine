#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/core/Types.h"
#include "plana/render/ShaderInterop.h"

namespace {

std::filesystem::path GetShaderSourceDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return std::filesystem::path{PLANA_TEST_CONTENT_DIR}.parent_path() / "engine" / "render" / "shaders";
#else
    return std::filesystem::current_path() / "engine" / "render" / "shaders";
#endif
}

std::string ReadTextFile(const std::filesystem::path& Path) {
    std::ifstream Stream(Path);
    std::stringstream Buffer;
    Buffer << Stream.rdbuf();
    return Buffer.str();
}

void CollectSlangUintConstants(const std::string& Source, std::map<std::string, plana::u32>& OutConstants) {
    static const std::regex Pattern(R"((?:public\s+)?static\s+const\s+uint\s+(\w+)\s*=\s*(\d+)u\s*;)");
    for (std::sregex_iterator It(Source.begin(), Source.end(), Pattern); It != std::sregex_iterator(); ++It) {
        OutConstants[(*It)[1].str()] = static_cast<plana::u32>(std::stoul((*It)[2].str()));
    }
}

}  // namespace

TEST_CASE("Slang shader flag constants mirror plana/render/ShaderInterop.h", "[render][guardrails]") {
    namespace interop = plana::render::interop;
    using plana::asset::MaterialPartRole;

    const std::filesystem::path ShaderDirectory = GetShaderSourceDirectory();
    if (!std::filesystem::exists(ShaderDirectory / "PbrCommon.slang")) {
        SKIP("Slang shader sources are not available next to the test content directory");
    }

    std::map<std::string, plana::u32> SlangConstants;
    std::vector<std::pair<std::string, std::string>> Sources;
    for (const auto& Entry : std::filesystem::directory_iterator(ShaderDirectory)) {
        if (Entry.path().extension() == ".slang") {
            Sources.emplace_back(Entry.path().filename().string(), ReadTextFile(Entry.path()));
            CollectSlangUintConstants(Sources.back().second, SlangConstants);
        }
    }

    const std::map<std::string, plana::u32> Expected = {
        {"InstanceFlagCastShadow", interop::InstanceFlagCastShadow},
        {"InstanceFlagHasExtra", interop::InstanceFlagHasExtra},
        {"InstanceFlagColor0", interop::InstanceFlagColor0},
        {"InstanceFlagUv1", interop::InstanceFlagUv1},
        {"InstanceFlagOverrideShading", interop::InstanceFlagOverrideShading},
        {"InstanceOverrideModelShift", interop::InstanceOverrideModelShift},
        {"InstanceOverrideModelMask", interop::InstanceOverrideModelMask},
        {"InstanceFlagDoubleSided", interop::InstanceFlagDoubleSided},
        {"InstanceFlagDeformed", interop::InstanceFlagDeformed},
        {"InstanceFlagAlphaBlend", interop::InstanceFlagAlphaBlend},
        {"InstanceFlagHairStencil", interop::InstanceFlagHairStencil},
        {"InstanceFlagParticle", interop::InstanceFlagParticle},
        {"InstanceFlagOutline", interop::InstanceFlagOutline},
        {"InstanceFlagOutlineNormal", interop::InstanceFlagOutlineNormal},
        {"InstanceLodLevelShift", interop::InstanceLodLevelShift},
        {"InstanceLodLevelMask", interop::InstanceLodLevelMask},
        {"InstanceFlagCustomShader", interop::InstanceFlagCustomShader},
        {"InstanceFlagToon", interop::InstanceFlagToon},
        {"InstanceFlagLightSource", interop::InstanceFlagLightSource},
        {"InstanceFlagShadedCaster", interop::InstanceFlagShadedCaster},
        {"InstanceFlagAlphaMask", interop::InstanceFlagAlphaMask},
        {"MaterialFlagAlphaMask", interop::MaterialFlagAlphaMask},
        {"MaterialFlagDoubleSided", interop::MaterialFlagDoubleSided},
        {"MaterialFlagAlphaBlend", interop::MaterialFlagAlphaBlend},
        {"MaterialFlagWorldGrid", interop::MaterialFlagWorldGrid},
        {"CheckerSquaresPerUv", interop::CheckerSquaresPerUv},
        {"WorldPatternPeriodM", interop::WorldPatternPeriodM},
        {"PassFlagSeeThrough", interop::PassFlagSeeThrough},
        {"PassFlagNoSceneDepth", interop::PassFlagNoSceneDepth},
        {"PassFlagNoScreenSpaceTextures", interop::PassFlagNoScreenSpaceTextures},
        {"PassFlagWireframe", interop::PassFlagWireframe},
        {"PassFlagApplyFog", interop::PassFlagApplyFog},
        {"CullFilterShadowCasters", interop::CullFilterShadowCasters},
        {"CullFilterSingleSided", interop::CullFilterSingleSided},
        {"CullFilterDoubleSided", interop::CullFilterDoubleSided},
        {"CullFilterOutline", interop::CullFilterOutline},
        {"CullFilterHairStencil", interop::CullFilterHairStencil},
        {"CullFilterStaticOnly", interop::CullFilterStaticOnly},
        {"CullFilterToon", interop::CullFilterToon},
        {"CullFilterWithoutToon", interop::CullFilterWithoutToon},
        {"CullFilterWithoutLightSources", interop::CullFilterWithoutLightSources},
        {"CullFilterDepthOnlyCasters", interop::CullFilterDepthOnlyCasters},
        {"CullFilterShadedCasters", interop::CullFilterShadedCasters},
        {"CullFilterAlphaMask", interop::CullFilterAlphaMask},
        {"CullFilterWithoutAlphaMask", interop::CullFilterWithoutAlphaMask},
        {"CullFilterStopsRain", interop::CullFilterStopsRain},
        {"MainViewDoubleSidedBit", interop::MainViewDoubleSidedBit},
        {"MainViewToonBit", interop::MainViewToonBit},
        {"MainViewAlphaMaskBit", interop::MainViewAlphaMaskBit},
        {"ToonFlagDisableOutline", plana::asset::MaterialToonFlags::DisableOutline},
        {"ToonFlagHasShadeColor", plana::asset::MaterialToonFlags::HasShadeColor},
        {"ToonFlagDisableSeeThrough", plana::asset::MaterialToonFlags::DisableSeeThrough},
        {"ToonFlagEyeParallax", plana::asset::MaterialToonFlags::EyeParallax},
        {"ToonFlagFabricSheen", plana::asset::MaterialToonFlags::FabricSheen},
        {"ToonFlagFaceFeatureMap", plana::asset::MaterialToonFlags::FaceFeatureMap},
        {"ShadingModelLitPbr", static_cast<plana::u32>(plana::asset::ShadingModelId::LitPbr)},
        {"ShadingModelUnlit", static_cast<plana::u32>(plana::asset::ShadingModelId::Unlit)},
        {"ShadingModelToon", static_cast<plana::u32>(plana::asset::ShadingModelId::Toon)},
        {"VisualizationModeLit", interop::VisualizationModeLit},
        {"VisualizationModeWorldNormal", interop::VisualizationModeWorldNormal},
        {"VisualizationModeOrmMaterial", interop::VisualizationModeOrmMaterial},
        {"VisualizationModeCsmCascades", interop::VisualizationModeCsmCascades},
        {"VisualizationModeScreenOcclusion", interop::VisualizationModeScreenOcclusion},
        {"VisualizationModeToonRamp", interop::VisualizationModeToonRamp},
        {"VisualizationModeToonShadow", interop::VisualizationModeToonShadow},
        {"VisualizationModeToonFaceSdf", interop::VisualizationModeToonFaceSdf},
        {"VisualizationModePartRole", interop::VisualizationModePartRole},
        {"VisualizationModeUnlit", interop::VisualizationModeUnlit},
        {"VisualizationModeBaseColor", interop::VisualizationModeBaseColor},
        {"VisualizationModeLightingOnly", interop::VisualizationModeLightingOnly},
        {"VisualizationModeDetailLighting", interop::VisualizationModeDetailLighting},
        {"VisualizationModeRoughness", interop::VisualizationModeRoughness},
        {"VisualizationModeMetallic", interop::VisualizationModeMetallic},
        {"VisualizationModeShadingModel", interop::VisualizationModeShadingModel},
        {"VisualizationModeWireframe", interop::VisualizationModeWireframe},
        {"VisualizationModeMeshLod", interop::VisualizationModeMeshLod},
        {"VisualizationModeSceneDepth", interop::VisualizationModeSceneDepth},
        {"VisualizationModeMotionVectors", interop::VisualizationModeMotionVectors},
        {"VisualizationModeLightComplexity", interop::VisualizationModeLightComplexity},
        {"VisualizationModeScreenReflections", interop::VisualizationModeScreenReflections},
        {"GiRayGroupSize", interop::GiRayGroupSize},
        {"GiMaxRaysPerProbe", interop::GiMaxRaysPerProbe},
        {"GiIrradianceTexels", interop::GiIrradianceTexels},
        {"GiDistanceTexels", interop::GiDistanceTexels},
        {"GiMaxVolumes", interop::GiMaxVolumes},
        {"GiMaxProbes", interop::GiMaxProbes},
        {"GiMaxProbesPerAxis", interop::GiMaxProbesPerAxis},
        {"GiAtlasProbesPerRow", interop::GiAtlasProbesPerRow},
        {"PartRoleNone", static_cast<plana::u32>(MaterialPartRole::None)},
        {"PartRoleFace", static_cast<plana::u32>(MaterialPartRole::Face)},
        {"PartRoleSkin", static_cast<plana::u32>(MaterialPartRole::Skin)},
        {"PartRoleHair", static_cast<plana::u32>(MaterialPartRole::Hair)},
        {"PartRoleEye", static_cast<plana::u32>(MaterialPartRole::Eye)},
        {"PartRoleBrow", static_cast<plana::u32>(MaterialPartRole::Brow)},
        {"PartRoleCloth", static_cast<plana::u32>(MaterialPartRole::Cloth)},
        {"PartRoleMetal", static_cast<plana::u32>(MaterialPartRole::Metal)},
    };

    SECTION("every C++ constant has a Slang twin with the same value") {
        for (const auto& [Name, Value] : Expected) {
            INFO("constant: " << Name);
            const auto Found = SlangConstants.find(Name);
            REQUIRE(Found != SlangConstants.end());
            CHECK(Found->second == Value);
        }
    }

    SECTION("every Slang flag constant is mirrored on the C++ side") {
        static const std::regex SharedName(
            "^(InstanceFlag|InstanceOverride|InstanceLod|MaterialFlag|PassFlag|CullFilter|ToonFlag|PartRole|"
            "ShadingModel|VisualizationMode)"
        );
        for (const auto& [Name, Value] : SlangConstants) {
            if (std::regex_search(Name, SharedName)) {
                INFO("Slang constant without a C++ twin: " << Name << " = " << Value);
                CHECK(Expected.contains(Name));
            }
        }
    }

    SECTION("shaders test shared flag words by name, never by literal") {
        static const std::regex LiteralMask(
            R"((Instance\.Flags|MaterialFlags|FilterFlags|PassFlags|ToonFlags)\s*(&|>>)\s*\d)"
        );
        for (const auto& [FileName, Source] : Sources) {
            INFO("shader: " << FileName);
            CHECK_FALSE(std::regex_search(Source, LiteralMask));
        }
    }

    SECTION("shaders compare shading models and visualization modes by name, never by literal") {
        static const std::regex LiteralCompare(R"((ShadingModel|VisualizationMode)\s*(==|!=|<=|>=|<|>)\s*\d)");
        for (const auto& [FileName, Source] : Sources) {
            INFO("shader: " << FileName);
            CHECK_FALSE(std::regex_search(Source, LiteralCompare));
        }
    }

    SECTION("every shading model fits the per-instance override bits") {
        for (const auto& [Name, Value] : SlangConstants) {
            if (Name.starts_with("ShadingModel")) {
                INFO("shading model " << Name << " = " << Value << " needs more InstanceOverrideModel bits");
                CHECK(Value <= interop::InstanceOverrideModelMask);
            }
        }
    }
}
