#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationRuntimeComponent.h"
#include "plana/anim/AnimationSystem.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Log.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

[[nodiscard]] plana::runtime::RuntimeConfig MakeShowcaseConfig() {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-sim-step-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.DemoScene = plana::render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    // Rigid bodies, character controllers, animation and SpringBone all in one scene.
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/m5_humanoid_showcase.scene.json";
    Config.FixedTimestepSec = 1.0 / 60.0;
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    return Config;
}

// Exact simulation fingerprint: every Transform plus every evaluated pose, in EntityId order. Each value carries
// a label (entity name + field) so a mismatch names what moved.
struct SimFingerprint {
    std::vector<plana::f64> Values;
    std::vector<std::string> Labels;

    void Add(const std::string& Label, plana::f64 Value) {
        Values.push_back(Value);
        Labels.push_back(Label);
    }
};

[[nodiscard]] std::string EntityLabel(plana::world::World& TargetWorld, plana::world::EntityId Entity) {
    const plana::world::NameComponent* Name = TargetWorld.TryGet<plana::world::NameComponent>(Entity);
    return (Name != nullptr && !Name->Name.empty()) ? Name->Name : std::to_string(Entity.Index);
}

// Humanoid bone or SpringBone joint name for a skeleton joint index, else the index.
[[nodiscard]] std::string JointLabel(const plana::asset::HumanoidAvatarData* Avatar, plana::usize Joint) {
    if (Avatar != nullptr) {
        const plana::asset::HumanoidBoneId Bone = Avatar->FindBoneByJointIndex(static_cast<plana::u32>(Joint));
        if (Bone != plana::asset::HumanoidBoneId::Invalid) {
            return plana::asset::HumanoidBoneIdToPascalName(Bone);
        }
        for (const plana::asset::SpringBoneSpringDescription& Spring : Avatar->SpringBones.Springs) {
            for (const plana::asset::SpringBoneJointDescription& SpringJoint : Spring.Joints) {
                if (std::cmp_equal(SpringJoint.JointIndex, Joint)) {
                    return "spring:" + SpringJoint.JointName;
                }
            }
        }
    }
    return std::to_string(Joint);
}

[[nodiscard]] SimFingerprint Capture(plana::runtime::Runtime& Engine) {
    plana::world::World& TargetWorld = Engine.GetWorld();
    SimFingerprint Out;
    TargetWorld.EachDeterministic<plana::world::TransformComponent>(
        [&](plana::world::EntityId Entity, const plana::world::TransformComponent& Transform) {
            const std::string Prefix = EntityLabel(TargetWorld, Entity) + ".Transform.";
            Out.Add(Prefix + "Position.X", Transform.Position.X);
            Out.Add(Prefix + "Position.Y", Transform.Position.Y);
            Out.Add(Prefix + "Position.Z", Transform.Position.Z);
            Out.Add(Prefix + "Rotation.W", Transform.Rotation.w);
            Out.Add(Prefix + "Rotation.X", Transform.Rotation.x);
            Out.Add(Prefix + "Rotation.Y", Transform.Rotation.y);
            Out.Add(Prefix + "Rotation.Z", Transform.Rotation.z);
        }
    );
    TargetWorld.EachDeterministic<plana::anim::AnimationRuntimeComponent>(
        [&](plana::world::EntityId Entity, const plana::anim::AnimationRuntimeComponent& AnimationState) {
            const plana::asset::HumanoidAvatarData* Avatar = Engine.GetAnimation().FindEntityAvatar(Entity);
            const std::string Prefix = EntityLabel(TargetWorld, Entity) + ".AnimationRuntime.";
            for (plana::usize Joint = 0; Joint < AnimationState.LocalPoses.size(); ++Joint) {
                const plana::core::Quat& Rotation = AnimationState.LocalPoses[Joint].Rotation;
                const std::string Label = Prefix + "LocalPoses[" + JointLabel(Avatar, Joint) + "].Rotation.";
                Out.Add(Label + "W", Rotation.w);
                Out.Add(Label + "X", Rotation.x);
                Out.Add(Label + "Y", Rotation.y);
                Out.Add(Label + "Z", Rotation.z);
            }
            for (plana::usize Joint = 0; Joint < AnimationState.ModelSpaceMatrices.size(); ++Joint) {
                const plana::core::Mat4& Matrix = AnimationState.ModelSpaceMatrices[Joint];
                const std::string Label = Prefix + "ModelSpaceMatrices[" + JointLabel(Avatar, Joint) + "][";
                for (plana::i32 Column = 0; Column < 4; ++Column) {
                    for (plana::i32 Row = 0; Row < 4; ++Row) {
                        Out.Add(
                            Label + std::to_string(Column) + "][" + std::to_string(Row) + "]",
                            static_cast<plana::f64>(Matrix[Column][Row])
                        );
                    }
                }
            }
        }
    );
    return Out;
}

