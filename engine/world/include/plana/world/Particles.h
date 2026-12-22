#pragma once

#include "plana/core/AssetPath.h"
#include "plana/core/ParticlePlayback.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/EntityRef.h"

namespace plana::render_extract {
struct RenderExtractWriteKey;
}  // namespace plana::render_extract

namespace plana::world {

struct ParticleEffectComponent {
    bool Enabled = true;
    core::ParticleEffectPath EffectPath;
    core::ParticlePlayback Playback = core::ParticlePlayback::Continuous;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ParticleEffectRuntimeComponent {
    using WriteKey = render_extract::RenderExtractWriteKey;
    using RuntimeOf = ParticleEffectComponent;

    f32 PlayedSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ParticleBurstRequest {
    EntityRef Effect{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::world
