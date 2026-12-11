#pragma once

#include <string_view>
#include <vector>

#include "plana/cooker/TextureCooker.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

// A type C photometric web read from an IES LM-63 file: candela at each vertical angle (0 = the fixture's aim, 180 =
// straight back) for each horizontal angle around that axis. A file that lists only a quarter or a half of the
// horizontal circle is symmetric across the angles it leaves out.
struct IesProfile {
    std::vector<f32> VerticalAnglesDeg;
    std::vector<f32> HorizontalAnglesDeg;
    // Candela[Horizontal * VerticalAnglesDeg.size() + Vertical], times the file's candela multiplier.
    std::vector<f32> Candela;
};

[[nodiscard]] core::Result<IesProfile> ParseIesProfile(std::string_view Text);

// Candela of the profile toward one direction, with the file's symmetry applied; 0 outside its vertical angles.
[[nodiscard]] f32 SampleIesProfile(const IesProfile& Profile, f32 VerticalDeg, f32 HorizontalDeg);

// Lookup texture of the profile, scaled so its brightest direction is 1: U runs over vertical angles 0..180 degrees
// and V over horizontal angles 0..360 (one row when the profile is the same all around), each texel at its center.
[[nodiscard]] DecodedImageRgba BakeIesProfileImage(const IesProfile& Profile);

}  // namespace plana::cooker
