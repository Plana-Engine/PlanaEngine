//! The only place where engine code names cooked engine assets (`plana_cooker --check-engine` fails the build
//! otherwise). Every game package holds them, because no file of the game names them.

pub const INPUT_PROMPT_IMAGE_FOLDER: &str = "engine://ui/input_prompts/";
pub const DEFAULT_PARTICLE_TEXTURE: &str = "engine://particles/textures/soft_circle.png";
pub const DEFAULT_NOISE_TEXTURE: &str = "engine://particles/textures/noise_perlin.png";
pub const CLOUD_TOWERS_TEXTURE: &str = "engine://skies/cloud_towers.png";

/// A name that ends in '/' stands for every asset under it.
pub const ENGINE_CODE_ASSETS: [&str; 4] = [
    INPUT_PROMPT_IMAGE_FOLDER,
    DEFAULT_PARTICLE_TEXTURE,
    DEFAULT_NOISE_TEXTURE,
    CLOUD_TOWERS_TEXTURE,
];
