#pragma once

#include <string>
#include <vector>

#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"

namespace plana::agent {

// The step that takes unsaved work away, which decides what of it would be lost.
enum class WorkLostBy : u8 {
    // Stop, while the game is in another scene than the one Play began in.
    LeavingOpenScene,
    OpeningAnotherScene,
    Quitting,
};

// Everything no content file has yet, whoever changed it.
struct UnsavedWork {
    std::vector<runtime::UnsavedScene> Scenes;
    std::vector<std::string> ParticleEffects;
    std::vector<std::string> Tunings;
    std::vector<std::string> Materials;

    [[nodiscard]] bool IsEmpty() const noexcept {
        return Scenes.empty() && ParticleEffects.empty() && Tunings.empty() && Materials.empty();
    }
    // In one line, for an agent.
    [[nodiscard]] std::string Describe() const;
};

[[nodiscard]] UnsavedWork FindUnsavedWork(const runtime::Runtime& Source, WorkLostBy Step);

}  // namespace plana::agent
