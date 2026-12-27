#pragma once

#include <string>
#include <string_view>

#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/world/World.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::agent {

struct EntityTargetParams {
    std::string Uuid;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

[[nodiscard]] core::Result<world::EntityId> ResolveTargetEntity(
    const world::World& TargetWorld,
    std::string_view NameOrUuid
);

[[nodiscard]] core::Result<std::string> ResolveAgentReadPath(
    const runtime::Runtime& Engine,
    std::string_view LogicalPath
);
[[nodiscard]] core::Result<std::string> ResolveAgentWritePath(
    const runtime::Runtime& Engine,
    std::string_view LogicalPath
);
// The asked path, or the effect that is open by itself for no path.
[[nodiscard]] core::Result<std::string> ResolveParticleEffectPath(
    const runtime::Runtime& Engine,
    std::string_view Path
);
[[nodiscard]] core::Result<std::string> ResolveAgentCapturePngPath(
    const runtime::Runtime& Engine,
    std::string_view LogicalPath
);

}  // namespace plana::agent
