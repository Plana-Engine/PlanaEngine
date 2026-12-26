// Whose a key or a click is: the Editor's, the game's in its view, or the game's from an agent.

#include <catch2/catch_test_macros.hpp>

#if defined(PLANA_BUILD_EDITOR)
#include <string_view>

#include "PrefabYard.h"
#include "TestContentFiles.h"
#include "TestGpu.h"
#include "YardShell.h"
#include "plana/agent/EditSource.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

using namespace plana;
using platform::KeyCode;
using test::PrefabYard;
using test::YardShell;

namespace {

struct ClickCountResource {
    static constexpr std::string_view ResourceName = "ClickCount";
    u32 Clicks = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<ClickCountResource>("Clicks on the game's button")
                .Field("Clicks", &ClickCountResource::Clicks)
                .Build();
        return Descriptor;
    }
};

using ClickWorld = gameplay::GameWorld<world::Reads<gameplay::UiActionMessage>, world::Writes<ClickCountResource>>;

void CountClicks(ClickWorld& World) {
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        World.GetResource<ClickCountResource>().Clicks += Message.Action == "menu.start"_id ? 1u : 0u;
    }
}

class ButtonGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "button_game";
    }
    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterGameResource<ClickCountResource>();
        Components.RegisterUiAction("menu.start");
    }
    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        Systems.Add({.Name = "button_game.count", .Stage = world::SystemStage::PrePhysics}, CountClicks);
    }
};

// Its button covers the left half of the game's picture.
[[nodiscard]] core::Json MakeButtonScreen() {
    return {
        {"schema_version", 5},
        {"screen", "start"},
        {"entities",
         {{{"name", "start"},
           {"components",
            {{"Node",
              {{"position_type", "Absolute"}, {"left", "0px"}, {"top", "0px"}, {"width", "50%"}, {"height", "100%"}}},
             {"Button", {{"style", "button"}}},
             {"UiAction", {{"name", "menu.start"}}}}}}}},
    };
}

}  // namespace

TEST_CASE("plana::editor the game's buttons take clicks in the viewport", "[editor][input]") {
    ButtonGameModule Module;
    YardShell Test(PrefabYard::MakeYard(), &Module);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor input test");
    }
    runtime::Runtime& Engine = Test.Yard.GetEngine();
    REQUIRE(Engine.GetVfs().WriteTextAtomic("game://start.ui.json", core::ToCompactJsonText(MakeButtonScreen())));
    REQUIRE(Engine.LoadUiScreen("game://start.ui.json"));
    Engine.SetSimulationPaused(false);
    Test.Step(3);
    const auto CountedClicks = [&] {
        return Test.Yard.GetWorld().TryGetResource<ClickCountResource>()->Clicks;
    };
    const ui::UiNodeRect View = test::ValueOf(Test.Session.FindShellNode("viewport_image"));
    const core::Vec2 OnButton = View.MinPixels + (View.SizePixels * core::Vec2{0.4f, 0.5f});
    const core::Vec2 BesideIt = View.MinPixels + (View.SizePixels * core::Vec2{0.6f, 0.5f});
    Test.Click(BesideIt);
    Test.Step(2);
    CHECK(CountedClicks() == 0u);
    Test.Click(OnButton);
    Test.Step(2);
    CHECK(CountedClicks() == 1u);

    // A dialog of the Editor over the view takes them.
    Test.Yard.MoveTo(PrefabYard::PostUuid, 1.0);
    platform::InputFrame Close{};
    Close.QuitRequested = true;
    Engine.GetPlatform().InjectInput(Close);
    Test.Step(2);
    REQUIRE(Test.Session.FindShellNode("dialog_box").has_value());
    Test.Click(OnButton);
    Test.Step(2);
    CHECK(CountedClicks() == 1u);
}

TEST_CASE("plana::editor an agent's input plays the game and leaves the Editor alone", "[editor][input]") {
    YardShell Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor input test");
    }
    Test.Session.SelectEntity(Test.Yard.Find(PrefabYard::PostUuid));
    const core::Vec2 Row = Test.OutlinerRow(1);
    const auto Play = [&](const core::Json& Input) {
        REQUIRE(Test.Yard.GetCommands().Invoke(
            "sim_step",
            {{"frames", 2}, {"inputs", core::Json::MakeArray({Input})}},
            agent::EditSource::Agent("chat")
        ));
        Test.Step(1);
    };
    Play({{"keys", {"Delete"}}});
    CHECK(Test.Yard.HasEntity(PrefabYard::PostUuid));
    Play({{"keys", {"MouseLeft"}}, {"pointer", {Row.x, Row.y}}});
    CHECK(Test.IsSelected(PrefabYard::PostUuid));
    Play({{"keys", {"F8"}}});
    CHECK(Test.Session.GetPlayState() != editor::EditorPlayState::Playing);
}

TEST_CASE("plana::editor keys that a text field does not use work while typing", "[editor][input]") {
    YardShell Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor input test");
    }
    Test.Yard.MoveTo(PrefabYard::PostUuid, 3.0);
    Test.Session.SelectEntity(Test.Yard.Find(PrefabYard::PostUuid));
    Test.Click(Test.MiddleOf("chat_input"));

    Test.Press(KeyCode::Delete);
    CHECK(Test.Yard.HasEntity(PrefabYard::PostUuid));
    Test.Type("hello");
    Test.Press(KeyCode::KeyZ, {KeyCode::LeftControl});
    CHECK(Test.Yard.GetX(PrefabYard::PostUuid) == 3.0);
    test::EraseText(Test.Yard.GetEngine().GetPlatform(), "hello");
    Test.Step(2);
    Test.Press(KeyCode::KeyZ, {KeyCode::LeftControl});
    CHECK(Test.Yard.GetX(PrefabYard::PostUuid) == 0.0);
    Test.Press(KeyCode::F8);
    CHECK(Test.Session.GetPlayState() == editor::EditorPlayState::Playing);
}

TEST_CASE("plana::editor Delete with a Content Browser file picked keeps the selected entity", "[editor][input]") {
    YardShell Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor input test");
    }
    Test.Session.BringContentBrowserToFront();
    Test.Session.SelectEntity(Test.Yard.Find(PrefabYard::PostUuid));
    test::WaitForContentFiles(Test.Yard.GetEngine(), Test.Session);
    Test.Step(2);
    Test.Click(Test.MiddleOf("tile"));
    Test.Press(KeyCode::Delete);
    CHECK(Test.Yard.HasEntity(PrefabYard::PostUuid));

    Test.Click(Test.OutlinerRow(1));
    Test.Click(Test.OutlinerRow(0));
    REQUIRE(Test.IsSelected(PrefabYard::PostUuid));
    Test.Press(KeyCode::Delete);
    CHECK_FALSE(Test.Yard.HasEntity(PrefabYard::PostUuid));
}
#endif
