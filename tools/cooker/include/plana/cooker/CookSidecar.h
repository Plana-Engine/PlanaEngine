#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/cooker/FaceShadeCooker.h"
#include "plana/cooker/HumanoidAutoMapper.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"

namespace plana::cooker {

struct CookSidecarMaterialRule {
    std::optional<std::string> Name;
    std::string Match = "*";
    std::string FaceSdf;
    // Draws the face shadow map instead of reading one.
    std::optional<FaceShadeLandmarks> FaceShade;
    std::string Ramp;
    std::string MatCap;
    std::string DetailNormal;
    std::string ToonControl;
    // Draws the control map of hair with this many locks around the head instead of reading one.
    std::optional<u32> HairShadeLocks;
    core::Json LookFields = core::Json::MakeObject();
};

// `<model file>.cook.json`: per-material Toon role / texture overrides, Lit PBR detail normals, outline options and the
// standard humanoid bones the cooker did not find itself, how far the arms stay off the body: what the model file
// cannot express.
struct CookSidecar {
    bool OutlineNormals = false;
    std::vector<CookSidecarMaterialRule> Materials;
    std::vector<HumanoidBoneOverride> HumanoidBones;
    f32 ArmSpreadDeg = 0.0f;
};

[[nodiscard]] core::Result<CookSidecar> ParseCookSidecar(std::string_view Text);

// `<image file>.cook.json`: what a standalone image holds, when it is not a color.
struct ImageCookSidecar {
    bool UnrelatedChannels = false;
};

[[nodiscard]] core::Result<ImageCookSidecar> ParseImageCookSidecar(std::string_view Text);

}  // namespace plana::cooker
