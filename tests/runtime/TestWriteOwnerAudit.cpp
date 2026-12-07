#include <array>
#include <catch2/catch_test_macros.hpp>
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#include "TestRuntimeConfig.h"
#include "ThirdPersonSampleSession.h"
#include "plana/core/Reflection.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ComponentPool.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/World.h"

// AGENTS.md rule `write-owner`: what an engine system computes lives in a <Name>RuntimeComponent that only its module
// can write. This test plays scenes with every engine system watched and fails when one changes a reflected field of
// any other component, unless the field is listed in AllowedEngineWrites with the reason the engine writes it.
// Transform is the one component many modules write, each for its own entities: watching every system (game ones too),
// it fails when anything but physics writes the Transform of an entity physics moves
// (physics::TransformMovedByPhysics), when physics writes any other, or when two modules write the Transform of the
// same entity.

namespace {

using namespace plana;

struct AllowedEngineWrite {
    // "<Component>.<Field>" (C++ field names), or "<Component>.*" for every field.
    std::string_view Field;
    std::string_view Reason;
};

constexpr std::array AllowedEngineWrites{
    AllowedEngineWrite{
        .Field = "CharacterController.ReferenceYawRad",
        .Reason = "The camera rig turns the player's move input to where the camera looks"
    },
    AllowedEngineWrite{
        .Field = "ThirdPersonCamera.OrbitYawDeg",
        .Reason = "Look direction: the rig turns it with the mouse and auto-align, a game may aim or reset it"
    },
    AllowedEngineWrite{
        .Field = "ThirdPersonCamera.OrbitPitchDeg",
        .Reason = "Look direction, as ThirdPersonCamera.OrbitYawDeg"
    },
    AllowedEngineWrite{
        .Field = "FirstPersonCamera.YawDeg",
        .Reason = "Look direction, as ThirdPersonCamera.OrbitYawDeg"
    },
    AllowedEngineWrite{
        .Field = "FirstPersonCamera.PitchDeg",
        .Reason = "Look direction, as ThirdPersonCamera.OrbitYawDeg"
    },
    AllowedEngineWrite{
        .Field = "Camera.FovYDegrees",
        .Reason = "The view of whoever drives the camera (rig speed zoom, timeline camera clip, game)"
    },
    AllowedEngineWrite{
        .Field = "Camera.CutSerial",
        .Reason = "A cut counter every camera driver bumps (timeline seek, rig snap, game)"
    },
    AllowedEngineWrite{
        .Field = "Camera.CurrentFocusDistanceM",
        .Reason = "One smoothed value of runtime.camera_focus (small exception)"
    },
};

constexpr std::string_view TransformName = "Transform";

[[nodiscard]] bool IsAllowed(std::string_view Field) {
    const std::string_view Component = Field.substr(0, Field.find('.'));
    if (Component == TransformName) {
        return true;  // Checked per entity (RequireOneTransformOwnerPerEntity).
    }
    for (const AllowedEngineWrite& Allowed : AllowedEngineWrites) {
        if (Allowed.Field == Field ||
            (Allowed.Field.ends_with(".*") && Allowed.Field.substr(0, Allowed.Field.size() - 2) == Component)) {
            return true;
        }
    }
    return false;
}

// Engine systems are named "<module>.<system>"; a game module's systems start with the game's name.
[[nodiscard]] bool IsEngineSystem(std::string_view Name) {
    constexpr std::array<std::string_view, 7>
        EngineModules{"anim.", "audio.", "gameplay.", "physics.", "render.", "runtime.", "world."};
    for (const std::string_view Module : EngineModules) {
        if (Name.starts_with(Module)) {
            return true;
        }
    }
    return false;
}

// A system's module: its name up to the first dot ("physics.step" -> "physics", "my_game.move" -> "my_game").
[[nodiscard]] std::string ModuleOf(std::string_view SystemName) {
    return std::string(SystemName.substr(0, SystemName.find('.')));
}

// Every reflected field of every component no module owns, by (component name, entity).
using WorldSnapshot = std::map<std::pair<std::string, u64>, nlohmann::json>;

[[nodiscard]] std::set<u64> EntitiesMovedByPhysics(const world::World& WorldRef) {
    std::set<u64> Moved;
    WorldRef.EachDeterministic<world::TransformComponent>([&](world::EntityId Entity,
                                                              const world::TransformComponent& /*Transform*/) {
        if (physics::TransformMovedByPhysics(WorldRef, Entity)) {
            Moved.insert(Entity.Pack64());
        }
    });
    return Moved;
}

[[nodiscard]] WorldSnapshot TakeSnapshot(const world::World& WorldRef) {
    WorldSnapshot Snapshot;
    for (const core::TypeDescriptor* Descriptor : WorldRef.GetRegisteredComponents()) {
        const world::IComponentPool* Pool = WorldRef.FindPoolByName(Descriptor->Name);
        if (Pool == nullptr || Pool->HasWriteOwner()) {
            continue;
        }
        for (const world::EntityId Entity : Pool->GetDenseEntities()) {
            nlohmann::json Fields;
            if (Pool->SerializeEntityJson(Entity, Fields, core::FieldFlags::None)) {
                Snapshot.emplace(std::make_pair(Descriptor->Name, Entity.Pack64()), std::move(Fields));
            }
        }
    }
    return Snapshot;
}

// Watches every system of Engine: collects the fields of components no module owns that each engine system changed,
// and who wrote each entity's Transform.
class EngineWriteRecorder final {
public:
    explicit EngineWriteRecorder(runtime::Runtime& InEngine)
        : Engine(InEngine) {
        Engine.GetSystems().SetRunObserver([this](const world::SystemDescription& System, bool Finished) {
            Observe(System, Finished);
        });
    }
    ~EngineWriteRecorder() {
        Engine.GetSystems().SetRunObserver({});
    }
    EngineWriteRecorder(const EngineWriteRecorder&) = delete;
    EngineWriteRecorder& operator=(const EngineWriteRecorder&) = delete;
    EngineWriteRecorder(EngineWriteRecorder&&) = delete;
    EngineWriteRecorder& operator=(EngineWriteRecorder&&) = delete;

