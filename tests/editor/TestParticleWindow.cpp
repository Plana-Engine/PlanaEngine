#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#if defined(PLANA_BUILD_EDITOR)
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "AiChatPanel.h"
#include "EditorShell.h"
#include "FieldRows.h"
#include "ParticlePanel.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/editor/EditorApp.h"
#include "plana/platform/InputFrame.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"

using namespace plana;

namespace {

constexpr std::string_view FirePath = "game://particles/fire.particle.json";

[[nodiscard]] core::Json MakeFire() {
    return {
        {"schema_version", 1},
        {"emitters",
         core::Json::MakeArray({
             {{"name", "flames"},
              {"spawn", {{"rate_per_sec", 40.0}}},
              {"init",
               core::Json::MakeArray({
                   {{"type", "Lifetime"}, {"sec", {{"random", {0.5, 0.8}}}}},
                   {{"type", "ConeVelocity"}, {"angle_deg", 10.0}, {"speed_mps", 1.0}},
                   {{"type", "Size"}, {"m", 0.5}},
               })},
              {"update",
               core::Json::MakeArray({
                   {{"type", "ColorOverLife"},
                    {"color",
                     {{"gradient",
                       core::Json::MakeArray({
                           core::Json::MakeArray({0.0, {1.0, 0.5, 0.1, 1.0}}),
                           core::Json::MakeArray({1.0, {1.0, 0.1, 0.0, 0.0}}),
                       })}}}},
                   {{"type", "SizeOverLife"},
                    {"scale", {{"over_life", core::Json::MakeArray({{0.0, 0.5}, {0.4, 1.0}, {1.0, 0.2}})}}}},
               })},
              {"render",
               {{"type", "Sprite"},
                {"texture", "engine://particles/textures/soft_circle"},
                {"blend_mode", "Additive"},
                {"emissive_nits", 800.0}}}},
             {{"name", "smoke"},
              {"spawn", {{"rate_per_sec", 10.0}}},
              {"init", core::Json::MakeArray({{{"type", "Lifetime"}, {"sec", 1.0}}, {{"type", "Size"}, {"m", 0.3}}})},
              {"render", {{"type", "Sprite"}, {"texture", "engine://particles/textures/soft_circle"}}}},
         })},
    };
}

// The rows a person sees with every section and group open.
struct PanelRows {
    editor::EditorShell Shell;
    editor::ParticlePanel Panel;
    core::Json Effect = runtime::Runtime::KeyParticleEffectByName(MakeFire());
    editor::FieldRows Rows;

    PanelRows() {
        Panel.Open(
            runtime::Runtime::DescribeParticleEffectValues(),
            {"engine://particles/textures/leaf", "engine://particles/textures/soft_circle"}
        );
        Panel.AddRows(Effect, "flames", editor::FieldSections{.ShowAll = true}, Rows, Shell);
    }

    [[nodiscard]] usize Find(std::string_view Key, usize Part = 0) const {
        INFO("the row for " << Key);
        const auto Found = std::ranges::find_if(Rows.Sources, [&](const editor::FieldRowSource& Source) {
            return Source.Kind == editor::FieldRowKind::Field && Source.Field->JsonKey == Key &&
                test::ValueOf(Source.Particle).Part == Part;
        });
        REQUIRE(Found != Rows.Sources.end());
        return static_cast<usize>(Found - Rows.Sources.begin());
    }

    // The value of Key in the patch that Action asks for.
    [[nodiscard]] core::Json Edit(usize Row, const ui::UiRequestedAction& Action) {
        const std::optional<core::Json> Patch = Panel.ReadEdit(Rows.Sources[Row], Action);
        core::Json At = test::ValueOf(Patch)["emitters"]["flames"];
        for (const std::string& Name : test::ValueOf(Rows.Sources[Row].Particle).Section) {
            At = core::Json(At[Name]);
        }
        return At[Rows.Sources[Row].Field->JsonKey];
    }
};

[[nodiscard]] ui::UiRequestedAction Type(core::StringId Action, std::string Text) {
    return {.Action = Action, .Input = 1.0f, .Text = std::move(Text)};
}

struct FireEditor {
    test::ScopedTemporaryDirectory GameRoot{"plana_particle_window"};
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    editor::EditorSession Session;
    bool Started = false;

