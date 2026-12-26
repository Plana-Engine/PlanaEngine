#include <vector>

#include "EditorCommandGroups.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

struct EngineQuitParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<EngineQuitParams>().Build();
        return Descriptor;
    }
};

struct EngineRebuildRestartParams {
    bool Fresh = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<EngineRebuildRestartParams>()
                .Field("Fresh", &EngineRebuildRestartParams::Fresh)
                .Describe("Start the scene from its file instead of where the game was")
                .Build();
        return Descriptor;
    }
};

core::Result<core::Json> HandleEngineQuit(EditorCommandRegistry& Commands, const EngineQuitParams&) {
    if (core::Result<void> Kept = Commands.CheckNoWorkLost(WorkLostBy::Quitting); !Kept) {
        return core::Fail(std::move(Kept).error());
    }
    Commands.RequestQuit();
    Commands.GetRuntime().GetPlatform().RequestQuit();
    PLANA_LOG_INFO("Received engine_quit request");
    return core::Json{{"quitting", true}};
}

core::Result<core::Json> HandleEngineRebuildRestart(
    EditorCommandRegistry& Commands,
    const EngineRebuildRestartParams& Params
) {
    const RebuildRestartOptions Options{.Fresh = Params.Fresh};
    if (!Commands.GetRebuildRestartSwitch().IsAvailable()) {
        return core::Fail(
            core::ErrorCode::Refused,
            "engine_rebuild_restart works only from the Editor AI chat; ask the user to rebuild "
            "and restart the engine"
        );
    }
    Commands.GetRebuildRestartSwitch().Request(Options);
    PLANA_LOG_INFO("Received engine_rebuild_restart request (fresh: {})", Options.Fresh);
    return core::Json{
        {"restart_scheduled", true},
        {"next",
         Options.Fresh
             ? "End your reply now. When it ends the engine rebuilds, restarts, starts the scene again from its "
               "file and sends you a message with the build result."
             : "End your reply now. When it ends the engine rebuilds, goes on where the game was "
               "and sends you a message with the build result and what did not carry over."},
    };
}

}  // namespace

std::vector<EditorCommand> ListEngineCommands(const world::World&) {
    return {
        MakeCommand<EditorCommandKind::Control, &HandleEngineQuit>(
            "engine_quit",
            "Quit the running engine: its window closes and the process exits after this reply, so "
            "every later tool call fails until the user starts the engine again. Unsaved "
            "edits are lost, but an agent is refused while a person has some in the Editor. Quit "
            "only when the user asks or at the end of a headless batch job; to restart the scene "
            "use scene_reload instead"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleEngineRebuildRestart>(
            "engine_rebuild_restart",
            "After changing C++ code: when your reply ends, the engine builds while the game goes "
            "on. When only game code changed, the running engine swaps it in; when engine code "
            "changed, the engine restarts. Either way the game goes on where it was (every entity, "
            "field and running state, the pause and the unsaved scene changes), and a message brings "
            "the build result, what the new build could not take back (a removed or retyped field) "
            "and the times taken. A failed build changes nothing in the running game and the message "
            "has the compiler errors. fresh: true restarts and starts the scene from its file instead. "
            "Works only from the Editor AI chat"
        ),
    };
}

}  // namespace plana::agent
