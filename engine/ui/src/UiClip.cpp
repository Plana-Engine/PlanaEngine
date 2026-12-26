#include <algorithm>
#include <cmath>
#include <optional>
#include <span>

#include "UiSystems.h"
#include "UiWriteKey.h"
#include "plana/core/Profiler.h"
#include "plana/world/SystemWorld.h"

namespace plana::ui {

namespace {

using ClipWorld = world::SystemWorld<world::Reads<UiClipComponent, UiTime>, world::Writes<UiClipRuntimeComponent>>;

f64 ClipTime(const UiClipComponent& Clip, const UiClipRuntimeComponent& State, f64 NowSec) {
    const f64 Length = Clip.Keys.empty() ? 0.0 : static_cast<f64>(Clip.Keys.back().TimeSec);
    if (!State.Played) {
        return Length;
    }
    const f64 Elapsed = NowSec - State.StartSec;
    if (Clip.Loop && Length > 0.0) {
        return std::fmod(std::max(0.0, Elapsed), Length);
    }
    return Elapsed;
}

using ClipColor = std::optional<core::Vec4> UiClipKey::*;

std::optional<core::Vec4> KeyColor(std::span<const UiClipKey> Keys, usize Index, ClipColor Color) {
    if (Index >= Keys.size()) {
        return std::nullopt;
    }
    for (usize Before = Index + 1; Before-- > 0;) {
        if ((Keys[Before].*Color).has_value()) {
            return Keys[Before].*Color;
        }
    }
    for (usize After = Index + 1; After < Keys.size(); ++After) {
        if ((Keys[After].*Color).has_value()) {
            return Keys[After].*Color;
        }
    }
    return std::nullopt;
}

void PoseColors(UiClipRuntimeComponent& State, std::span<const UiClipKey> Keys, usize From, usize To, f32 T) {
    const auto Blend = [&](ClipColor Color) -> std::optional<core::Vec4> {
        const std::optional<core::Vec4> Start = KeyColor(Keys, From, Color);
        const std::optional<core::Vec4> End = KeyColor(Keys, To, Color);
        if (!Start.has_value() || !End.has_value()) {
            return std::nullopt;
        }
        return glm::mix(*Start, *End, T);
    };
    State.FillColor = Blend(&UiClipKey::FillColor);
    State.BorderColor = Blend(&UiClipKey::BorderColor);
    State.TextColor = Blend(&UiClipKey::TextColor);
}

void Pose(UiClipRuntimeComponent& State, const UiClipKey& Key) {
    State.TranslationPixels = Key.TranslationPixels;
    State.Scale = Key.Scale;
    State.Rotation = Key.Rotation;
    State.Opacity = Key.Opacity;
}

void Evaluate(UiClipRuntimeComponent& State, std::span<const UiClipKey> Keys, f64 Time) {
    if (Keys.empty()) {
        Pose(State, UiClipKey{});
        PoseColors(State, Keys, 0, 0, 0.0f);
        return;
    }
    if (Time <= static_cast<f64>(Keys.front().TimeSec)) {
        Pose(State, Keys.front());
        PoseColors(State, Keys, 0, 0, 0.0f);
        return;
    }
    for (usize Index = 1; Index < Keys.size(); ++Index) {
        const UiClipKey& From = Keys[Index - 1];
        const UiClipKey& To = Keys[Index];
        if (Time >= static_cast<f64>(To.TimeSec)) {
            continue;
        }
        const f64 Span = static_cast<f64>(To.TimeSec) - static_cast<f64>(From.TimeSec);
        const f32 Progress = Span > 0.0
            ? std::clamp(static_cast<f32>((Time - static_cast<f64>(From.TimeSec)) / Span), 0.0f, 1.0f)
            : 1.0f;
        const f32 T = Ease(From.Easing, Progress);
        State.TranslationPixels = glm::mix(From.TranslationPixels, To.TranslationPixels, T);
        State.Scale = glm::mix(From.Scale, To.Scale, T);
        State.Rotation = core::Lerp(From.Rotation, To.Rotation, T);
        State.Opacity = glm::mix(From.Opacity, To.Opacity, T);
        PoseColors(State, Keys, Index - 1, Index, T);
        return;
    }
    Pose(State, Keys.back());
    PoseColors(State, Keys, Keys.size() - 1, Keys.size() - 1, 0.0f);
}

void ClipSystem(ClipWorld& World) {
    PLANA_PROFILE_SCOPE("ui.clip");
    const f64 Now = World.GetResource<UiTime>().ElapsedSec;
    World.Each<UiClipComponent>([&](world::EntityId Entity, const UiClipComponent& Clip) {
        auto* State = World.TryGet<UiClipRuntimeComponent>(Entity);
        if (State == nullptr) {
            return;
        }
        if (!State->Started || State->PlayCount != Clip.PlayCount) {
            State->Played = State->Started || Clip.Autoplay;
            State->Started = true;
            State->PlayCount = Clip.PlayCount;
            State->StartSec = Now;
        }
        Evaluate(*State, Clip.Keys, ClipTime(Clip, *State, Now));
    });
}

}  // namespace

core::Result<void> AddClipSystems(UiScheduler& Systems) {
    return Systems.AddSystem(
        world::MakeSystem<UiStage>({.Name = "ui.clip", .Stage = UiStage::PostLayout}, &ClipSystem, UiWrite)
    );
}

}  // namespace plana::ui