    // "<Component>.<Field>" -> the engine systems that changed it.
    std::map<std::string, std::set<std::string>> Written;
    // Entity -> the modules that wrote its Transform while physics did not move it.
    std::map<u64, std::set<std::string>> TransformWriters;
    // Transform writes that broke the physics part of the rule.
    std::set<std::string> PhysicsOwnerProblems;

    [[nodiscard]] std::string DescribeEntity(u64 Packed) const {
        const world::World& WorldRef = Engine.GetWorld();
        const world::EntityId Entity = world::EntityId::Unpack64(Packed);
        const auto* Name = WorldRef.IsAlive(Entity) ? WorldRef.TryGet<world::NameComponent>(Entity) : nullptr;
        return Name != nullptr ? "'" + Name->Name + "'" : "entity " + std::to_string(Packed);
    }

private:
    void Observe(const world::SystemDescription& System, bool Finished) {
        const world::World& WorldRef = Engine.GetWorld();
        if (!Finished) {
            Before = TakeSnapshot(WorldRef);
            MovedBefore = EntitiesMovedByPhysics(WorldRef);
            return;
        }
        const WorldSnapshot After = TakeSnapshot(WorldRef);
        const std::set<u64> MovedAfter = EntitiesMovedByPhysics(WorldRef);
        const bool EngineSystem = IsEngineSystem(System.Name);
        for (const auto& [Key, Fields] : After) {
            const auto Previous = Before.find(Key);
            if (Previous == Before.end() || Fields == Previous->second) {
                continue;
            }
            if (Key.first == TransformName) {
                ObserveTransformWrite(
                    System.Name,
                    Key.second,
                    MovedBefore.contains(Key.second) || MovedAfter.contains(Key.second)
                );
            }
            if (!EngineSystem) {
                continue;
            }
            const world::IComponentPool* Pool = WorldRef.FindPoolByName(Key.first);
            for (const core::FieldDescriptor& Field : Pool->GetTypeDescriptor().Fields) {
                if (Fields.value(Field.JsonKey, nlohmann::json{}) !=
                    Previous->second.value(Field.JsonKey, nlohmann::json{})) {
                    Written[Key.first + "." + Field.CppName].insert(System.Name);
                }
            }
        }
    }

    void ObserveTransformWrite(const std::string& SystemName, u64 Entity, bool MovedByPhysics) {
        const std::string Module = ModuleOf(SystemName);
        if (MovedByPhysics && Module != "physics") {
            PhysicsOwnerProblems.insert(
                SystemName + " wrote the Transform of " + DescribeEntity(Entity) +
                ", which physics moves (send physics::TeleportRequest)"
            );
        } else if (!MovedByPhysics && Module == "physics") {
            PhysicsOwnerProblems.insert(
                SystemName + " wrote the Transform of " + DescribeEntity(Entity) + ", which physics does not move"
            );
        } else if (!MovedByPhysics) {
            TransformWriters[Entity].insert(Module);
        }
    }

