#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"

namespace plana::cooker {

// One material rule of a `<model>.cook.json` sidecar. It applies to materials whose name equals Name (case-insensitive;
// what material_inspect reports as source_name) or, without Name, contains Match (case-insensitive, "*" = all).
struct CookSidecarMaterialRule {
    std::optional<std::string> Name;
    std::string Match = "*";
    // Texture files next to the model (empty = none), cooked as the FaceSdf / Ramp / MatCap / detail normal textures.
    std::string FaceSdf;
    std::string Ramp;
    std::string MatCap;
    std::string DetailNormal;
    // The rule's look fields in the asset::ApplyMaterialRuleFields vocabulary.
    core::Json LookFields = core::Json::MakeObject();
};

// `<model>.cook.json`: per-material Toon role / texture overrides, Lit PBR detail normals and outline options that
// glTF / VRM cannot express.
struct CookSidecar {
    bool OutlineNormals = false;
    std::vector<CookSidecarMaterialRule> Materials;
};

// Reads a cook.json text; unknown keys, wrong types and malformed look fields are errors.
[[nodiscard]] bool ParseCookSidecar(std::string_view Text, CookSidecar& Out, std::string& OutError);

}  // namespace plana::cooker
