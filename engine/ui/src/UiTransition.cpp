#include <algorithm>
#include <utility>

#include "UiSystems.h"
#include "UiWriteKey.h"
#include "plana/core/Profiler.h"
#include "plana/ui/UiStyle.h"
#include "plana/world/SystemWorld.h"

namespace plana::ui {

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
    std::unreachable();
}

namespace {

using TransitionWorld = world::SystemWorld<
    world::Reads<
        UiTransitionComponent,
        UiTransformComponent,
        UiOpacityComponent,
        PanelComponent,
        TextRuntimeComponent,
        UiStyles,
        UiTime>,
    world::Writes<UiTransitionRuntimeComponent>>;

void MatchMissingColor(core::Vec4& Color, const core::Vec4& Other, bool Has) {
    if (!Has) {
        Color = core::Vec4(core::Vec3(Other), 0.0f);
    }
}

UiTransitionValues Blend(const UiTransitionValues& From, const UiTransitionValues& To, f32 T) {
    return UiTransitionValues{
        .TranslationPixels = glm::mix(From.TranslationPixels, To.TranslationPixels, T),
        .Scale = glm::mix(From.Scale, To.Scale, T),
        .Rotation = core::Lerp(From.Rotation, To.Rotation, T),
        .Opacity = glm::mix(From.Opacity, To.Opacity, T),
        .FillColor = glm::mix(From.FillColor, To.FillColor, T),
        .FillEndColor = glm::mix(From.FillEndColor, To.FillEndColor, T),
        .BorderColor = glm::mix(From.BorderColor, To.BorderColor, T),
        .TextColor = glm::mix(From.TextColor, To.TextColor, T),
    };
}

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
            Target.Values.FillEndColor = Style->BackgroundEndColor.value_or(Target.Values.FillColor);
            Target.Values.BorderColor = Style->BorderColor.value_or(core::Vec4{0.0f});
        }
    }
    if (const auto* Text = World.TryGet<TextRuntimeComponent>(Entity); Text != nullptr) {
        if (const UiTextStyle* Style = Styles.FindText(Text->Style); Style != nullptr) {
            Target.HasText = true;
            Target.Values.TextColor = Style->Color;
        }
    }
    return Target;
}

void TransitionSystem(TransitionWorld& World) {
    PLANA_PROFILE_SCOPE("ui.transition");
    const f64 Now = World.GetResource<UiTime>().ElapsedSec;
    World.Each<UiTransitionComponent>([&](world::EntityId Entity, const UiTransitionComponent& Transition) {
        auto* State = World.TryGet<UiTransitionRuntimeComponent>(Entity);
        if (State == nullptr) {
            return;
        }
        TargetValues Target = ReadTarget(World, Entity);
        MatchMissingColor(Target.Values.FillColor, State->Shown.FillColor, Target.HasFill);
        MatchMissingColor(Target.Values.FillEndColor, State->Shown.FillEndColor, Target.HasFill);
        MatchMissingColor(Target.Values.BorderColor, State->Shown.BorderColor, Target.HasBorder);
        MatchMissingColor(Target.Values.TextColor, State->Shown.TextColor, Target.HasText);
        if (!State->Started) {
            State->Started = true;
            State->From = Target.Values;
            State->To = Target.Values;
            State->Shown = Target.Values;
            State->StartSec = Now;
            return;
        }
        if (Target.Values != State->To) {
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
