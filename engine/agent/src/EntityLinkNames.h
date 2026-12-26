#pragma once

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Uuid.h"
#include "plana/world/Entity.h"

namespace plana::world {
class World;
}

namespace plana::agent {

// The World keeps the uuid of a linked entity. Tools show a link as {uuid, name}, {uuid, missing: true} once that
// entity is gone, or null, and take a name that one entity has, a uuid, null, or a link as they showed it.
void ExpandEntityLinks(const world::World& Source, const core::TypeDescriptor& Type, core::Json& Fields);
[[nodiscard]] core::Json DescribeEntity(const world::World& Source, world::EntityId Entity);

[[nodiscard]] core::Result<core::Uuid> ResolveEntityLink(const world::World& Source, const core::Json& Asked);
[[nodiscard]] core::Result<core::Json> ResolveEntityLinks(
    const world::World& Source,
    const core::TypeDescriptor& Type,
    core::Json Fields
);
[[nodiscard]] core::Result<core::Json> ReadComponentLinks(const world::World& Source, core::Json Components);

}  // namespace plana::agent
