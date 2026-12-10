#pragma once

#include <string_view>

#include "plana/runtime/RenderLookTuning.h"

namespace plana::runtime {

// The runtime's look stores as engine services (plana/world/EngineService.h), for the runtime systems that read them:
// a system declares one in its view's Reads<>. Runtime sets them at Initialize (RuntimeSystems.cpp).
struct RenderTuningService {
    static constexpr std::string_view ServiceName = "RenderTuning";
    const RenderTuningStore* Store = nullptr;
};
struct ToonTuningService {
    static constexpr std::string_view ServiceName = "ToonTuning";
    const ToonTuningStore* Store = nullptr;
};

}  // namespace plana::runtime