    FireEditor() {
        std::filesystem::create_directories(GameRoot.Path / "particles");
        std::ofstream(GameRoot.Path / "particles" / "fire.particle.json") << core::ToCanonicalJsonText(MakeFire());
        runtime::RuntimeConfig Config{};
        Config.InstanceName = "plana-particle-window-test";
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Enabled;
        Config.ContentRootDirectory = test::GetContentDirectory().string();
        Config.GameContentRootDirectory = GameRoot.Path.string();
        Config.CaptureDirectory = (GameRoot.Path / "captures").string();
        Config.InitialScenePath = std::string(FirePath);
        Config.Window.Width = 1280;
        Config.Window.Height = 720;
        const editor::EditorConfig Tools{.StartPaused = true, .EditorExecutablePath = "missing_editor"};
        Started =
            Engine.Initialize(Config).has_value() && Session.Initialize(Commands, Tools) && Engine.StepFrames(4) == 4;
    }

    ~FireEditor() {
        Session.Shutdown();
        Engine.Shutdown();
    }

    FireEditor(const FireEditor&) = delete;
    FireEditor& operator=(const FireEditor&) = delete;

    void Click(core::Vec2 At) {
        // The click may close the Editor, so not every frame has to run.
        for (const bool Down : {true, false}) {
            platform::InputFrame Frame{};
            Frame.PointerPosition = At;
            Frame.SetKeyDown(platform::KeyCode::MouseLeft, Down);
            Frame.RecordKeyEvent(platform::KeyCode::MouseLeft, Down);
            Engine.GetPlatform().InjectInput(Frame);
            Engine.StepFrames(1);
        }
        Engine.StepFrames(1);
    }

    [[nodiscard]] core::Vec2 MiddleOf(std::string_view Name) const {
        const std::optional<ui::UiNodeRect> Found = Session.FindShellNode(Name);
        INFO(Name);
        return test::ValueOf(Found).MinPixels + test::ValueOf(Found).SizePixels * 0.5f;
    }

    [[nodiscard]] core::Json Inspect() {
        const core::Result<core::Json> Read =
            Commands.Invoke("particle_inspect", core::Json::MakeObject(), agent::EditSource::Human());
        REQUIRE(Read);
        return *Read;
    }

    void SaveImage(std::string_view Name) {
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image));
        test::SaveTestImage(Name, Image);
    }
};

}  // namespace

TEST_CASE("An open effect's rows cover every value of its emitters", "[editor][particles]") {
    const PanelRows Test;
    CHECK(Test.Rows.Items.size() == Test.Rows.Sources.size());
    CHECK(Test.Rows.Items.front().Label == "flames");
    CHECK(Test.Rows.Items[Test.Find("rate_per_sec")].Value == "40");
    CHECK(Test.Rows.Items[Test.Find("burst_count")].Value == "0");
    const editor::EditorFieldItem& Life = Test.Rows.Items[Test.Find("sec")];
    CHECK(Life.X == "0.5");
    CHECK(Life.Y == "0.8");
    const editor::EditorFieldItem& Middle = Test.Rows.Items[Test.Find("scale", 1)];
    CHECK(Middle.X == "0.4");
    CHECK(Middle.Y == "1");
    const editor::EditorFieldItem& Texture = Test.Rows.Items[Test.Find("texture")];
    REQUIRE(Texture.Options.size() == 3u);
    CHECK(Texture.Options[Texture.Selected] == "engine://particles/textures/soft_circle");
    const editor::EditorFieldItem& Blend = Test.Rows.Items[Test.Find("blend_mode")];
    CHECK(Blend.Options[Blend.Selected] == "Additive");
    CHECK_FALSE(Test.Rows.Items[Test.Find("color", 1)].Swatch.empty());
}

