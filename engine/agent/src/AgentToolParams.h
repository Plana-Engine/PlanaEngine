#pragma once

// Reading agent RPC params, shared by the Agent*Tools.cpp files. Each ReadOptional* leaves Default in OutValue when
// Key is absent and returns false (with OutError) only when it is present with the wrong type or range.

#include <string>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/world/World.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::agent {

[[nodiscard]] bool ReadOptionalString(
    const core::Json& Object,
    std::string_view Key,
    std::string_view Default,
    std::string& OutValue,
    std::string& OutError
);
[[nodiscard]] bool ReadOptionalBool(
    const core::Json& Object,
    std::string_view Key,
    bool Default,
    bool& OutValue,
    std::string& OutError
);
[[nodiscard]] bool ReadOptionalU64(
    const core::Json& Object,
    std::string_view Key,
    u64 Default,
    u64& OutValue,
    std::string& OutError
);
[[nodiscard]] bool ReadOptionalU32(
    const core::Json& Object,
    std::string_view Key,
    u32 Default,
    u32& OutValue,
    std::string& OutError
);
[[nodiscard]] bool ReadOptionalF32(
    const core::Json& Object,
    std::string_view Key,
    f32 Default,
    f32& OutValue,
    std::string& OutError
);
[[nodiscard]] bool ReadOptionalF64(
    const core::Json& Object,
    std::string_view Key,
    f64 Default,
    f64& OutValue,
    std::string& OutError
);

// The entity named by Params "uuid", or by a "name" exactly one live entity has; false (with OutError) otherwise.
[[nodiscard]] bool ResolveTargetEntity(
    world::World& TargetWorld,
    const core::Json& Params,
    world::EntityId& OutEntity,
    std::string& OutError
);

// Agent RPC file paths are untrusted: only logical paths inside a VFS mount resolve, never absolute,
// drive, UNC or CWD-relative physical paths (VirtualFileSystem::ResolveMounted*Path).
[[nodiscard]] std::string ResolveAgentReadPath(
    const runtime::Runtime& Engine,
    std::string_view LogicalPath,
    std::string& OutError
);
[[nodiscard]] std::string ResolveAgentWritePath(
    const runtime::Runtime& Engine,
    std::string_view LogicalPath,
    std::string& OutError
);

}  // namespace plana::agent
