#pragma once

#include <string_view>

#include "plana/gameplay/GameModule.h"

namespace plana::games::template_3d {

class Template3dModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "template_3d";
    }

    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override;
};

}  // namespace plana::games::template_3d
