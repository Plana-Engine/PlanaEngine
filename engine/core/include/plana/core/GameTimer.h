#pragma once

#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

namespace plana::core {

struct GameTimer {
    f32 DurationSec = 1.0f;
    bool Repeating = false;
    f32 ElapsedSec = 0.0f;

    [[nodiscard]] bool Tick(f32 DeltaSec);
    [[nodiscard]] bool IsFinished() const noexcept;
    void Reset() noexcept;

    [[nodiscard]] static const TypeDescriptor& DescribeType();
};

}  // namespace plana::core
