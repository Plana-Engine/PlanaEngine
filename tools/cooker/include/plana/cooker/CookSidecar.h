#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/cooker/HumanoidAutoMapper.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

// One entry of `face_shadows`: the shadow on the face, painted for one angle of the light (FaceShadowMap.h).
struct CookSidecarFaceShadow {
    f32 LightAngleDeg = 0.0f;
    std::string Image;
};

struct CookSidecarMaterialRule {
    std::optional<std::string> Name;
    std::string Match = "*";
    std::string FaceSdf;
    std::vector<CookSidecarFaceShadow> FaceShadows;  // Instead of FaceSdf: the cooker makes the map from them.
    std::string Ramp;
    std::string MatCap;
    std::string DetailNormal;
    std::string ToonControl;
    core::Json LookFields = core::Json::MakeObject();
};

// `<model>.cook.json`: per-material Toon role / texture overrides, Lit PBR detail normals, outline options and the
// standard humanoid bones the cooker did not find itself: what the model file cannot express.
struct CookSidecar {
    bool OutlineNormals = false;
    std::vector<CookSidecarMaterialRule> Materials;
    std::vector<HumanoidBoneOverride> HumanoidBones;
};

[[nodiscard]] core::Result<CookSidecar> ParseCookSidecar(std::string_view Text);

// `<image>.cook.json`: what a standalone image holds, when it is not a color.
struct ImageCookSidecar {
    bool UnrelatedChannels = false;
};

[[nodiscard]] core::Result<ImageCookSidecar> ParseImageCookSidecar(std::string_view Text);

}  // namespace plana::cooker
