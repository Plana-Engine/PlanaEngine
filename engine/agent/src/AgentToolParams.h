#pragma once

// Reading agent RPC params, shared by the Agent*Tools.cpp files.

#include <string>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/world/World.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::agent {

struct SceneLoadParams {
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SceneSaveParams {
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SceneReloadParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SceneClearParams {
    std::string SceneName = "empty";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

class AgentParamsReader final {
public:
    explicit AgentParamsReader(const core::Json& InObject)
        : Object(InObject) {}

    [[nodiscard]] std::string ReadString(std::string_view Key, std::string_view Default = {});
    [[nodiscard]] bool ReadBool(std::string_view Key, bool Default);
    [[nodiscard]] u64 ReadU64(std::string_view Key, u64 Default);
    [[nodiscard]] u32 ReadU32(std::string_view Key, u32 Default);
    [[nodiscard]] f32 ReadF32(std::string_view Key, f32 Default);
    [[nodiscard]] f64 ReadF64(std::string_view Key, f64 Default);

    void Fail(std::string Message);
    [[nodiscard]] core::Result<void> Finish() const;

private:
    const core::Json& Object;
    std::string FirstError;
};

[[nodiscard]] core::Result<world::EntityId> ResolveTargetEntity(world::World& TargetWorld, const core::Json& Params);

[[nodiscard]] core::Result<std::string> ResolveAgentReadPath(
    const runtime::Runtime& Engine,
    std::string_view LogicalPath
);
[[nodiscard]] core::Result<std::string> ResolveAgentWritePath(
    const runtime::Runtime& Engine,
    std::string_view LogicalPath
);

}  // namespace plana::agent
