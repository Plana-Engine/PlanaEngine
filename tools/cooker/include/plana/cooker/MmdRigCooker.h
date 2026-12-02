#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <unordered_map>

#include "plana/asset/AssetTypes.h"

namespace plana::cooker {

// Builds the skeleton's MMD rig from the glTF root `extras.mmd` written by scripts/convert_pmx_to_gltf.py (bones
// with deform layer / after-physics flag, IK chains, append bones; bone references are glTF node indices, mapped
// to skeleton joints through NodeToJoint). Bones without a joint are left out; an IK chain or append bone that
// references one is dropped. A glTF without `extras.mmd` leaves OutRig empty and succeeds.
[[nodiscard]] bool BuildMmdRigFromGltfExtras(
    const nlohmann::json& GltfJson,
    const std::unordered_map<usize, u32>& NodeToJoint,
    asset::MmdRigData& OutRig,
    std::string& OutError
);

}  // namespace plana::cooker
