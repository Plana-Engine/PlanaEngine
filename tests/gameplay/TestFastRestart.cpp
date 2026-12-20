// Fast Restart (plana/gameplay/SaveGame.h, SaveScope::FastRestart): a build whose component changed since the file was
// written takes what it still has and reports the rest.

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/core/Reflection.h"
#include "plana/gameplay/GameModule.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

// The same component in two builds of a game: one name, two layouts.
namespace first_build {

struct FastRestartDoorComponent {
    bool IsOpen = false;
    f32 AngleDeg = 0.0f;
    i32 Code = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<FastRestartDoorComponent>("Test door, first build")
                .Field("IsOpen", &FastRestartDoorComponent::IsOpen)
                .Field("AngleDeg", &FastRestartDoorComponent::AngleDeg)
                .Field("Code", &FastRestartDoorComponent::Code)
                .Build();
        return Descriptor;
    }
};

}  // namespace first_build

namespace second_build {

struct FastRestartDoorComponent {
    bool IsOpen = false;
    std::string Code = "none";
    f32 SpeedMps = 2.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<FastRestartDoorComponent>("Test door, second build")
                .Field("IsOpen", &FastRestartDoorComponent::IsOpen)
                .Field("Code", &FastRestartDoorComponent::Code)
                .Field("SpeedMps", &FastRestartDoorComponent::SpeedMps)
                .Build();
        return Descriptor;
    }
};

}  // namespace second_build

using DoorV1Component = first_build::FastRestartDoorComponent;
using DoorV2Component = second_build::FastRestartDoorComponent;

template <typename DoorType>
class DoorModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "fast_restart_door";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterComponent<DoorType>();
    }

    void OnRegisterSystems(gameplay::GameSystemRegistrar& /*Systems*/) override {}
};

}  // namespace

TEST_CASE(
    "A Fast Restart into a build whose component changed keeps the rest and reports what it dropped",
    "[gameplay][runtime]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Folder("plana_fast_restart_door");
    const std::string Snapshot = (Folder.Path / "fast_restart.json").string();
    constexpr std::string_view Scene = "engine://scenes/default_sandbox.scene.json";

    u64 SavedTick = 0;
    {
        DoorModule<DoorV1Component> Module;
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-fast-restart-v1", Scene);
        Config.GameModule = &Module;
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(Config));
        REQUIRE(Engine.StepFrame());
        world::World& LiveWorld = Engine.GetWorld();
        const world::EntityId Door = LiveWorld.Spawn("Door");
        LiveWorld.AddOrReplace<DoorV1Component>(Door, DoorV1Component{.IsOpen = true, .AngleDeg = 80.0f, .Code = 1234});
        REQUIRE(Engine.StepFrame());
        const world::EntityId Renamed = LiveWorld.FindEntityByName("Props");
        REQUIRE(Renamed.IsValid());
        LiveWorld.Get<world::NameComponent>(Renamed).Name = "Floor";
        Engine.GetSceneEdits().RecordName(LiveWorld, Renamed);
        Engine.SetSimulationPaused(true);
        SavedTick = Engine.GetStats().SimTicksExecuted;
        REQUIRE(Engine.WriteFastRestart(Snapshot));
        Engine.Shutdown();
    }

    DoorModule<DoorV2Component> Module;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-fast-restart-v2", Scene);
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    const core::Result<std::vector<std::string>> Dropped = Engine.LoadFastRestart(Snapshot);
    REQUIRE(Dropped);
    REQUIRE(Dropped->size() == 2u);
    CHECK((*Dropped)[0] == "FastRestartDoor.angle_deg: no such field in this build");
    CHECK((*Dropped)[1].starts_with("FastRestartDoor.code: "));

    const world::World& LiveWorld = Engine.GetWorld();
    const world::EntityId Door = LiveWorld.FindEntityByName("Door");
    REQUIRE(Door.IsValid());
    const auto& Restored = LiveWorld.Get<DoorV2Component>(Door);
    CHECK(Restored.IsOpen);
    CHECK(Restored.Code == "none");
    CHECK(Restored.SpeedMps == 2.0f);

    CHECK(Engine.GetStats().SimTicksExecuted == SavedTick);
    CHECK(Engine.IsSimulationPaused());
    CHECK(LiveWorld.FindEntityByName("Floor").IsValid());
    CHECK(Engine.GetSceneEdits().GetEntityCount() == 1u);
    Engine.Shutdown();
}
