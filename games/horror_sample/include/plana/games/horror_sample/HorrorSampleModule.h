#pragma once

#include <string_view>

#include "plana/core/Json.h"
#include "plana/gameplay/GameModule.h"

namespace plana::games::horror_sample {

class HorrorSampleModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "horror_sample";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override;
    [[nodiscard]] core::Result<void> OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override;
};

}  // namespace plana::games::horror_sample
