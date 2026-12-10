#pragma once

// Reading agent RPC params, shared by the Agent*Tools.cpp files.

#include <string>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/world/World.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::agent {

// Reads optional params of one object. Each Read* returns Default when Key is absent or null. A value of the wrong
// type or range keeps the first such error, later reads then return their Default, and Finish returns it as
// InvalidData:
//
//   AgentParamsReader Reader(Params);
//   const u32 Limit = Reader.ReadU32("limit", 50u);
//   const bool Gpu = Reader.ReadBool("gpu", true);
//   if (core::Result<void> Read = Reader.Finish(); !Read) { return core::Fail(std::move(Read).error()); }
class AgentParamsReader final {
public:
    explicit AgentParamsReader(const core::Json& InObject)
        : Object(InObject) {}

    [[nodiscard]] std::string ReadString(std::string_view Key, std::string_view Default = {});
    [[nodiscard]] bool ReadBool(std::string_view Key, bool Default);
    [[nodiscard]] u64 ReadU64(std::string_view Key, u64 Default);
    [[nodiscard]] u32 ReadU32(std::string_view Key, u32 Default);
    // Finite numbers only.
    [[nodiscard]] f32 ReadF32(std::string_view Key, f32 Default);
    [[nodiscard]] f64 ReadF64(std::string_view Key, f64 Default);

    // Keeps Message as the error unless an earlier read already failed (for checks the reads cannot make).
    void Fail(std::string Message);
    [[nodiscard]] core::Result<void> Finish() const;

private:
    const core::Json& Object;
    std::string FirstError;
};

// The entity named by Params "uuid", or by a "name" exactly one live entity has. NotFound when no live entity matches,
// InvalidData for a malformed or ambiguous target.
[[nodiscard]] core::Result<world::EntityId> ResolveTargetEntity(world::World& TargetWorld, const core::Json& Params);

// Agent RPC file paths are untrusted: only logical paths inside a VFS mount resolve, never absolute,
// drive, UNC or CWD-relative physical paths (VirtualFileSystem::ResolveMounted*Path). Each returns the physical path;
// NotFound for a read path that is no existing mounted file, Refused for a write path outside a writable mount.
[[nodiscard]] core::Result<std::string> ResolveAgentReadPath(
    const runtime::Runtime& Engine,
    std::string_view LogicalPath
);
[[nodiscard]] core::Result<std::string> ResolveAgentWritePath(
    const runtime::Runtime& Engine,
    std::string_view LogicalPath
);

}  // namespace plana::agent
