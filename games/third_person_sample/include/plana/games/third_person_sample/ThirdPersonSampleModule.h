#pragma once

#include <string_view>

#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/gameplay/GameModule.h"

namespace plana::games::third_person_sample {

struct FallRespawnComponent {
    f64 MinHeightM = -20.0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FallRespawnPendingComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

class ThirdPersonSampleModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "third_person_sample";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override;
    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override;
};

}  // namespace plana::games::third_person_sample