// Empty when equal; otherwise the first few differing values with their labels.
[[nodiscard]] std::string DescribeDiff(const SimFingerprint& Expected, const SimFingerprint& Actual) {
    if (Expected.Labels != Actual.Labels) {
        return "Entity/field layout differs (" + std::to_string(Expected.Labels.size()) + " vs " +
            std::to_string(Actual.Labels.size()) + " values)";
    }
    std::ostringstream Report;
    plana::usize Shown = 0;
    plana::usize Total = 0;
    std::string LastGroup;
    for (plana::usize Index = 0; Index < Expected.Values.size(); ++Index) {
        if (Expected.Values[Index] == Actual.Values[Index]) {
            continue;
        }
        ++Total;
        // One line per differing joint/field group (label up to its last component), so every moved joint shows.
        const std::string& Label = Expected.Labels[Index];
        std::string Group = Label.substr(0, Label.find_last_of(".["));
        if (Shown < 24 && Group != LastGroup) {
            Report << Label << ": " << Expected.Values[Index] << " -> " << Actual.Values[Index] << "\n";
            ++Shown;
            LastGroup = std::move(Group);
        }
    }
    if (Total == 0) {
        return {};
    }
    Report << Total << " differing values";
    return Report.str();
}

constexpr plana::u64 WarmupFrames = 4;
constexpr plana::u32 SteppedTicks = 60;

}  // namespace

TEST_CASE("RequestSimulationStep only queues ticks while paused", "[runtime][sim_step]") {
    using namespace plana;
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeShowcaseConfig()));
    REQUIRE(Engine.StepFrames(WarmupFrames) == WarmupFrames);

    Engine.RequestSimulationStep(1);
    CHECK(Engine.GetPendingSimulationSteps() == 0u);

    Engine.SetSimulationPaused(true);
    Engine.RequestSimulationStep(2);
    Engine.RequestSimulationStep(1);
    CHECK(Engine.GetPendingSimulationSteps() == 3u);
    REQUIRE(Engine.StepFrame());
    CHECK(Engine.GetPendingSimulationSteps() == 2u);

    Engine.SetSimulationPaused(false);
    CHECK(Engine.GetPendingSimulationSteps() == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("Paused single steps reproduce continuous play exactly", "[runtime][sim_step][determinism]") {
    using namespace plana;
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    SimFingerprint Continuous;
    {
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(MakeShowcaseConfig()));
        REQUIRE(Engine.StepFrames(WarmupFrames + SteppedTicks) == WarmupFrames + SteppedTicks);
        Continuous = Capture(Engine);
        Engine.Shutdown();
    }
    REQUIRE(!Continuous.Values.empty());

    SECTION("one requested step per frame") {
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(MakeShowcaseConfig()));
        REQUIRE(Engine.StepFrames(WarmupFrames) == WarmupFrames);
        Engine.SetSimulationPaused(true);
        for (u32 Tick = 0; Tick < SteppedTicks; ++Tick) {
            Engine.RequestSimulationStep(1);
            REQUIRE(Engine.StepFrame());
        }
        CHECK(Engine.GetPendingSimulationSteps() == 0u);
        CHECK(DescribeDiff(Continuous, Capture(Engine)) == "");
        Engine.Shutdown();
    }

    SECTION("paused frames between steps change nothing") {
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(MakeShowcaseConfig()));
        REQUIRE(Engine.StepFrames(WarmupFrames) == WarmupFrames);
        Engine.SetSimulationPaused(true);
        for (u32 Tick = 0; Tick < SteppedTicks; ++Tick) {
            Engine.RequestSimulationStep(1);
            REQUIRE(Engine.StepFrame());
            const SimFingerprint AfterStep = Capture(Engine);
            REQUIRE(Engine.StepFrames(2) == 2u);
            INFO("Paused frames after stepped tick " << Tick);
            REQUIRE(DescribeDiff(AfterStep, Capture(Engine)) == "");
        }
        CHECK(DescribeDiff(Continuous, Capture(Engine)) == "");
        Engine.Shutdown();
    }

    // AnimationSystem::ResetCaches() promises that everything the next evaluation reads back lives in
    // components. If a cache ever carried state, a run whose caches are dropped (hot reload, Fast Restart)
    // would drift from an uninterrupted one; this keeps the promise checked instead of written down only.
    SECTION("dropping animation caches mid-run changes nothing") {
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(MakeShowcaseConfig()));
        REQUIRE(Engine.StepFrames(WarmupFrames) == WarmupFrames);
        for (u32 Tick = 0; Tick < SteppedTicks; ++Tick) {
            Engine.GetAnimation().ResetCaches();
            REQUIRE(Engine.StepFrame());
        }
        CHECK(DescribeDiff(Continuous, Capture(Engine)) == "");
        Engine.Shutdown();
    }

    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("Agent sim.step advances ticks while the simulation is paused", "[runtime][sim_step][agent]") {
    using namespace plana;
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    SimFingerprint Continuous;
    {
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(MakeShowcaseConfig()));
        REQUIRE(Engine.StepFrames(WarmupFrames + SteppedTicks) == WarmupFrames + SteppedTicks);
        Continuous = Capture(Engine);
        Engine.Shutdown();
    }

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeShowcaseConfig()));
    REQUIRE(Engine.StepFrames(WarmupFrames) == WarmupFrames);
    Engine.SetSimulationPaused(true);
    agent::AgentDispatcher Dispatcher(Engine);

    nlohmann::json Result;
    int ErrorCode = 0;
    std::string Error;
    REQUIRE(Dispatcher.InvokeMethod("sim.step", nlohmann::json{{"frames", SteppedTicks}}, Result, ErrorCode, Error));
    CHECK(Error.empty());
    CHECK(Result["simulation_paused"] == true);
    CHECK(Result["paused_ticks_stepped"] == SteppedTicks);
    CHECK(Result["frames_executed"] == SteppedTicks);
    CHECK(Engine.IsSimulationPaused());
    CHECK(Engine.GetPendingSimulationSteps() == 0u);
    CHECK(DescribeDiff(Continuous, Capture(Engine)) == "");

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