    runtime::Runtime& Engine;
    WorldSnapshot Before;
    std::set<u64> MovedBefore;
};

void RequireOnlyAllowedEngineWrites(const EngineWriteRecorder& Recorder) {
    std::ostringstream Unlisted;
    for (const auto& [Field, Systems] : Recorder.Written) {
        if (IsAllowed(Field)) {
            continue;
        }
        Unlisted << Field << " (written by";
        for (const std::string& System : Systems) {
            Unlisted << ' ' << System;
        }
        Unlisted << ")\n";
    }
    INFO(
        "Engine systems wrote these fields of components no module owns. Move them into the module's "
        "<Name>RuntimeComponent (AGENTS.md rule `write-owner`), or list a field in AllowedEngineWrites with the "
        "reason:\n"
        << Unlisted.str()
    );
    CHECK(Unlisted.str().empty());
}

void RequireOneTransformOwnerPerEntity(const EngineWriteRecorder& Recorder) {
    std::ostringstream Problems;
    for (const std::string& Problem : Recorder.PhysicsOwnerProblems) {
        Problems << Problem << '\n';
    }
    for (const auto& [Entity, Modules] : Recorder.TransformWriters) {
        if (Modules.size() < 2u) {
            continue;
        }
        Problems << "Transform of " << Recorder.DescribeEntity(Entity) << " written by modules";
        for (const std::string& Module : Modules) {
            Problems << ' ' << Module;
        }
        Problems << '\n';
    }
    INFO(
        "Every entity's Transform has one owner (AGENTS.md rule `write-owner`): physics for what it moves, otherwise "
        "the one module that moves it; others send that owner a request:\n"
        << Problems.str()
    );
    CHECK(Problems.str().empty());
}

}  // namespace

TEST_CASE("Engine systems write only their own runtime components (third-person sample)", "[runtime][write-owner]") {
    test::ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Initialized);
    const EngineWriteRecorder Recorder(Session.Engine);

    for (i32 Tick = 0; Tick < 150; ++Tick) {
        platform::InputFrame Frame{};
        Frame.MoveAxis = core::Vec2{0.3f, 1.0f};
        Frame.LookDelta = (Tick % 3 == 0) ? core::Vec2{2.0f, 0.5f} : core::Vec2{0.0f, 0.0f};
        Frame.SetKeyDown(platform::KeyCode::LeftShift, Tick >= 30 && Tick < 60);
        Frame.SetKeyDown(platform::KeyCode::Space, Tick == 70);
        Frame.SetKeyDown(platform::KeyCode::LeftControl, Tick >= 100 && Tick < 130);
        Session.Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Session.Engine.StepFrame());
    }
    RequireOnlyAllowedEngineWrites(Recorder);
    RequireOneTransformOwnerPerEntity(Recorder);
}

TEST_CASE("Engine systems write only their own runtime components (showcase)", "[runtime][write-owner]") {
    runtime::Runtime Engine;
    runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-write-owner-audit", PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json");
    Config.WorkerThreads = 2;
    REQUIRE(Engine.Initialize(Config));
    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Heroine = WorldRef.FindEntityByName("VrmHeroine");
    REQUIRE(Heroine.IsValid());
    const EngineWriteRecorder Recorder(Engine);

    for (i32 Tick = 0; Tick < 150; ++Tick) {
        // Game-side writes between ticks (not watched): knock the heroine over once.
        if (Tick == 40) {
            WorldRef.SendRequest(
                physics::RagdollActivateRequest{
                    .Target = WorldRef.MakeRef(Heroine),
                    .ImpulseNs = core::Vec3{0.0f, 200.0f, 400.0f}
                }
            );
        }
        platform::InputFrame Frame{};
        Frame.MoveAxis = core::Vec2{0.0f, 1.0f};
        Frame.LookDelta = core::Vec2{1.0f, 0.0f};
        Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Engine.StepFrame());
    }
    RequireOnlyAllowedEngineWrites(Recorder);
    RequireOneTransformOwnerPerEntity(Recorder);
    Engine.Shutdown();
}
