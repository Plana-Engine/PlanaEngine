// UI actions (plana/gameplay/UiAction.h): a game registers the actions it handles and reads a UiActionMessage for each
// UiActionRequest the UI sent, on the next tick.

#include <catch2/catch_test_macros.hpp>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

struct MenuLogResource {
    static constexpr std::string_view ResourceName = "MenuLog";
    u32 Resumed = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<MenuLogResource>("MenuLog", "Test game resource: menu actions heard.")
                .Field("Resumed", &MenuLogResource::Resumed)
                .Build();
        return Descriptor;
    }
};

using MenuWorld = gameplay::GameWorld<world::Reads<gameplay::UiActionMessage>, world::Writes<MenuLogResource>>;

void HandleMenu(MenuWorld& World) {
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        if (Message.Action == "menu.resume"_id) {
            ++World.GetResource<MenuLogResource>().Resumed;
        }
    }
}

class MenuGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "menu_game";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterGameResource<MenuLogResource>();
        Components.RegisterUiAction("menu.resume");
    }

    core::Result<void> OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        return Systems.Add({.Name = "menu_game.menu", .Stage = world::SystemStage::PrePhysics}, HandleMenu);
    }
};

u32 Resumed(runtime::Runtime& Engine) {
    return std::as_const(Engine.GetWorld()).TryGetResource<MenuLogResource>()->Resumed;
}

}  // namespace

TEST_CASE("A UI action reaches the game's systems once, on the next tick", "[gameplay][ui]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    MenuGameModule Module;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-ui-action");
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));

    const auto* Found = std::as_const(Engine.GetWorld()).TryGetResource<gameplay::UiActionNames>();
    REQUIRE(Found != nullptr);
    const gameplay::UiActionNames& Names = *Found;
    CHECK(Names.Names == std::vector<core::StringId>{"menu.resume"_id});
    CHECK(Names.Has("menu.resume"_id));
    CHECK_FALSE(Names.Has("menu.quit"_id));

    Engine.GetWorld().SendRequest(gameplay::UiActionRequest{.Action = "menu.resume"_id});
    REQUIRE(Engine.StepFrames(3) == 3);
    CHECK(Resumed(Engine) == 1u);

    // While tools pause the game the action waits, and arrives once the game moves.
    Engine.SetSimulationPaused(true);
    Engine.GetWorld().SendRequest(gameplay::UiActionRequest{.Action = "menu.resume"_id});
    REQUIRE(Engine.StepFrames(3) == 3);
    CHECK(Resumed(Engine) == 1u);
    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(Resumed(Engine) == 2u);
    Engine.Shutdown();
}

TEST_CASE("A UI action name is a name without spaces", "[gameplay][ui]") {
    world::World Target;
    gameplay::RegisterUiActionTypes(Target);
    CHECK(gameplay::AddUiActionName(Target, "menu.resume"));
    CHECK(gameplay::AddUiActionName(Target, "menu.resume"));
    CHECK_FALSE(gameplay::AddUiActionName(Target, ""));
    CHECK_FALSE(gameplay::AddUiActionName(Target, "menu resume"));
    CHECK(Target.TryGetResource<gameplay::UiActionNames>()->Names.size() == 1u);
}
