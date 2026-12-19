// ui.clip: plays each UiClip's keyframes on the UI clock into its UiClipRuntime, which ui.stack draws on top of the
// Node's UiTransform and UiOpacity.

#include <algorithm>
#include <cmath>
#include <span>

#include "UiSystems.h"
#include "UiWriteKey.h"
#include "plana/core/Profiler.h"
#include "plana/world/SystemWorld.h"

namespace plana::ui {

namespace {

using ClipWorld = world::SystemWorld<world::Reads<UiClipComponent, UiTime>, world::Writes<UiClipRuntimeComponent>>;

// The clip time of Elapsed seconds after the start: held at the last key, or wrapped to the clip length with Loop.
f64 ClipTime(const UiClipComponent& Clip, f64 Elapsed) {
    const f64 Length = Clip.Keys.empty() ? 0.0 : static_cast<f64>(Clip.Keys.back().TimeSec);
    if (Clip.Loop && Length > 0.0) {
        return std::fmod(std::max(0.0, Elapsed), Length);
    }
    return Elapsed;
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
        return;
    }
    if (Time <= static_cast<f64>(Keys.front().TimeSec)) {
        Pose(State, Keys.front());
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
        const f32 T = Ease(To.Easing, Progress);
        State.TranslationPixels = glm::mix(From.TranslationPixels, To.TranslationPixels, T);
        State.Scale = glm::mix(From.Scale, To.Scale, T);
        State.Rotation = core::Lerp(From.Rotation, To.Rotation, T);
        State.Opacity = glm::mix(From.Opacity, To.Opacity, T);
        return;
    }
    Pose(State, Keys.back());
}

void ClipSystem(ClipWorld& World) {
    PLANA_PROFILE_SCOPE("ui.clip");
    const f64 Now = World.GetResource<UiTime>().ElapsedSec;
    World.Each<UiClipComponent>([&](world::EntityId Entity, const UiClipComponent& Clip) {
        auto* State = World.TryGet<UiClipRuntimeComponent>(Entity);
        if (State == nullptr) {
            return;
        }
        if (!State->Started) {
            State->Started = true;
            State->StartSec = Now;
        }
        Evaluate(*State, Clip.Keys, ClipTime(Clip, Now - State->StartSec));
    });
}

}  // namespace

core::Result<void> AddClipSystems(UiScheduler& Systems) {
    return Systems.AddSystem(
        world::MakeSystem<UiStage>({.Name = "ui.clip", .Stage = UiStage::PostLayout}, &ClipSystem, UiWrite)
    );
}

}  // namespace plana::ui
