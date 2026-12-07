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
#include "plana/physics/VehicleComponents.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ComponentPool.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/World.h"

// AGENTS.md rule `write-owner`: what an engine system computes lives in a <Name>RuntimeComponent that only its module
// can write. This test plays scenes with every engine system watched and fails when one changes a reflected field of
// any other component, unless the field is listed in AllowedEngineWrites with the reason the engine writes it.

namespace {

using namespace plana;

struct AllowedEngineWrite {
    // "<Component>.<Field>" (C++ field names), or "<Component>.*" for every field.
    std::string_view Field;
    std::string_view Reason;
};

constexpr std::array AllowedEngineWrites{
    AllowedEngineWrite{
        .Field = "Transform.*",
        .Reason =
            "Shared placement: physics, the camera rig, the timeline and root motion move entities a game also moves"
    },
    AllowedEngineWrite{
        .Field = "GlobalTransform.*",
        .Reason = "Derived from Transform by world.sync_transforms; nobody authors it"
    },
    AllowedEngineWrite{
        .Field = "RigidBody.LinearVelocity",
        .Reason =
            "A body's velocity is one value: physics reads it back, a game sets it (GamePhysics has no velocity call)"
    },
    AllowedEngineWrite{.Field = "RigidBody.AngularVelocityRad", .Reason = "Same as RigidBody.LinearVelocity"},
    AllowedEngineWrite{
        .Field = "CharacterController.MoveInput",
        .Reason =
            "runtime.player_character_input fills the player's inputs from the keyboard and pad, as a game module would"
    },
    AllowedEngineWrite{
        .Field = "CharacterController.SprintHeld",
        .Reason = "Player input, as CharacterController.MoveInput"
    },
    AllowedEngineWrite{
        .Field = "CharacterController.CrouchHeld",
        .Reason = "Player input, as CharacterController.MoveInput"
    },
    AllowedEngineWrite{
        .Field = "CharacterController.JumpHeld",
        .Reason = "Player input, as CharacterController.MoveInput"
    },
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
    AllowedEngineWrite{
        .Field = "CrouchPose.Crouching",
        .Reason = "One flag the humanoid bridge copies from CharacterRuntime for anim (small exception)"
    },
    AllowedEngineWrite{
        .Field = "Expression.BlinkTimerSec",
        .Reason = "One auto-blink timer anim keeps (small exception)"
    },
    AllowedEngineWrite{
        .Field = "DirectionalLight.*",
        .Reason = "Timeline light channels animate the sun, as a game would (the timeline is scene data driving it)"
    },
};

[[nodiscard]] bool IsAllowed(std::string_view Field) {
    const std::string_view Component = Field.substr(0, Field.find('.'));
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

// Every reflected field of every component no module owns, by (component name, entity).
using WorldSnapshot = std::map<std::pair<std::string, u64>, nlohmann::json>;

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

// Watches every engine system of Engine and collects the fields of components it does not own that each changed.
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

private:
    void Observe(const world::SystemDescription& System, bool Finished) {
        if (!IsEngineSystem(System.Name)) {
            return;
        }
        const world::World& WorldRef = Engine.GetWorld();
        if (!Finished) {
            Before = TakeSnapshot(WorldRef);
            return;
        }
        const WorldSnapshot After = TakeSnapshot(WorldRef);
        for (const auto& [Key, Fields] : After) {
            const auto Previous = Before.find(Key);
            if (Previous == Before.end()) {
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

    runtime::Runtime& Engine;
    WorldSnapshot Before;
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
}

TEST_CASE("Engine systems write only their own runtime components (showcase)", "[runtime][write-owner]") {
    runtime::Runtime Engine;
    runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-write-owner-audit", PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json");
    Config.WorkerThreads = 2;
    REQUIRE(Engine.Initialize(Config));
    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Coupe = WorldRef.FindEntityByName("TestCoupe");
    const world::EntityId Heroine = WorldRef.FindEntityByName("VrmHeroine");
    REQUIRE(Coupe.IsValid());
    REQUIRE(Heroine.IsValid());
    const EngineWriteRecorder Recorder(Engine);

    for (i32 Tick = 0; Tick < 150; ++Tick) {
        // Game-side writes between ticks (not watched): drive the car, knock the heroine over once.
        auto* Vehicle = WorldRef.TryGet<physics::VehicleComponent>(Coupe);
        REQUIRE(Vehicle != nullptr);
        Vehicle->ThrottleInput = (Tick >= 20 && Tick < 100) ? 1.0f : 0.0f;
        Vehicle->SteerInput = (Tick >= 60) ? 0.5f : 0.0f;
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
    Engine.Shutdown();
}
