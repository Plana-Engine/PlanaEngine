#pragma once

#include "plana/core/Types.h"

namespace plana::core {

inline constexpr u32 DefaultFixedTickHz = 60;
inline constexpr f64 DefaultFixedTickSec = 1.0 / static_cast<f64>(DefaultFixedTickHz);

inline constexpr u32 AudioSampleRateHz = 48000;

}  // namespace plana::core
