#pragma once

#include <optional>
#include <string_view>
#include <vector>

#include "plana/audio/SoundCategory.h"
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
    // Audio tracks only: the volume setting they follow; Music when left out.
    std::optional<audio::SoundCategory> SoundCategory;
    f32 OffsetSec = 0.0f;
    // Only for a preview: what stands in for an entity that the game spawns and binds while it plays.
    core::PrefabPath PreviewPrefab;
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

[[nodiscard]] SampledKey SampleSequenceKeys(const std::vector<SequenceKey>& Keys, f32 TimeSec);

[[nodiscard]] u32 CountSequenceKeyCutsCrossed(const std::vector<SequenceKey>& Keys, f32 FromSec, f32 ToSec);

}  // namespace plana::runtime
