#pragma once

#include <string>
#include <vector>

#include "plana/core/EngineRates.h"
#include "plana/core/Types.h"

namespace plana::runtime {

// What a game's plana_project.json fixes for the whole run, read once at startup and never changed while it runs.
// cmake/PlanaGameProject.cmake reads every item (each one required, so no game runs on a value it never chose), the
// generated main() passes them to cli::RunMain or launch::RunGame, and they reach the runtime as
// RuntimeConfig::Project. The defaults here are the engine's own, for plana.exe without a game and for engine tests.
// A new project-wide item is one more field here, one more key in the descriptor and its line in the generated
// main().
struct GameProjectConfig {
    // Scene opened when no --scene is given (game:// or engine://); empty opens an empty world.
    std::string DefaultScene;
    // Fixed simulation ticks per second (--tick-rate overrides it in development builds). Replays and saves record
    // it and refuse a file made at another rate.
    u32 FixedTickHz = core::DefaultFixedTickHz;
    // Downward acceleration of every physics body (-Y), in m/s^2.
    f32 GravityMps2 = 9.81f;
    // Most rigid bodies the physics world holds (Jolt allocates them up front); body pairs get twice as many.
    u32 MaxPhysicsBodies = 16384;
    // Most contact constraints one physics step solves.
    u32 MaxContacts = 16384;
    // The display size .ui.json lengths are written for (ui::UiScale); other displays scale to fit.
    u32 UiReferenceWidthPixels = 1920;
    u32 UiReferenceHeightPixels = 1080;
    // The languages the game ships string tables for (codes such as "ko", "en"), and the one its texts are written in:
    // every key needs a string in it, other languages fall back to it, and the start language is it when neither the
    // player's choice nor the OS language is in Languages. The defaults are the engine's own
    // (ui::EngineContentLanguage).
    std::vector<std::string> Languages{"ko"};
    std::string DefaultLanguage = "ko";

    [[nodiscard]] f64 GetFixedTimestepSec() const noexcept {
        return 1.0 / static_cast<f64>(FixedTickHz > 0u ? FixedTickHz : core::DefaultFixedTickHz);
    }
};

// Tick rates a project or --tick-rate may choose.
inline constexpr u32 MinFixedTickHz = 10;
inline constexpr u32 MaxFixedTickHz = 240;

}  // namespace plana::runtime
