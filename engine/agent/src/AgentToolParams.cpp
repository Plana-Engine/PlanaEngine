// Reading agent RPC params: optional typed fields with defaults, the target entity, and VFS-only file paths.

#include "AgentToolParams.h"

#include <cmath>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::agent {

std::string AgentParamsReader::ReadString(std::string_view Key, std::string_view Default) {
    const core::Json* Value = Object.Find(Key);
    if (!FirstError.empty() || Value == nullptr || Value->IsNull()) {
        return std::string(Default);
    }
    if (!Value->IsString()) {
        Fail(std::format("'{}' must be a string", Key));
        return std::string(Default);
    }
    return *Value->AsString();
}

bool AgentParamsReader::ReadBool(std::string_view Key, bool Default) {
    const core::Json* Value = Object.Find(Key);
    if (!FirstError.empty() || Value == nullptr || Value->IsNull()) {
        return Default;
    }
    if (!Value->IsBool()) {
        Fail(std::format("'{}' must be a boolean", Key));
        return Default;
    }
    return Value->AsBool().value_or(Default);
}

u64 AgentParamsReader::ReadU64(std::string_view Key, u64 Default) {
    const core::Json* Value = Object.Find(Key);
    if (!FirstError.empty() || Value == nullptr || Value->IsNull()) {
        return Default;
    }
    if (const std::optional<u64> Parsed = Value->AsU64()) {
        return *Parsed;
    }
    Fail(std::format("'{}' must be a non-negative integer", Key));
    return Default;
}

u32 AgentParamsReader::ReadU32(std::string_view Key, u32 Default) {
    const u64 Raw = ReadU64(Key, Default);
    if (Raw > static_cast<u64>(std::numeric_limits<u32>::max())) {
        Fail(std::format("'{}' exceeds 32-bit unsigned range", Key));
        return Default;
    }
    return static_cast<u32>(Raw);
}

f32 AgentParamsReader::ReadF32(std::string_view Key, f32 Default) {
    const core::Json* Value = Object.Find(Key);
    if (!FirstError.empty() || Value == nullptr || Value->IsNull()) {
        return Default;
    }
    const f32 Candidate = Value->AsF32().value_or(0.0f);
    if (!Value->IsNumber() || !std::isfinite(Candidate)) {
        Fail(std::format("'{}' must be a finite number", Key));
        return Default;
    }
    return Candidate;
}

f64 AgentParamsReader::ReadF64(std::string_view Key, f64 Default) {
    const core::Json* Value = Object.Find(Key);
    if (!FirstError.empty() || Value == nullptr || Value->IsNull()) {
        return Default;
    }
    const f64 Candidate = Value->AsF64().value_or(0.0);
    if (!Value->IsNumber() || !std::isfinite(Candidate)) {
        Fail(std::format("'{}' must be a finite number", Key));
        return Default;
    }
    return Candidate;
}

void AgentParamsReader::Fail(std::string Message) {
    if (FirstError.empty()) {
        FirstError = std::move(Message);
    }
}

core::Result<void> AgentParamsReader::Finish() const {
    if (!FirstError.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, FirstError);
    }
    return {};
}

core::Result<world::EntityId> ResolveTargetEntity(world::World& TargetWorld, const core::Json& Params) {
    if (Params.Contains("uuid") && !Params["uuid"].IsNull()) {
        if (!Params["uuid"].IsString()) {
            return core::Fail(core::ErrorCode::InvalidData, "'uuid' must be a string");
        }
        core::Uuid ParsedUuid{};
        if (!core::Uuid::TryParse(*Params["uuid"].AsString(), ParsedUuid)) {
            return core::Fail(core::ErrorCode::InvalidData, "invalid 'uuid' format");
        }
        const world::EntityId Entity = TargetWorld.FindEntityByUuid(ParsedUuid);
        if (!Entity.IsValid()) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("no alive entity found for uuid '{}'", *Params["uuid"].AsString())
            );
        }
        return Entity;
    }

    if (Params.Contains("name") && !Params["name"].IsNull()) {
        if (!Params["name"].IsString()) {
            return core::Fail(core::ErrorCode::InvalidData, "'name' must be a string");
        }
        const auto& TargetName = *Params["name"].AsString();
        const world::EntityId Entity = TargetWorld.FindEntityByName(TargetName);
        if (!Entity.IsValid()) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("no alive entity found with name '{}'", TargetName)
            );
        }
        // Names are not unique: refuse to guess between several entities with the same name.
        std::vector<std::string> SameName;
        TargetWorld.Each<world::NameComponent>([&](world::EntityId Other, const world::NameComponent& Name) {
            if (Name.Name == TargetName) {
                SameName.push_back(TargetWorld.GetUuid(Other).ToString());
            }
        });
        if (SameName.size() > 1u) {
            std::string UuidList;
            for (const std::string& Id : SameName) {
                UuidList += UuidList.empty() ? Id : ", " + Id;
            }
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "{} entities are named '{}'; address one by 'uuid': {}",
                    SameName.size(),
                    TargetName,
                    UuidList
                )
            );
        }
        return Entity;
    }

    return core::Fail(core::ErrorCode::InvalidData, "must specify target entity via 'uuid' or a unique 'name'");
}

core::Result<std::string> ResolveAgentReadPath(const runtime::Runtime& Engine, std::string_view LogicalPath) {
    std::string Physical = Engine.GetVfs().ResolveMountedReadPath(LogicalPath);
    if (Physical.empty()) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format(
                "'{}' is not an existing file inside a VFS mount; pass a logical path such as "
                "'engine://scenes/<name>.scene.json' or 'game://scenes/<name>.scene.json' (absolute and '..' paths "
                "are rejected)",
                LogicalPath
            )
        );
    }
    return Physical;
}

core::Result<std::string> ResolveAgentWritePath(const runtime::Runtime& Engine, std::string_view LogicalPath) {
    std::string Physical = Engine.GetVfs().ResolveMountedWritePath(LogicalPath);
    if (Physical.empty()) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format(
                "'{}' is not inside a writable VFS mount; pass a logical path such as 'captures/<name>.png' or "
                "'game://scenes/<name>.scene.json' (absolute and '..' paths are rejected)",
                LogicalPath
            )
        );
    }
    return Physical;
}

}  // namespace plana::agent
