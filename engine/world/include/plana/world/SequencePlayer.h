#pragma once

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

    core::SequencePath Sequence;  // what the values below are about
    bool Playing = false;
    bool Started = false;
    bool AtEnd = false;
    f32 TimeSec = 0.0f;
    f32 DurationSec = 0.0f;
    f64 ExactTimeSec = 0.0;  // TimeSec before it is rounded: what each tick adds to
    u32 CutCount = 0;
    u32 SeekCount = 0;
    bool ClipsReady = false;
    bool ClipsLoading = false;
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
