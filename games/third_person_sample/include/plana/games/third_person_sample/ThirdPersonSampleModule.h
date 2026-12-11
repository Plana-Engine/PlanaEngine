#pragma once

#include <string>
#include <string_view>

#include "plana/core/Json.h"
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

// A player's character that falls below MinHeightM (off the course) starts again at a PlayerStart.
struct FallRespawnComponent {
    f64 MinHeightM = -20.0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// On a Player whose character fell and was despawned: third_person_sample.fall_respawn gives it a new character in a
// later stage of the same tick and removes this. Fallen is the despawned character, so the camera that followed it
// follows the new one.
struct FallRespawnPendingComponent {
    world::EntityRef Fallen{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Third-person sample: a player character walks, runs and jumps around an obstacle course behind a spring-arm camera.
// Movement, camera and animation are engine features (CharacterController, ThirdPersonCamera, Animator); this module
// spawns each joining player's PlayerMannequin at a PlayerStart (again after a fall), adds the course goal rule (goal
// trigger volumes and per-runner results) and reports runner state to agents.
class ThirdPersonSampleModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "third_person_sample";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override;
    [[nodiscard]] core::Result<void> OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override;
    // Each runner: position, movement state and course result (finished, on which tick, at which goal).
    [[nodiscard]] core::Json Inspect(const world::World& WorldRef) const override;
};

}  // namespace plana::games::third_person_sample
