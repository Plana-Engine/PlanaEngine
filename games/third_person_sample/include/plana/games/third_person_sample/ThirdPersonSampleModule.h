#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/gameplay/GameModule.h"

namespace plana::games::third_person_sample {

// A box-shaped goal area of the obstacle course. The course is finished when the player character's feet enter the
// axis-aligned box centered on the entity's Transform position.
struct CourseGoalComponent {
    bool Enabled = true;
    core::Vec3 HalfExtentsM{1.0f, 1.0f, 1.0f};

    // Live telemetry: set once by the goal check and kept until the scene reloads.
    bool Reached = false;
    u64 ReachedSimTick = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Third-person sample: a player character walks, runs and jumps around an obstacle course behind a spring-arm camera.
// Movement, camera and animation are engine features (CharacterController, ThirdPersonCamera, Animator); this module
// only adds the course goal rule and reports the player's state to agents and tests.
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
    // Player position and movement state, and each course goal (reached or not, and on which tick).
    [[nodiscard]] nlohmann::json Inspect(const gameplay::GameModuleContext& Context) const override;
};

}  // namespace plana::games::third_person_sample
