#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>

#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/gameplay/GameModule.h"
#include "plana/world/EntityRef.h"

namespace plana::games::third_person_sample {

// Marks a trigger volume (a Collider with is_trigger) as a goal of the obstacle course. A course runner whose character
// enters the volume has finished the course.
struct CourseGoalComponent {
    bool Enabled = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A character taking part in the course (every player, and any other character that should be timed). Each runner
// keeps its own result, so several players can finish independently.
struct CourseRunnerComponent {
    bool Enabled = true;

    // Live telemetry: set once when the runner first enters a goal and kept until the scene reloads.
    bool Finished = false;
    u64 FinishedSimTick = 0;
    world::EntityRef FinishedGoal{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Kicks up dust under a character (an entity with a CharacterController) when it lands from a fall at
// MinFallSpeedMps or faster. Emitter is the ParticleEmitter entity whose look the dust takes.
struct LandingDustComponent {
    bool Enabled = true;
    world::EntityRef Emitter{};
    f32 MinFallSpeedMps = 3.0f;

    // Carried state (runtime only): the next tick compares against these to notice the landing.
    bool WasGrounded = true;
    f32 FallSpeedMps = 0.0f;
    // Live telemetry.
    u32 Landings = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Third-person sample: a player character walks, runs and jumps around an obstacle course behind a spring-arm camera.
// Movement, camera, animation and particles are engine features (CharacterController, ThirdPersonCamera, Animator,
// ParticleEmitter); this module only adds the course goal rule (goal trigger volumes and per-runner results) and
// landing dust, and reports runner state to agents.
class ThirdPersonSampleModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "ThirdPersonSample";
    }
    [[nodiscard]] std::string_view GetProjectName() const noexcept override {
        return "third_person_sample";
    }

    void OnRegisterComponents(world::World& TargetWorld) override;
    [[nodiscard]] bool OnRegisterSystems(gameplay::GameSystemRegistrar& Systems, std::string& OutError) override;
    // Each runner: position, movement state and course result (finished, on which tick, at which goal).
    [[nodiscard]] nlohmann::json Inspect(const gameplay::GameModuleContext& Context) const override;
};

}  // namespace plana::games::third_person_sample
