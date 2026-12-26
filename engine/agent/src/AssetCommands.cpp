#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "EditorCommandGroups.h"
#include "plana/agent/AssetImport.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/AsciiText.h"
#include "plana/core/AssetPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/PathText.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/runtime/AssetCooking.h"
#include "plana/runtime/ContentCheck.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

struct ContentCheckParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<ContentCheckParams>().Build();
        return Descriptor;
    }
};

struct ContentReloadParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<ContentReloadParams>().Build();
        return Descriptor;
    }
};

core::Result<core::Json> HandleAssetImport(EditorCommandRegistry& Commands, const AssetImportParams& Params) {
    core::Result<AssetImport> Import = AssetImport::Start(Commands.GetRuntime(), Params);
    if (!Import) {
        return core::Fail(std::move(Import).error());
    }
    std::optional<core::Result<core::Json>> Done = Import->TryFinish();
    while (!Done.has_value()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        Done = Import->TryFinish();
    }
    return *std::move(Done);
}

core::Result<core::Json> HandleContentCheck(EditorCommandRegistry& Commands, const ContentCheckParams&) {
    const runtime::ContentCheck Check = Commands.CheckContent();
    core::Json Problems = core::Json::MakeArray();
    for (const runtime::ContentProblem& Problem : Check.Problems) {
        Problems.PushBack(core::Json{{"path", Problem.Path}, {"error", Problem.Message}});
    }
    return core::Json{{"checked_files", Check.CheckedFiles}, {"problems", std::move(Problems)}};
}

core::Result<core::Json> HandleContentReload(EditorCommandRegistry& Commands, const ContentReloadParams&) {
    Commands.GetRuntime().RequestFullReload();
    return core::Json{{"requested", true}};
}

}  // namespace

std::vector<EditorCommand> ListAssetCommands(const world::World&) {
    return {
        MakeCommand<EditorCommandKind::Control, &HandleAssetImport>(
            "asset_import",
            "Import a file from this computer into the open game's content: copies it to target (game://<folder>/"
            "<name>) and cooks it with plana_cooker to the asset key the game's build gives it: models "
            "(.gltf/.glb/.vrm/.fbx), images (.png/.jpg/.jpeg/.tga/.hdr/.ies), sounds (.wav/.mp3/.flac) and videos "
            "(.mp4/.mov/.webm/.mkv). A model also gets game://prefabs/<name>.prefab.json (one entity showing it, "
            "playing its first clip) to place with prefab_spawn. Existing files are refused unless replace is set, "
            "nothing is left behind on failure, and the new assets load at once. Returns the "
            "asset key, the files written, the cook report and the prefab"
        ),
        MakeCommand<EditorCommandKind::Query, &HandleContentCheck>(
            "content_check",
            "Read every JSON file of engine:// and game:// (scenes, prefabs, UI screens and styles, animation graphs, "
            "behaviors, particles, sequences, sound cues, tunings, string tables, playtests) as the game would, and "
            "return the wrong ones: the file, the field and the names it may have, or the engine:// and game:// paths "
            "that "
            "name no file. Run it after writing such files; "
            "the running scene does not change"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleContentReload>(
            "content_reload",
            "Re-read every watched file and the asset manifest on the next frame, for a change hot reload "
            "missed. The scene keeps running; scene_reload restarts it"
        ),
    };
}

}  // namespace plana::agent
