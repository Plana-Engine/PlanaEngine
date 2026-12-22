#pragma once

#include <string>
#include <string_view>

#include "plana/asset/AssetTypes.h"
#include "plana/core/Result.h"

namespace plana::asset {

[[nodiscard]] std::string MmdRigToJsonText(const MmdRigData& Rig);

[[nodiscard]] core::Result<MmdRigData> MmdRigFromJsonText(std::string_view Text, u32 JointCount);

}  // namespace plana::asset
