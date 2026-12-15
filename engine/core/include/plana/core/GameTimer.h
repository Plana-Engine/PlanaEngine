#pragma once

// A game countdown (Bevy `Timer`): a plain value kept in a component or game resource field and advanced by the game
// system that owns it with the tick's time (world::FixedTime::DeltaSec). It is reflected data in the component, so
// world_query sees its count and a scene file keeps its settings (not the count); nothing calls back when it ends, the
// system asks Tick whether it did:
//   struct ChaserComponent { core::GameTimer LoseSight{.DurationSec = 8.0f}; ... };
//   if (Chaser.LoseSight.Tick(DeltaSec)) { ... the chaser gave up ... }
// Wall-clock time (profiling, timeouts in tools) is Timer instead.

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
