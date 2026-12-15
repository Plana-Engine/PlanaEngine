#pragma once

// Sequences: cutscenes and staged performances. A `.sequence.json` file (runtime::SequenceFormat) holds named tracks:
// a camera shot, a character's clip, the sun, music. A SequencePlayerComponent on a scene entity names the file and
// links each track name to a scene entity (Bindings). The `runtime.sequences` system (Input stage, before anim) plays
// it against the audio clock: the time comes from world::AudioClock frames since playback started, never from adding
// up tick durations, so music and pictures stay together.
//
// Playback is driven by one request: SequencePlayRequest moves a player to a time and plays from there (Paused: holds
// there); without a time it pauses or resumes where the player is. A player with PlayOnStart starts by itself. When a
// playing sequence reaches its end it stops there and sends SequenceFinishedMessage once. While a sequence runs
// (started and not finished):
//   - a Camera track's camera is the view: the system sets its CameraComponent::IsActive and puts the value back at the
//     end, so give a cutscene camera IsActive false and a higher Order than the game's camera;
//   - a sequence with lock_player_input clears every player's input (gameplay::PlayerInputs) each tick.

#include <optional>
#include <string_view>
#include <type_traits>
#include <unordered_map>

#include "plana/core/AssetPath.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/world/EntityRef.h"

namespace plana::runtime {
struct RuntimeWriteKey;
}  // namespace plana::runtime

namespace plana::world {

using SequenceBindings = std::unordered_map<core::StringId, EntityRef, core::StringIdHasher>;

struct SequencePlayerComponent {
    core::SequencePath Sequence;
    SequenceBindings Bindings;
    bool PlayOnStart = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SequencePlayerRuntimeComponent {
    using WriteKey = runtime::RuntimeWriteKey;
    using RuntimeOf = SequencePlayerComponent;

    bool Playing = false;
    bool Started = false;
    bool AtEnd = false;
    f32 TimeSec = 0.0f;
    f32 DurationSec = 0.0f;
    f64 AnchorTimeSec = 0.0;
    u64 AnchorClockFrames = 0;
    bool Anchored = false;
    u32 CutCount = 0;
    u32 SeekCount = 0;
    bool ClipsReady = false;
    bool AudioReady = false;

    [[nodiscard]] bool IsRunning() const noexcept {
        return Started && !AtEnd;
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SequencePlayRequest {
    EntityRef Target{};
    std::optional<f32> TimeSec;
    bool Paused = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SequenceFinishedMessage {
    using IsMessage = std::true_type;

    EntityRef Player{};
    core::SequencePath Sequence;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::world
