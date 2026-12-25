#pragma once

#include <optional>

#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/EntityRef.h"

namespace plana::runtime {
struct RuntimeWriteKey;
}  // namespace plana::runtime

namespace plana::world {

struct SoundPlayRequest {
    core::SoundCuePath Cue;
    EntityRef Emitter{};
    bool Spatial = true;
    f32 VolumeDb = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AmbientSoundComponent {
    core::SoundCuePath Cue;
    bool Looping = true;
    f32 MinIntervalSec = 5.0f;
    f32 MaxIntervalSec = 15.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AmbientSoundRuntimeComponent {
    using WriteKey = runtime::RuntimeWriteKey;
    using RuntimeOf = AmbientSoundComponent;

    // Until the next play of a sound that does not loop.
    std::optional<f32> WaitSec;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ReverbZoneComponent {
    core::Vec3 HalfExtentsM{2.0f, 2.0f, 2.0f};
    f32 DecaySec = 1.2f;
    f32 WetDb = -12.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FootstepSoundComponent {
    core::SoundCuePath Cue;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::world
