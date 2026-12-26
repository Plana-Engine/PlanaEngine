#pragma once

#include <array>
#include <string_view>

namespace plana::core {

// The only place where engine C++ names cooked engine assets (plana_cooker --check-engine fails the build otherwise).
// Every game package holds EngineCodeAssets, because no file of the game names them.
inline constexpr std::string_view InputPromptImageFolder = "engine://ui/input_prompts/";
inline constexpr std::string_view DefaultParticleTexture = "engine://particles/textures/soft_circle.png";
inline constexpr std::string_view DefaultNoiseTexture = "engine://particles/textures/noise_perlin.png";
inline constexpr std::string_view CloudTowersTexture = "engine://skies/cloud_towers.png";

// A name that ends in '/' stands for every asset under it.
inline constexpr std::array<std::string_view, 4> EngineCodeAssets{
    InputPromptImageFolder,
    DefaultParticleTexture,
    DefaultNoiseTexture,
    CloudTowersTexture,
};

}  // namespace plana::core
