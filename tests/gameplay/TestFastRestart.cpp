// Fast Restart (plana/gameplay/SaveGame.h, SaveScope::FastRestart): a build whose component changed since the file was
// written takes what it still has and reports the rest.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestResult.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/gameplay/GameModule.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SystemScheduler.h"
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

// The door under another name, so the number of component types stays the same.
struct RenamedDoorComponent {
    bool IsOpen = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<RenamedDoorComponent>("Test door, renamed")
                                                           .Field("IsOpen", &RenamedDoorComponent::IsOpen)
                                                           .Build();
        return Descriptor;
    }
};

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

using DoorWorld = gameplay::GameWorld<world::Reads<>, world::Writes<DoorV1Component>>;

class UnorderedDoorModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "fast_restart_door";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterComponent<DoorV1Component>();
    }

    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        for (const std::string_view Name : {"fast_restart_door.open", "fast_restart_door.close"}) {
            Systems.Add({.Name = std::string(Name), .Stage = world::SystemStage::Gameplay}, +[](DoorWorld&) {});
        }
    }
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
        REQUIRE(Engine.PatchTuning("animation", {{"lod_half_rate_distance_m", 77.0}}));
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
    const core::Json Animation = LiveWorld.TuningToJson("animation", core::FieldFilter::Saved);
    CHECK(Animation["lod_half_rate_distance_m"] == 77.0);
    Engine.Shutdown();
}

TEST_CASE("Game code whose systems do not build leaves the running game untouched", "[gameplay][runtime]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    DoorModule<DoorV1Component> Module;
    runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-swap-refused", "engine://scenes/default_sandbox.scene.json");
    Config.GameModule = &Module;
    Config.DeterministicClock = true;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(Engine.StepFrame());
    world::World& LiveWorld = Engine.GetWorld();
    const world::EntityId Door = LiveWorld.Spawn("Door");
    LiveWorld.AddOrReplace<DoorV1Component>(Door, DoorV1Component{.IsOpen = true, .AngleDeg = 80.0f, .Code = 1234});
    const world::EntityId Renamed = LiveWorld.FindEntityByName("Props");
    REQUIRE(Renamed.IsValid());
    LiveWorld.Get<world::NameComponent>(Renamed).Name = "Floor";
    Engine.GetSceneEdits().RecordName(LiveWorld, Renamed);
    const u64 Tick = Engine.GetStats().SimTicksExecuted;
    const std::string StateHash = Engine.ComputeSimulationStateHash();

    UnorderedDoorModule Unordered;
    const std::string Failure = test::FailureMessage(Engine.SwapGameModule(&Unordered));
    CHECK(Failure.contains("fast_restart_door.open"));
    CHECK(Failure.contains("fast_restart_door.close"));

    CHECK(Engine.TryGetGameModule() == &Module);
    CHECK(Engine.ComputeSimulationStateHash() == StateHash);
    CHECK(Engine.GetSceneEdits().GetEntityCount() == 1u);
    REQUIRE(LiveWorld.IsAlive(Door));
    CHECK(LiveWorld.Get<DoorV1Component>(Door).Code == 1234);
    CHECK(Engine.StepFrame());
    CHECK(Engine.GetStats().SimTicksExecuted == Tick + 1u);
    Engine.Shutdown();
}

TEST_CASE("Swapped game code that renames a component is in the command list at once", "[gameplay][runtime][agent]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    DoorModule<DoorV1Component> Module;
    DoorModule<RenamedDoorComponent> Renamed;
    runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-swap-renamed", "engine://scenes/default_sandbox.scene.json");
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(Engine.StepFrame());
    agent::EditorCommandRegistry Commands(Engine);
    const auto SpawnTakes = [&Commands](std::string_view Component) {
        const agent::EditorCommand* const Spawn = Commands.FindCommand("entity_spawn");
        return Spawn != nullptr && Spawn->InputSchema["properties"]["components"]["properties"].Contains(Component);
    };
    REQUIRE(SpawnTakes("FastRestartDoor"));
    const usize TypeCount = Engine.GetWorld().GetRegisteredComponents().size();

    REQUIRE(Engine.SwapGameModule(&Renamed));
    REQUIRE(Engine.GetWorld().GetRegisteredComponents().size() == TypeCount);
    CHECK(SpawnTakes("RenamedDoor"));
    CHECK_FALSE(SpawnTakes("FastRestartDoor"));
    Engine.Shutdown();
}
