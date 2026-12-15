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

// The door component as the first build has it.
struct DoorV1Component {
    bool IsOpen = false;
    f32 AngleDeg = 0.0f;
    i32 Code = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<DoorV1Component>("FastRestartDoor", "Test door, first build")
                .Field("IsOpen", &DoorV1Component::IsOpen)
                .Field("AngleDeg", &DoorV1Component::AngleDeg)
                .Field("Code", &DoorV1Component::Code)
                .Build();
        return Descriptor;
    }
};

// The same component rebuilt: AngleDeg removed, Code now text, SpeedMps added.
struct DoorV2Component {
    bool IsOpen = false;
    std::string Code = "none";
    f32 SpeedMps = 2.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<DoorV2Component>("FastRestartDoor", "Test door, second build")
                .Field("IsOpen", &DoorV2Component::IsOpen)
                .Field("Code", &DoorV2Component::Code)
                .Field("SpeedMps", &DoorV2Component::SpeedMps)
                .Build();
        return Descriptor;
    }
};

template <typename DoorType>
class DoorModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "fast_restart_door";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterComponent<DoorType>();
    }

    core::Result<void> OnRegisterSystems(gameplay::GameSystemRegistrar& /*Systems*/) override {
        return {};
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

    // First build: a door spawned while playing, opened, with every field set; one unsaved edit; paused.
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

    // Second build: the door comes back open; the removed and the retyped field are reported, the added one starts at
    // its default, and so does the retyped one.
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

    // The tick, the pause and the unsaved edit go on.
    CHECK(Engine.GetStats().SimTicksExecuted == SavedTick);
    CHECK(Engine.IsSimulationPaused());
    CHECK(LiveWorld.FindEntityByName("Floor").IsValid());
    CHECK(Engine.GetSceneEdits().GetEntityCount() == 1u);
    Engine.Shutdown();
}
