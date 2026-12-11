#pragma once

#include "plana/core/Types.h"

namespace plana::core {

// Fixed simulation ticks per second where nothing sets the rate (RuntimeConfig::FixedTimestepSec): plana.exe without
// a game and engine tests. Code that runs inside a tick reads the step from world::FixedTime, never this.
inline constexpr u32 DefaultFixedTickHz = 60;
inline constexpr f64 DefaultFixedTickSec = 1.0 / static_cast<f64>(DefaultFixedTickHz);

// Sample frames per second of all engine audio: cooked .paudio, the mixer, the device and the audio clock.
inline constexpr u32 AudioSampleRateHz = 48000;

}  // namespace plana::core
