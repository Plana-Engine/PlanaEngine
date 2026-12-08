// Reading agent RPC params: optional typed fields with defaults, the target entity, and VFS-only file paths.

#include "AgentToolParams.h"

#include <cmath>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::agent {

bool ReadOptionalString(
    const core::Json& Object,
    std::string_view Key,
    std::string_view Default,
    std::string& OutValue,
    std::string& OutError
) {
    const auto It = Object.Find(Key);
    if (It == nullptr || It->IsNull()) {
        OutValue.assign(Default);
        return true;
    }
    if (!It->IsString()) {
        OutError = std::format("'{}' must be a string", Key);
        return false;
    }
    OutValue = *It->AsString();
    return true;
}

bool ReadOptionalBool(
    const core::Json& Object,
    std::string_view Key,
    bool Default,
    bool& OutValue,
    std::string& OutError
) {
    const auto It = Object.Find(Key);
    if (It == nullptr || It->IsNull()) {
        OutValue = Default;
        return true;
    }
    if (!It->IsBool()) {
        OutError = std::format("'{}' must be a boolean", Key);
        return false;
    }
    OutValue = It->AsBool().value_or(false);
    return true;
}

bool ReadOptionalU64(
    const core::Json& Object,
    std::string_view Key,
    u64 Default,
    u64& OutValue,
    std::string& OutError
) {
    const auto It = Object.Find(Key);
    if (It == nullptr || It->IsNull()) {
        OutValue = Default;
        return true;
    }
    if (const std::optional<u64> Value = It->AsU64()) {
        OutValue = *Value;
        return true;
    }
    OutError = std::format("'{}' must be a non-negative integer", Key);
    return false;
}

bool ReadOptionalU32(
    const core::Json& Object,
    std::string_view Key,
    u32 Default,
    u32& OutValue,
    std::string& OutError
) {
    u64 Raw = Default;
    if (!ReadOptionalU64(Object, Key, Default, Raw, OutError)) {
        return false;
    }
    if (Raw > static_cast<u64>(std::numeric_limits<u32>::max())) {
        OutError = std::format("'{}' exceeds 32-bit unsigned range", Key);
        return false;
    }
    OutValue = static_cast<u32>(Raw);
    return true;
}

bool ReadOptionalF32(
    const core::Json& Object,
    std::string_view Key,
    f32 Default,
    f32& OutValue,
    std::string& OutError
) {
    const auto It = Object.Find(Key);
    if (It == nullptr || It->IsNull()) {
        OutValue = Default;
        return true;
    }
    if (!It->IsNumber()) {
        OutError = std::format("'{}' must be a finite number", Key);
        return false;
    }
    const f32 Candidate = It->AsF32().value_or(0.0f);
    if (!std::isfinite(Candidate)) {
        OutError = std::format("'{}' must be a finite number", Key);
        return false;
    }
    OutValue = Candidate;
    return true;
}

bool ReadOptionalF64(
    const core::Json& Object,
    std::string_view Key,
    f64 Default,
    f64& OutValue,
    std::string& OutError
) {
    const auto It = Object.Find(Key);
    if (It == nullptr || It->IsNull()) {
        OutValue = Default;
        return true;
    }
    if (!It->IsNumber()) {
        OutError = std::format("'{}' must be a finite number", Key);
        return false;
    }
    const f64 Candidate = It->AsF64().value_or(0.0);
    if (!std::isfinite(Candidate)) {
        OutError = std::format("'{}' must be a finite number", Key);
        return false;
    }
    OutValue = Candidate;
    return true;
}

bool ResolveTargetEntity(
    world::World& TargetWorld,
    const core::Json& Params,
    world::EntityId& OutEntity,
    std::string& OutError
) {
    if (Params.Contains("uuid") && !Params["uuid"].IsNull()) {
        if (!Params["uuid"].IsString()) {
            OutError = "'uuid' must be a string";
            return false;
        }
        core::Uuid ParsedUuid{};
        if (!core::Uuid::TryParse(*Params["uuid"].AsString(), ParsedUuid)) {
            OutError = "invalid 'uuid' format";
            return false;
        }
        OutEntity = TargetWorld.FindEntityByUuid(ParsedUuid);
        if (!OutEntity.IsValid()) {
            OutError = std::format("no alive entity found for uuid '{}'", *Params["uuid"].AsString());
            return false;
        }
        return true;
    }

    if (Params.Contains("name") && !Params["name"].IsNull()) {
        if (!Params["name"].IsString()) {
            OutError = "'name' must be a string";
            return false;
        }
        const auto& TargetName = *Params["name"].AsString();
        OutEntity = TargetWorld.FindEntityByName(TargetName);
        if (!OutEntity.IsValid()) {
            OutError = std::format("no alive entity found with name '{}'", TargetName);
            return false;
        }
        // Names are not unique: refuse to guess between several entities with the same name.
        std::vector<std::string> SameName;
        TargetWorld.Each<world::NameComponent>([&](world::EntityId Entity, const world::NameComponent& Name) {
            if (Name.Name == TargetName) {
                SameName.push_back(TargetWorld.GetUuid(Entity).ToString());
            }
        });
        if (SameName.size() > 1u) {
            std::string UuidList;
            for (const std::string& Id : SameName) {
                UuidList += UuidList.empty() ? Id : ", " + Id;
            }
            OutError = std::format(
                "{} entities are named '{}'; address one by 'uuid': {}",
                SameName.size(),
                TargetName,
                UuidList
            );
            return false;
        }
        return true;
    }

    OutError = "must specify target entity via 'uuid' or a unique 'name'";
    return false;
}

std::string ResolveAgentReadPath(const runtime::Runtime& Engine, std::string_view LogicalPath, std::string& OutError) {
    std::string Physical = Engine.GetVfs().ResolveMountedReadPath(LogicalPath);
    if (Physical.empty()) {
        OutError = std::format(
            "'{}' is not an existing file inside a VFS mount; pass a logical path such as "
            "'engine://scenes/<name>.scene.json' or 'game://scenes/<name>.scene.json' (absolute and '..' paths "
            "are rejected)",
            LogicalPath
        );
    }
    return Physical;
}

std::string ResolveAgentWritePath(const runtime::Runtime& Engine, std::string_view LogicalPath, std::string& OutError) {
    std::string Physical = Engine.GetVfs().ResolveMountedWritePath(LogicalPath);
    if (Physical.empty()) {
        OutError = std::format(
            "'{}' is not inside a writable VFS mount; pass a logical path such as 'captures/<name>.png' or "
            "'game://scenes/<name>.scene.json' (absolute and '..' paths are rejected)",
            LogicalPath
        );
    }
    return Physical;
}

}  // namespace plana::agent