TEST_CASE("An effect's rows write what was typed or dragged in the file's shapes", "[editor][particles]") {
    PanelRows Test;
    SECTION("a range that closes becomes one number, and an end pushes the other") {
        const usize Row = Test.Find("sec");
        CHECK(Test.Edit(Row, Type("editor.field_y"_id, "1.5")) == core::Json{{"random", {0.5, 1.5}}});
        CHECK(Test.Edit(Row, Type("editor.field_y"_id, "0.5")) == core::Json(0.5));
        CHECK(Test.Edit(Row, Type("editor.field_x"_id, "2")) == core::Json(2.0));
        CHECK(Test.Edit(Test.Find("speed_mps"), Type("editor.field_y"_id, "3")) == core::Json{{"random", {1.0, 3.0}}});
    }
    SECTION("a slider without limits scales from where the drag starts") {
        const usize Row = Test.Find("rate_per_sec");
        const auto Slide = [](f32 To) {
            return ui::UiRequestedAction{.Action = "editor.field_slider"_id, .Input = To};
        };
        CHECK_FALSE(Test.Panel.ReadEdit(Test.Rows.Sources[Row], Slide(0.3f)).has_value());
        CHECK(Test.Edit(Row, Slide(0.8f)) == core::Json(160.0));
        CHECK(Test.Edit(Row, Slide(0.05f)) == core::Json(20.0));
        Test.Panel.EndDrag();
        CHECK_FALSE(Test.Panel.ReadEdit(Test.Rows.Sources[Test.Find("sec")], Slide(0.5f)).has_value());
        CHECK(Test.Edit(Test.Find("sec"), Slide(0.75f)) == core::Json{{"random", {1.0, 1.6}}});
    }
    SECTION("keys keep the order of their lives, and the last one left is a plain value") {
        CHECK(
            Test.Edit(Test.Find("scale", 0), Type("editor.field_x"_id, "0.7")) ==
            core::Json{{"over_life", core::Json::MakeArray({{0.4, 1.0}, {0.7, 0.5}, {1.0, 0.2}})}}
        );
        const editor::FieldRowSource& Color = Test.Rows.Sources[Test.Find("color", 1)];
        const core::Json Removed = editor::ParticlePanel::MakeRemoval(Color, test::ValueOf(Color.Particle));
        CHECK(
            Removed["emitters"]["flames"]["update"]["ColorOverLife"]["color"] ==
            core::Json::MakeArray({1.0, 0.5, 0.1, 1.0})
        );
        const core::Json Added = editor::ParticlePanel::MakeKeyAdded(Color, test::ValueOf(Color.Particle));
        const core::Json& Keys = Added["emitters"]["flames"]["update"]["ColorOverLife"]["color"]["gradient"];
        REQUIRE(Keys.Size() == 3u);
        CHECK(Keys[1u] == core::Json::MakeArray({0.5, {1.0, 0.3, 0.05, 0.5}}));
    }
    SECTION("no texture takes the value away") {
        const ui::UiRequestedAction None{.Action = "editor.field_enum"_id, .Input = 0.0f};
        CHECK(Test.Edit(Test.Find("texture"), None).IsNull());
    }
}

TEST_CASE("The Add list offers only modules the emitter can take and does not have", "[editor][particles]") {
    PanelRows Test;
    const auto Offers = [&Test](std::string_view Label) {
        return std::ranges::contains(
            Test.Panel.ListAdditions(Test.Effect, "flames"),
            Label,
            &editor::ParticlePanel::Addition::Label
        );
    };
    CHECK(Offers("Drag"));
    CHECK(Offers("flipbook"));
    CHECK_FALSE(Offers("Size"));
    Test.Effect["emitters"]["flames"]["render"] = core::Json{{"type", "Ribbon"}};
    CHECK_FALSE(Offers("flipbook"));
    CHECK_FALSE(Offers("Rotation"));
    Test.Effect["emitters"]["emitter"] = core::Json::MakeObject();
    CHECK(editor::ParticlePanel::MakeNewEmitter(Test.Effect).Detail == "emitter_2");
}

