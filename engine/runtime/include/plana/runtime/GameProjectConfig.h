#pragma once

#include <string>
#include <vector>

#include "plana/core/EngineRates.h"
#include "plana/core/Types.h"

namespace plana::runtime {

struct GameProjectConfig {
    std::string DefaultScene;
    u32 FixedTickHz = core::DefaultFixedTickHz;
    f32 GravityMps2 = 9.81f;
    // Most rigid bodies the physics world holds (Jolt allocates them up front); body pairs get twice as many.
    u32 MaxPhysicsBodies = 16384;
    u32 MaxContacts = 16384;
    u32 UiReferenceWidthPixels = 1920;
    u32 UiReferenceHeightPixels = 1080;
    std::vector<std::string> Languages{"ko"};
    std::string DefaultLanguage = "ko";

    [[nodiscard]] f64 GetFixedTimestepSec() const noexcept {
        return 1.0 / static_cast<f64>(FixedTickHz > 0u ? FixedTickHz : core::DefaultFixedTickHz);
    }
};

inline constexpr u32 MinFixedTickHz = 10;
inline constexpr u32 MaxFixedTickHz = 240;

}  // namespace plana::runtime
