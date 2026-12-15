#pragma once

#include <string_view>
#include <vector>

#include "plana/cooker/TextureCooker.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

struct IesProfile {
    std::vector<f32> VerticalAnglesDeg;
    std::vector<f32> HorizontalAnglesDeg;
    std::vector<f32> Candela;
};

[[nodiscard]] core::Result<IesProfile> ParseIesProfile(std::string_view Text);

[[nodiscard]] f32 SampleIesProfile(const IesProfile& Profile, f32 VerticalDeg, f32 HorizontalDeg);

[[nodiscard]] DecodedImageRgba BakeIesProfileImage(const IesProfile& Profile);

}  // namespace plana::cooker
