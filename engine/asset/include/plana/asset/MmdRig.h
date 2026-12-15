#pragma once

#include <string>
#include <string_view>

#include "plana/asset/AssetTypes.h"
#include "plana/core/Result.h"

// MMD rig (MmdRigData) <-> the JSON stored in ChunkSkeletonMmdRig:
// {"version": 1, "order": [joint...], "ik": [{"joint", "effector", "loops", "limit_angle", "links": [{"joint",
// "min": [x, y, z], "max": [x, y, z]}]}], "append": [{"joint", "source", "ratio", "rotation", "translation",
// "local"}]}. Links without "min" / "max" are unlimited.

namespace plana::asset {

[[nodiscard]] std::string MmdRigToJsonText(const MmdRigData& Rig);

[[nodiscard]] core::Result<MmdRigData> MmdRigFromJsonText(std::string_view Text, u32 JointCount);

}  // namespace plana::asset
