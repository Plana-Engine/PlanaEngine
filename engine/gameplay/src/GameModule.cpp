#include "plana/gameplay/GameModule.h"

namespace plana::gameplay {

const char* GameStageToString(GameStage Stage) noexcept {
    switch (Stage) {
        case GameStage::Input:
            return "Input";
        case GameStage::PrePhysics:
            return "PrePhysics";
        case GameStage::PostPhysics:
            return "PostPhysics";
        case GameStage::PreAnim:
            return "PreAnim";
        case GameStage::Count:
        default:
            return "Unknown";
    }
}

}  // namespace plana::gameplay
