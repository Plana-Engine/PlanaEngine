#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"

namespace plana::cooker {

struct CookSidecarMaterialRule {
    std::optional<std::string> Name;
    std::string Match = "*";
    std::string FaceSdf;
    std::string Ramp;
    std::string MatCap;
    std::string DetailNormal;
    std::string ToonControl;
    core::Json LookFields = core::Json::MakeObject();
};

// `<model>.cook.json`: per-material Toon role / texture overrides, Lit PBR detail normals and outline options that
// glTF / VRM cannot express.
struct CookSidecar {
    bool OutlineNormals = false;
    std::vector<CookSidecarMaterialRule> Materials;
};

[[nodiscard]] core::Result<CookSidecar> ParseCookSidecar(std::string_view Text);

}  // namespace plana::cooker
