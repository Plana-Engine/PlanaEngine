#pragma once

#include <array>
#include <string_view>

namespace plana::core {

// The only place where engine C++ names cooked engine assets (plana_cooker --check-engine fails the build otherwise).
// Those that a running game loads go into EngineCodeAssets, so that every game package holds them: no file of the game
// names them.
inline constexpr std::string_view InputPromptImageFolder = "engine://ui/input_prompts/";
inline constexpr std::string_view DefaultParticleTexture = "engine://particles/textures/soft_circle";
inline constexpr std::string_view DefaultNoiseTexture = "engine://particles/textures/noise_perlin";

// A name that ends in '/' stands for every asset under it.
inline constexpr std::array<std::string_view, 3> EngineCodeAssets{
    InputPromptImageFolder,
    DefaultParticleTexture,
    DefaultNoiseTexture,
};

// Drawn only for the Editor's and the AI tools' views, so not packaged.
inline constexpr std::string_view EditorCameraModel = "engine://models/editor_camera";
inline constexpr std::string_view EditorCameraMesh = "engine://models/editor_camera/mesh_0";

}  // namespace plana::core
