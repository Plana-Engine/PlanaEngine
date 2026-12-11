// ui.transition: eases UiTransform, UiOpacity and style colors toward their new values on the UI clock.

#include <algorithm>

#include "UiSystems.h"
#include "UiWriteKey.h"
#include "plana/core/Profiler.h"
#include "plana/ui/UiStyle.h"
#include "plana/world/SystemWorld.h"

namespace plana::ui {

namespace {

using TransitionWorld = world::SystemWorld<
    world::Reads<
        UiTransitionComponent,
        UiTransformComponent,
        UiOpacityComponent,
        PanelComponent,
        TextComponent,
        UiStyles,
        UiTime>,
    world::Writes<UiTransitionRuntimeComponent>>;

// A missing color eases from or to the other end's color with alpha 0, so it fades instead of turning black.
void MatchMissingColor(core::Vec4& Color, const core::Vec4& Other, bool Has) {
    if (!Has) {
        Color = core::Vec4(core::Vec3(Other), 0.0f);
    }
}

f32 Ease(UiEasing Easing, f32 T) {
    switch (Easing) {
        case UiEasing::Linear:
            return T;
        case UiEasing::EaseIn:
            return T * T;
        case UiEasing::EaseOut:
            return 1.0f - ((1.0f - T) * (1.0f - T));
        case UiEasing::EaseInOut:
            return T < 0.5f ? 2.0f * T * T : 1.0f - (2.0f * (1.0f - T) * (1.0f - T));
    }
    return T;
}

UiTransitionValues Blend(const UiTransitionValues& From, const UiTransitionValues& To, f32 T) {
    return UiTransitionValues{
        .TranslationPixels = glm::mix(From.TranslationPixels, To.TranslationPixels, T),
        .Scale = glm::mix(From.Scale, To.Scale, T),
        .Rotation = core::Lerp(From.Rotation, To.Rotation, T),
        .Opacity = glm::mix(From.Opacity, To.Opacity, T),
        .FillColor = glm::mix(From.FillColor, To.FillColor, T),
        .BorderColor = glm::mix(From.BorderColor, To.BorderColor, T),
        .TextColor = glm::mix(From.TextColor, To.TextColor, T),
    };
}

// What the Node's components and styles ask for now. Has* say which colors its styles give.
struct TargetValues {
    UiTransitionValues Values;
    bool HasFill = false;
    bool HasBorder = false;
    bool HasText = false;
};

TargetValues ReadTarget(TransitionWorld& World, world::EntityId Entity) {
    TargetValues Target;
    if (const auto* Transform = World.TryGet<UiTransformComponent>(Entity); Transform != nullptr) {
        Target.Values.TranslationPixels = Transform->TranslationPixels;
        Target.Values.Scale = Transform->Scale;
        Target.Values.Rotation = Transform->Rotation;
    }
    if (const auto* Opacity = World.TryGet<UiOpacityComponent>(Entity); Opacity != nullptr) {
        Target.Values.Opacity = Opacity->Value;
    }
    const UiStyles& Styles = World.GetResource<UiStyles>();
    if (const auto* Panel = World.TryGet<PanelComponent>(Entity); Panel != nullptr) {
        if (const UiPanelStyle* Style = Styles.FindPanel(Panel->Style); Style != nullptr) {
            Target.HasFill = Style->BackgroundColor.has_value();
            Target.HasBorder = Style->BorderColor.has_value();
            Target.Values.FillColor = Style->BackgroundColor.value_or(core::Vec4{0.0f});
            Target.Values.BorderColor = Style->BorderColor.value_or(core::Vec4{0.0f});
        }
    }
    if (const auto* Text = World.TryGet<TextComponent>(Entity); Text != nullptr) {
        if (const UiTextStyle* Style = Styles.FindText(Text->Style); Style != nullptr) {
            Target.HasText = true;
            Target.Values.TextColor = Style->Color;
        }
    }
    return Target;
}

void TransitionSystem(TransitionWorld& World) {
    PLANA_PROFILE_SCOPE("ui.transition");
    World.MatchRuntimeComponents<UiTransitionRuntimeComponent>();
    const f64 Now = World.GetResource<UiTime>().ElapsedSec;
    World.Each<UiTransitionComponent>([&](world::EntityId Entity, const UiTransitionComponent& Transition) {
        auto* State = World.TryGet<UiTransitionRuntimeComponent>(Entity);
        if (State == nullptr) {
            return;
        }
        TargetValues Target = ReadTarget(World, Entity);
        MatchMissingColor(Target.Values.FillColor, State->Shown.FillColor, Target.HasFill);
        MatchMissingColor(Target.Values.BorderColor, State->Shown.BorderColor, Target.HasBorder);
        MatchMissingColor(Target.Values.TextColor, State->Shown.TextColor, Target.HasText);
        if (!State->Started) {
            // The first frame shows the values at once: a screen opens as its file says.
            State->Started = true;
            State->From = Target.Values;
            State->To = Target.Values;
            State->Shown = Target.Values;
            State->StartSec = Now;
            return;
        }
        if (!(Target.Values == State->To)) {
            // A new target eases on from what shows now, also when the last change had not finished.
            State->From = State->Shown;
            State->To = Target.Values;
            State->StartSec = Now;
        }
        const f32 Progress = std::clamp(
            static_cast<f32>((Now - State->StartSec) / static_cast<f64>(Transition.DurationSec)),
            0.0f,
            1.0f
        );
        State->Shown = Blend(State->From, State->To, Ease(Transition.Easing, Progress));
    });
}

}  // namespace

core::Result<void> AddTransitionSystems(UiScheduler& Systems) {
    return Systems.AddSystem(
        world::MakeSystem<UiStage>({.Name = "ui.transition", .Stage = UiStage::PostLayout}, &TransitionSystem, UiWrite)
    );
}

}  // namespace plana::ui
