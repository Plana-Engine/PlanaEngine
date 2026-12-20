#pragma once

// The `.sequence.json` file a world::SequencePlayerComponent plays (plana/world/SequencePlayer.h):
//   {"schema_version": 1, "lock_player_input": true, "hold_at_end": false, "tracks": [
//     {"name": "Camera", "type": "Camera", "keys": [
//       {"time_sec": 0.0, "position": [0, 1.6, 4], "rotation": [-5, 0, 0], "fov_y_deg": 50},
//       {"time_sec": 2.0, "position": [0, 1.6, 2], "rotation": [-5, 0, 0]},
//       {"time_sec": 2.0, "position": [3, 1.6, 0], "rotation": [0, 90, 0]}]},
//     {"name": "Monster", "type": "Animation", "clip": "game://animations/monster_roar"},
//     {"type": "Audio", "sound": "game://audio/sting.wav", "offset_sec": 0.0}]}
// Track types, and what each moves on the entity its name is linked to (SequencePlayerComponent::Bindings):
//   Camera     the view while the sequence runs; moved by `keys` (position, rotation, fov_y_deg) or by `clip`, a cooked
//              camera clip (MMD camera motion: its CameraOrbit channel). At most one per sequence. Positions and
//              rotations are relative to the player entity (its world position and rotation), so the same shot plays
//              wherever the player stands.
//   Animation  a character's pose from `clip`, over its own animation for as long as the sequence runs.
//   Light      a directional light's color / rotation from `clip`'s DirectionalLight.color / Transform.rotation
//   channels. Audio      `sound` (music, a sting) started `offset_sec` into the file; needs no entity.
// A moving character or prop is the game's (its physics owns its Transform): start its walk on SequenceFinishedMessage
// or from game code that watches SequencePlayerRuntimeComponent::TimeSec. Keys are in time order; between two keys the
// position and field of view blend linearly and the rotation along the shorter arc. Two keys at the same time are a
// cut: the picture jumps there and the camera marks the cut. The sequence lasts until its last key, clip or sound ends.
// `hold_at_end` keeps the last moment applied after the end (a performance's final pose); without it the entities go
// back to their own state when the sequence finishes.

#include <optional>
#include <string_view>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/platform/JsonFileLibrary.h"

namespace plana::runtime {

inline constexpr i32 SequenceSchemaVersion = 1;

enum class SequenceTrackType : u8 {
    Camera,
    Animation,
    Light,
    Audio,
};

struct SequenceKey {
    f32 TimeSec = 0.0f;
    core::Vec3 Position{0.0f};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    std::optional<f32> FovYDeg;
};

struct SequenceTrack {
    core::StringId Name;
    SequenceTrackType Type = SequenceTrackType::Animation;
    core::AnimationClipPath Clip;
    std::vector<SequenceKey> Keys;
    core::SoundPath Sound;
    f32 OffsetSec = 0.0f;
};

struct SequenceDescription {
    bool LockPlayerInput = false;
    bool HoldAtEnd = false;
    std::vector<SequenceTrack> Tracks;
};

struct SequenceFormat {
    using Document = SequenceDescription;
    static constexpr std::string_view Name = "Sequence";
    [[nodiscard]] static core::Result<Document> Parse(const core::Json& Root, std::string_view Path);
    static void Inspect(const Document& Sequence, core::Json& Out);
};

using SequenceLibrary = platform::JsonFileLibrary<SequenceFormat>;

struct SampledKey {
    core::Vec3 Position{0.0f};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    std::optional<f32> FovYDeg;
};

// The keys' pose at TimeSec (before the first key: the first; after the last: the last; at a cut: the later key).
[[nodiscard]] SampledKey SampleSequenceKeys(const std::vector<SequenceKey>& Keys, f32 TimeSec);

// Cuts (two keys at one time) in (FromSec, ToSec].
[[nodiscard]] u32 CountSequenceKeyCutsCrossed(const std::vector<SequenceKey>& Keys, f32 FromSec, f32 ToSec);

}  // namespace plana::runtime
