#pragma once

// VMD (MikuMikuDance motion) cooker. Bakes a .vmd onto a model converted by scripts/convert_pmx_to_gltf.py
// and writes an AssetKind::Animation clip:
// - Bone keys -> joint Translation / Rotation channels, matched by the CP932 bone names in the model's extras.mmd
//   (VMD truncates names to 15 bytes; the match follows that rule).
// - Morph keys -> one MorphWeights channel over every mesh target (group morphs expanded through extras.mmd).
// - Camera keys -> a CameraOrbit channel ("camera"); keys one frame apart are cuts (ChunkAnimationCuts).
// - Light keys -> EntityField "DirectionalLight.color" / "Transform.rotation" (the light entity's, [w, x, y, z]).
// - IK keys -> IkEnabled channels on the IK bones.
// Bezier curves are baked at the simulation tick rate (60 Hz), so the runtime's linear sampler reproduces the curve
// exactly at every tick; samples a straight line already explains are dropped. MMD's left-handed frame becomes the
// engine's right-handed one with the converter's rule (Z mirrored, 0.08 m per unit).

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/asset/AssetTypes.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::cooker {

struct VmdCookOptions {
    // Manifest key of the clip ("engine://motions/<vmd stem>" when empty); must name its content root.
    std::string LogicalKey;
    // Cooked key prefix of the target model, resolved like the glTF cooker's --prefix (CookVmdFile:
    // "engine://models/<gltf stem>" when empty; BakeVmdMotion has no file name and uses "model"). Morph channels target
    // "<prefix>/mesh_0", the converter's single mesh.
    std::string ModelPrefix;
    f32 SampleRateHz = 60.0f;
    // Largest error a dropped sample may leave: meters, radians, morph weight.
    f32 TranslationTolerance = 1e-4f;
    f32 RotationTolerance = 1e-4f;
    f32 WeightTolerance = 1e-3f;
    bool ForceRecook = false;
};

struct VmdCookStats {
    u32 BoneChannels = 0;
    u32 MorphTargets = 0;
    u32 CameraKeys = 0;
    u32 LightKeys = 0;
    u32 IkChannels = 0;
    // VMD names (CP932 hex) the model has no bone or morph for.
    std::vector<std::string> UnmatchedBones;
    std::vector<std::string> UnmatchedMorphs;
    u64 BakedSamples = 0;
    u64 KeptSamples = 0;
};

struct VmdBakeResult {
    bool Success = false;
    asset::AnimationAssetData Clip;
    VmdCookStats Stats;
    std::string ErrorMessage;
};

// Bakes VMD bytes onto the model described by ModelGltfJson (the converter's .gltf text). The clip name is the VMD's
// model name field.
[[nodiscard]] VmdBakeResult BakeVmdMotion(
    std::span<const u8> VmdBytes,
    std::string_view ModelGltfJson,
    const VmdCookOptions& Options = {}
);

struct VmdCookSummary {
    bool Success = false;
    std::string LogicalKey;
    std::string CookedRelativePath;
    core::Uuid ContentHash{};
    bool SkippedUpToDate = false;
    f32 DurationSec = 0.0f;
    std::vector<f32> CutTimes;
    VmdCookStats Stats;
    std::string ManifestPath;
    std::string ErrorMessage;
};

[[nodiscard]] bool IsVmdExtension(std::string_view Extension);

// Cooks VmdPhysicalPath against ModelGltfPhysicalPath into OutputCookedPhysicalDirectory/<content hash>.passet and
// merges its manifest entry (kind "Animation").
[[nodiscard]] VmdCookSummary CookVmdFile(
    std::string_view VmdPhysicalPath,
    std::string_view ModelGltfPhysicalPath,
    std::string_view OutputCookedPhysicalDirectory,
    const VmdCookOptions& Options = {}
);

}  // namespace plana::cooker
