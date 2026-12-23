#pragma once

#include <string_view>

#include "plana/gameplay/GameModule.h"

namespace plana::games::showcase {

class ShowcaseModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "showcase";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override;
    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override;
};

}  // namespace plana::games::showcase