TEST_CASE("The AI chat is told which particle effect is open", "[editor][particles]") {
    const std::string Header = editor::BuildAiChatContextHeader(
        {.ScenePath = std::string(FirePath), .ParticleEffectOpen = true, .SelectedEmitter = "smoke"}
    );
    CHECK(Header.contains(FirePath));
    CHECK(Header.contains("particle_patch"));
    CHECK(Header.contains("selected emitter=smoke"));
}

TEST_CASE("The Editor plays an open particle effect and edits its emitters", "[editor][particles]") {
    FireEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping particle window test");
    }
    CHECK_FALSE(Test.Engine.IsSimulationPaused());
    REQUIRE(Test.Engine.StepFrames(50) == 50);
    Test.SaveImage("editor_particle_window");

    // The first emitter's eye hides it, and its row shows it alone in Details.
    Test.Click(Test.MiddleOf("visibility"));
    CHECK(Test.Inspect()["hidden_emitters"] == core::Json::MakeArray({"flames"}));
    CHECK_FALSE(Test.Session.GetSelectedEntity().IsValid());
    Test.Click(Test.MiddleOf("visibility"));
    CHECK(Test.Inspect()["hidden_emitters"].IsEmpty());
    Test.Click(Test.MiddleOf("label"));
    REQUIRE(Test.Engine.StepFrames(30) == 30);
    Test.SaveImage("editor_particle_window_emitter");

    // Saving writes the unsaved change and nothing else needs one.
    REQUIRE(Test.Commands.Invoke(
        "particle_patch",
        {{"patch", {{"emitters", {{"flames", {{"spawn", {{"rate_per_sec", 90.0}}}}}}}}}},
        agent::EditSource::Human()
    ));
    CHECK(test::ValueOf(Test.Inspect()["unsaved"].AsBool()));
    Test.Click(Test.MiddleOf("toolbar_save"));
    CHECK_FALSE(test::ValueOf(Test.Inspect()["unsaved"].AsBool()));

    // Closing the window asks first while something is unsaved.
    REQUIRE(Test.Commands.Invoke(
        "particle_patch",
        {{"patch", {{"emitters", {{"flames", {{"spawn", {{"rate_per_sec", 20.0}}}}}}}}}},
        agent::EditSource::Human()
    ));
    platform::InputFrame Close{};
    Close.QuitRequested = true;
    Test.Engine.GetPlatform().InjectInput(Close);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.SaveImage("editor_particle_window_unsaved");
    CHECK_FALSE(Test.Engine.GetPlatform().ShouldQuit());

    // A save that is refused, here because the file changed on disk, keeps the window and the change.
    const std::filesystem::path File = Test.GameRoot.Path / "particles" / "fire.particle.json";
    const std::filesystem::path Saved = Test.GameRoot.Path / "saved.json";
    std::filesystem::copy_file(File, Saved);
    std::ofstream(File) << core::ToCanonicalJsonText(MakeFire());
    Test.Click(Test.MiddleOf("dialog_confirm"));
    CHECK_FALSE(Test.Engine.GetPlatform().ShouldQuit());
    CHECK(Test.Engine.ListUnsavedParticleEffects().size() == 1u);
    std::filesystem::copy_file(Saved, File, std::filesystem::copy_options::overwrite_existing);

    Test.Click(Test.MiddleOf("dialog_confirm"));
    CHECK(Test.Engine.GetPlatform().ShouldQuit());
    CHECK(Test.Engine.ListUnsavedParticleEffects().empty());
}
#endif
