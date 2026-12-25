#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <utility>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/asset/AssetFormat.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/UiAction.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

#if defined(PLANA_HAS_COOKER)
#include "TestTwoColorsIvf.h"
#include "plana/cooker/VideoCooker.h"

using namespace plana;

namespace {

struct VideoLogResource {
    static constexpr std::string_view ResourceName = "VideoLog";
    u32 Finished = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<VideoLogResource>("Test game resource: finished videos heard.")
                .Field("Finished", &VideoLogResource::Finished)
                .Build();
        return Descriptor;
    }
};

using VideoWorld = gameplay::GameWorld<world::Reads<gameplay::UiActionMessage>, world::Writes<VideoLogResource>>;

void CountFinished(VideoWorld& World) {
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        if (Message.Action == "intro.done"_id) {
            ++World.GetResource<VideoLogResource>().Finished;
        }
    }
}

enum class VideoGameState : u8 {
    Playing,
};
enum class VideoGamePause : u8 {
    Menu,
};

class VideoGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "video_game";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterGameState(VideoGameState::Playing);
        Components.RegisterPauseState<VideoGamePause>();
        Components.RegisterGameResource<VideoLogResource>();
        Components.RegisterUiAction("intro.done");
    }

    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        Systems.Add({.Name = "video_game.count", .Stage = world::SystemStage::PrePhysics}, CountFinished);
        Systems.AddInState(
            VideoGamePause::Menu,
            {.Name = "video_game.count_in_menu",
             .Stage = world::SystemStage::PrePhysics,
             .After = {"video_game.count"}},
            CountFinished
        );
    }
};

constexpr std::string_view IntroScreen = R"({
  "schema_version": 5,
  "screen": "intro",
  "entities": [
    {"uuid": "7b000000-0000-4000-8000-000000000011", "name": "clip", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "320px", "height": "180px"},
      "VideoNode": {"video": "engine://videos/two_colors", "finished_action": "intro.done"}}}
  ]
})";

void WriteFile(const std::filesystem::path& Path, std::string_view Text) {
    std::filesystem::create_directories(Path.parent_path());
    std::ofstream Out(Path, std::ios::binary);
    Out.write(Text.data(), static_cast<std::streamsize>(Text.size()));
}

u32 Finished(runtime::Runtime& Engine) {
    return std::as_const(Engine.GetWorld()).TryGetResource<VideoLogResource>()->Finished;
}

}  // namespace

TEST_CASE("A rendering runtime plays a VideoNode's video and sends its finished action once", "[video][runtime][ui]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Content("plana-ui-video");
    std::error_code Ignored;
    std::filesystem::create_directories(Content.Path / "ui", Ignored);
    REQUIRE(
        std::filesystem::copy_file(
            test::GetContentDirectory() / "ui" / "default_styles.json",
            Content.Path / "ui" / "default_styles.json",
            Ignored
        )
    );
    WriteFile(Content.Path / "ui" / "intro.ui.json", IntroScreen);
    core::Result<cooker::CookedVideo> Cooked = cooker::CookVideoData(test::TwoColorsIvf, {}, core::Uuid{3u, 4u});
    REQUIRE(Cooked);
    WriteFile(
        Content.Path / "cooked" / "two_colors.passet",
        std::string_view(reinterpret_cast<const char*>(Cooked->ContainerBytes.data()), Cooked->ContainerBytes.size())
    );
    const core::Json Manifest = {
        {"schema_version", asset::AssetManifestSchemaVersion},
        {"assets", {{"engine://videos/two_colors", {{"cooked_path", "cooked/two_colors.passet"}}}}},
    };
    WriteFile(Content.Path / "cooked" / "asset_manifest.json", core::ToCanonicalJsonText(Manifest));

    VideoGameModule Module;
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-ui-video", "", 320, 180);
    Config.ContentRootDirectory = Content.Path.generic_string();
    Config.GameModule = &Module;
    Config.InitialUiScreenPath = "engine://ui/intro.ui.json";
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the UI video runtime test");
    }

    const bool InPause = GENERATE(false, true);
    CAPTURE(InPause);
    if (InPause) {
        Engine.GetWorld().SendRequest(gameplay::ChangeGameState(VideoGameState::Playing));
        Engine.GetWorld().SendRequest(gameplay::PauseGame(VideoGamePause::Menu));
    }

    // The clip is one second long; the action goes out once the sound reaches its end, and only once.
    REQUIRE(Engine.StepFrames(30) == 30);
    CHECK(Finished(Engine) == 0u);
    REQUIRE(Engine.StepFrames(60) == 60);
    CHECK(Finished(Engine) == 1u);
    REQUIRE(Engine.StepFrames(30) == 30);
    CHECK(Finished(Engine) == 1u);
    Engine.Shutdown();
}

#endif
