#include "plana/gameplay/GameModule.h"

#include <utility>

#include "plana/world/World.h"

namespace plana::gameplay {

world::SystemFunction MakeGameSystemRun(GameSystemFunction Body) {
    return [Body = std::move(Body)](world::SystemContext& Ctx) {
        if (Ctx.TargetWorld == nullptr) {
            return;
        }
        auto* const Context = Ctx.TargetWorld->TryGetResource<GameModuleContext>();
        const auto* const Step = Ctx.TargetWorld->TryGetResource<GameStepInfo>();
        if (Context == nullptr || Step == nullptr || Context->ActiveWorld == nullptr || Context->Physics == nullptr) {
            return;
        }
        Body(*Context, *Step);
    };
}

}  // namespace plana::gameplay
