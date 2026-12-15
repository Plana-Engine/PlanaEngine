#pragma once

#include <string>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/gameplay/GameModule.h"
#include "plana/world/EntityRef.h"

namespace plana::games::third_person_sample {

struct CourseGoalComponent {
    bool Enabled = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CourseRunnerComponent {
    bool Enabled = true;

    bool Finished = false;
    u64 FinishedSimTick = 0;
    world::EntityRef FinishedGoal{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FallRespawnComponent {
    f64 MinHeightM = -20.0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FallRespawnPendingComponent {
    world::EntityRef Fallen{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

class ThirdPersonSampleModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "third_person_sample";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override;
    [[nodiscard]] core::Result<void> OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override;
};

}  // namespace plana::games::third_person_sample
