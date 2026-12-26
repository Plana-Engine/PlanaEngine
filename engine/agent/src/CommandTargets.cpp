#include "CommandTargets.h"

#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EntityLinkNames.h"
#include "plana/core/AsciiText.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::agent {

const core::TypeDescriptor& EntityTargetParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EntityTargetParams>()
                                                       .Field("Uuid", &EntityTargetParams::Uuid)
                                                       .Required()
                                                       .Describe("The entity, by uuid or by a name only it has")
                                                       .Build();
    return Descriptor;
}

core::Result<world::EntityId> ResolveTargetEntity(const world::World& TargetWorld, std::string_view NameOrUuid) {
    if (NameOrUuid.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "'uuid' is empty; give the entity's uuid or name");
    }
    const core::Result<core::Uuid> Id = ResolveEntityLink(TargetWorld, NameOrUuid);
    if (!Id) {
        return core::Fail(Id.error());
    }
    const world::EntityId Entity = TargetWorld.FindEntityByUuid(*Id);
    if (!Entity.IsValid()) {
        return core::Fail(core::ErrorCode::NotFound, std::format("no alive entity found for uuid '{}'", NameOrUuid));
    }
    return Entity;
}

core::Result<std::string> ResolveAgentReadPath(const runtime::Runtime& Engine, std::string_view LogicalPath) {
    std::optional<std::string> Physical = Engine.GetVfs().FindMountedLooseFile(LogicalPath);
    if (!Physical.has_value()) {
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
    return *std::move(Physical);
}

core::Result<std::string> ResolveAgentWritePath(const runtime::Runtime& Engine, std::string_view LogicalPath) {
    std::string Physical = Engine.GetVfs().ResolveMountedWritePath(LogicalPath);
    if (Physical.empty()) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format(
                "'{}' is not inside a writable VFS mount; pass a logical path such as 'capture/<name>.png' or "
                "'game://scenes/<name>.scene.json' (absolute and '..' paths are rejected)",
                LogicalPath
            )
        );
    }
    return Physical;
}

core::Result<std::string> ResolveParticleEffectPath(const runtime::Runtime& Engine, std::string_view Path) {
    std::string Resolved = Path.empty() ? Engine.FindOpenParticleEffect() : std::string(Path);
    if (Resolved.empty()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "'path' of the .particle.json effect is required while no effect is open by itself (scene_load opens one)"
        );
    }
    return Resolved;
}

core::Result<std::string> ResolveAgentCapturePngPath(const runtime::Runtime& Engine, std::string_view LogicalPath) {
    const bool InCaptureMount = LogicalPath.starts_with("capture/") || LogicalPath.starts_with("capture://");
    const bool IsPng = core::ToLowerAscii(std::filesystem::path(LogicalPath).extension().string()) == ".png";
    if (!InCaptureMount || !IsPng) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format(
                "'{}' is not a PNG in the capture folder; pass a path such as 'capture/<name>.png'",
                LogicalPath
            )
        );
    }
    return ResolveAgentWritePath(Engine, LogicalPath);
}

}  // namespace plana::agent
