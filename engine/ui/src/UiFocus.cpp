// ui.focus: Button interactions, the input focus, pressed Buttons' actions, Checkbox, Slider and Dropdown changes and
// wheel scrolling from the frame's UiInput; moving the focus scrolls the focused Button into view. Navigation waits
// while the focused TextInput is being edited (ui.text_input takes the keys).
// ui.button_look: each Button's panel and text style from its button style and state, and the text of each Dropdown's
// chosen option on the Dropdown.

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "UiSystems.h"
#include "UiWriteKey.h"
#include "plana/core/Profiler.h"
#include "plana/ui/UiStyle.h"
#include "plana/world/Components.h"
#include "plana/world/SystemWorld.h"

namespace plana::ui {

namespace {

using FocusWorld = world::SystemWorld<
    world::Reads<
        ButtonComponent,
        UiActionComponent,
        NodeComponent,
        NodeRuntimeComponent,
        DropdownPopupComponent,
        TextInputComponent,
        TextInputRuntimeComponent,
        world::ChildOfComponent,
        UiInput,
        UiScreens,
        UiStyles,
        UiScale>,
    world::Writes<
        InteractionRuntimeComponent,
        CheckboxComponent,
        SliderComponent,
        DropdownComponent,
        DropdownRuntimeComponent,
        ScrollPositionComponent,
        InputFocus,
        UiInputUse>>;

template <typename WorldType>
std::vector<world::EntityId> FindDropdownOptions(WorldType& World, world::EntityId Dropdown) {
    world::EntityId Popup{};
    World.template Each<DropdownPopupComponent, world::ChildOfComponent>(
        [&](world::EntityId Entity, const DropdownPopupComponent&, const world::ChildOfComponent& Parent) {
            if (World.Resolve(Parent.Parent) == Dropdown) {
                Popup = Entity;
            }
        }
    );
    std::vector<world::EntityId> Options;
    if (!Popup.IsValid()) {
        return Options;
    }
    World.template Each<NodeComponent>([&](world::EntityId Entity, const NodeComponent&) {
        const auto* Parent = World.template TryGet<world::ChildOfComponent>(Entity);
        if (Parent != nullptr && World.Resolve(Parent->Parent) == Popup &&
            World.template Has<ButtonComponent>(Entity)) {
            Options.push_back(Entity);
        }
    });
    return Options;
}

struct InputTargets {
    const UiScreenLayer* Menu = nullptr;
    std::unordered_set<u64> Roots;
    std::unordered_set<u64> Buttons;
    world::EntityId OpenDropdown{};
    std::vector<world::EntityId> Options;
};

world::EntityId FindRoot(FocusWorld& World, world::EntityId Entity) {
    world::EntityId Root = Entity;
    for (const auto* Parent = World.TryGet<world::ChildOfComponent>(Root); Parent != nullptr;
         Parent = World.TryGet<world::ChildOfComponent>(Root)) {
        const world::EntityId Next = World.Resolve(Parent->Parent);
        if (!Next.IsValid()) {
            break;
        }
        Root = Next;
    }
    return Root;
}

InputTargets FindInputTargets(FocusWorld& World) {
    InputTargets Targets;
    const std::vector<UiScreenLayer>& Layers = World.GetResource<UiScreens>().Layers;
    usize FirstLayer = 0;
    for (usize Layer = Layers.size(); Layer > 0; --Layer) {
        if (Layers[Layer - 1].InputMode == UiInputMode::Menu) {
            Targets.Menu = &Layers[Layer - 1];
            FirstLayer = Layer - 1;
            break;
        }
    }
    for (usize Layer = FirstLayer; Layer < Layers.size(); ++Layer) {
        for (const world::EntityRef& Root : Layers[Layer].Roots) {
            Targets.Roots.insert(World.Resolve(Root).Pack64());
        }
    }
    World.Each<ButtonComponent>([&](world::EntityId Entity, const ButtonComponent&) {
        if (Targets.Roots.contains(FindRoot(World, Entity).Pack64())) {
            Targets.Buttons.insert(Entity.Pack64());
        }
    });
    World.Each<DropdownRuntimeComponent>([&](world::EntityId Entity, DropdownRuntimeComponent& State) {
        const auto* Button = World.TryGet<ButtonComponent>(Entity);
        const auto* Placed = World.TryGet<NodeRuntimeComponent>(Entity);
        const bool Usable = Targets.Buttons.contains(Entity.Pack64()) && Button != nullptr && !Button->Disabled &&
            Placed != nullptr && Placed->Shown;
        if (State.Open && Usable && !Targets.OpenDropdown.IsValid()) {
            Targets.OpenDropdown = Entity;
        } else {
            State.Open = false;
        }
    });
    if (Targets.OpenDropdown.IsValid()) {
        Targets.Options = FindDropdownOptions(World, Targets.OpenDropdown);
        Targets.Buttons.clear();
        for (const world::EntityId Option : Targets.Options) {
            Targets.Buttons.insert(Option.Pack64());
        }
    }
    return Targets;
}

bool Contains(const NodeRuntimeComponent& Placed, core::Vec2 Point) {
    const core::Vec2 Min = glm::max(Placed.PositionPixels, Placed.ClipMinPixels);
    const core::Vec2 Max = glm::min(Placed.PositionPixels + Placed.SizePixels, Placed.ClipMaxPixels);
    return Point.x >= Min.x && Point.y >= Min.y && Point.x < Max.x && Point.y < Max.y;
}

core::Vec2 Center(const NodeRuntimeComponent& Placed) {
    return Placed.PositionPixels + (Placed.SizePixels * 0.5f);
}

bool CanFocus(FocusWorld& World, const InputTargets& Targets, world::EntityId Entity) {
    const auto* Button = World.TryGet<ButtonComponent>(Entity);
    const auto* Placed = World.TryGet<NodeRuntimeComponent>(Entity);
    return Targets.Buttons.contains(Entity.Pack64()) && Button != nullptr && !Button->Disabled && Placed != nullptr &&
        Placed->Shown;
}

bool Scrolls(const NodeComponent& Style) {
    return Style.OverflowY == UiOverflow::Scroll;
}

// Moves a scrolling Node's ScrollPosition by Pixels (reference pixels, down is positive), kept inside the content
// last frame's layout measured.
void ScrollBy(FocusWorld& World, world::EntityId Entity, f32 Pixels) {
    auto* Scroll = World.TryGet<ScrollPositionComponent>(Entity);
    const auto* Placed = World.TryGet<NodeRuntimeComponent>(Entity);
    if (Scroll == nullptr || Placed == nullptr) {
        return;
    }
    const f32 Factor = std::max(World.GetResource<UiScale>().Factor, 0.001f);
    const f32 Visible = Placed->SizePixels.y - Placed->BorderPixels.y - Placed->BorderPixels.w;
    const f32 Reach = std::max(Placed->ContentSizePixels.y - Visible, 0.0f) / Factor;
    Scroll->OffsetPixels.y = std::clamp(Scroll->OffsetPixels.y + Pixels, 0.0f, Reach);
}

bool ScrollByWheel(FocusWorld& World, const InputTargets& Targets, const UiInput& Input) {
    constexpr f32 WheelStepPixels = 96.0f;
    if (!Input.PointerPresent || Input.WheelSteps == 0.0f) {
        return false;
    }
    world::EntityId Pointed{};
    u32 TopIndex = 0;
    World.Each<ScrollPositionComponent, NodeComponent, NodeRuntimeComponent>([&](world::EntityId Entity,
                                                                                 const ScrollPositionComponent&,
                                                                                 const NodeComponent& Style,
                                                                                 const NodeRuntimeComponent& Placed) {
        if (Scrolls(Style) && Placed.Shown && Contains(Placed, Input.PointerPixels) &&
            (!Pointed.IsValid() || Placed.StackIndex > TopIndex) &&
            Targets.Roots.contains(FindRoot(World, Entity).Pack64())) {
            Pointed = Entity;
            TopIndex = Placed.StackIndex;
        }
    });
    if (!Pointed.IsValid()) {
        return false;
    }
    ScrollBy(World, Pointed, -Input.WheelSteps * WheelStepPixels);
    return true;
}

// Scrolls the nearest scrolling ancestor of Entity until Entity is inside its box.
void ScrollIntoView(FocusWorld& World, world::EntityId Entity) {
    const auto* Item = World.TryGet<NodeRuntimeComponent>(Entity);
    if (Item == nullptr) {
        return;
    }
    for (const auto* Parent = World.TryGet<world::ChildOfComponent>(Entity); Parent != nullptr;) {
        const world::EntityId Ancestor = World.Resolve(Parent->Parent);
        const auto* Style = World.TryGet<NodeComponent>(Ancestor);
        const auto* View = World.TryGet<NodeRuntimeComponent>(Ancestor);
        if (Style != nullptr && View != nullptr && Scrolls(*Style) && World.Has<ScrollPositionComponent>(Ancestor)) {
            const f32 ViewTop = View->PositionPixels.y + View->BorderPixels.y;
            const f32 ViewBottom = View->PositionPixels.y + View->SizePixels.y - View->BorderPixels.w;
            const f32 ItemTop = Item->PositionPixels.y;
            const f32 ItemBottom = ItemTop + Item->SizePixels.y;
            f32 Pixels = 0.0f;
            if (ItemTop < ViewTop || ItemBottom - ItemTop > ViewBottom - ViewTop) {
                Pixels = ItemTop - ViewTop;
            } else if (ItemBottom > ViewBottom) {
                Pixels = ItemBottom - ViewBottom;
            }
            ScrollBy(World, Ancestor, Pixels / std::max(World.GetResource<UiScale>().Factor, 0.001f));
            return;
        }
        Parent = World.TryGet<world::ChildOfComponent>(Ancestor);
    }
}

world::EntityId FindPointed(FocusWorld& World, const InputTargets& Targets, const UiInput& Input) {
    world::EntityId Pointed{};
    u32 TopIndex = 0;
    if (!Input.PointerPresent) {
        return Pointed;
    }
    World.Each<ButtonComponent, NodeRuntimeComponent>(
        [&](world::EntityId Entity, const ButtonComponent&, const NodeRuntimeComponent& Placed) {
            if (Targets.Buttons.contains(Entity.Pack64()) && Placed.Shown && Contains(Placed, Input.PointerPixels) &&
                (!Pointed.IsValid() || Placed.StackIndex > TopIndex)) {
                Pointed = Entity;
                TopIndex = Placed.StackIndex;
            }
        }
    );
    return Pointed;
}

world::EntityId FindNeighbor(
    FocusWorld& World,
    const InputTargets& Targets,
    world::EntityId From,
    core::Vec2 Direction
) {
    const core::Vec2 Start = Center(World.Get<NodeRuntimeComponent>(From));
    world::EntityId Best{};
    f32 BestScore = std::numeric_limits<f32>::max();
    World.Each<ButtonComponent, NodeRuntimeComponent>(
        [&](world::EntityId Entity, const ButtonComponent&, const NodeRuntimeComponent& Placed) {
            if (Entity == From || !CanFocus(World, Targets, Entity)) {
                return;
            }
            const core::Vec2 Offset = Center(Placed) - Start;
            const f32 Ahead = glm::dot(Offset, Direction);
            if (Ahead <= 0.5f) {
                return;
            }
            const f32 Score = Ahead + (2.0f * std::abs((Offset.x * Direction.y) - (Offset.y * Direction.x)));
            if (Score < BestScore) {
                Best = Entity;
                BestScore = Score;
            }
        }
    );
    return Best;
}

world::EntityId FindFirst(FocusWorld& World, const InputTargets& Targets) {
    world::EntityId First{};
    core::Vec2 FirstPosition{0.0f, 0.0f};
    World.Each<ButtonComponent, NodeRuntimeComponent>(
        [&](world::EntityId Entity, const ButtonComponent&, const NodeRuntimeComponent& Placed) {
            const core::Vec2 Position = Placed.PositionPixels;
            const bool Earlier =
                Position.y < FirstPosition.y || (Position.y == FirstPosition.y && Position.x < FirstPosition.x);
            if (CanFocus(World, Targets, Entity) && (!First.IsValid() || Earlier)) {
                First = Entity;
                FirstPosition = Position;
            }
        }
    );
    return First;
}

void AskAction(FocusWorld& World, world::EntityId Button, f32 Value, UiInputUse& Use) {
    if (const auto* Action = World.TryGet<UiActionComponent>(Button); Action != nullptr) {
        Use.Actions.push_back(UiRequestedAction{.Action = Action->Name, .Input = Value});
    }
}

void PlayClick(FocusWorld& World, world::EntityId Button, UiInputUse& Use) {
    const auto* Look = World.TryGet<ButtonComponent>(Button);
    const UiButtonStyle* Style = Look != nullptr ? World.GetResource<UiStyles>().FindButton(Look->Style) : nullptr;
    if (Style != nullptr && Style->ClickSound.IsSet()) {
        Use.Sounds.push_back(Style->ClickSound);
    }
}

void SetDropdownOpen(FocusWorld& World, world::EntityId Dropdown, bool Open, InputFocus& Focus) {
    if (auto* State = World.TryGet<DropdownRuntimeComponent>(Dropdown); State != nullptr) {
        State->Open = Open;
    }
    Focus.Focused = World.MakeRef(Dropdown);
}

world::EntityId TakeFocusToChosenOption(FocusWorld& World, const InputTargets& Targets, InputFocus& Focus) {
    const u32 Selected = World.Get<DropdownComponent>(Targets.OpenDropdown).Selected;
    if (Selected >= Targets.Options.size() || !CanFocus(World, Targets, Targets.Options[Selected])) {
        return {};
    }
    Focus.Focused = World.MakeRef(Targets.Options[Selected]);
    return Targets.Options[Selected];
}

void Activate(
    FocusWorld& World,
    const InputTargets& Targets,
    world::EntityId Button,
    InputFocus& Focus,
    UiInputUse& Use
) {
    if (World.Has<SliderComponent>(Button) || World.Has<TextInputComponent>(Button)) {
        return;
    }
    if (const auto Option = std::ranges::find(Targets.Options, Button); Option != Targets.Options.end()) {
        const auto Index = static_cast<u32>(Option - Targets.Options.begin());
        World.Get<DropdownComponent>(Targets.OpenDropdown).Selected = Index;
        AskAction(World, Targets.OpenDropdown, static_cast<f32>(Index), Use);
        SetDropdownOpen(World, Targets.OpenDropdown, false, Focus);
    } else if (World.Has<DropdownComponent>(Button)) {
        SetDropdownOpen(World, Button, true, Focus);
    } else if (auto* Checkbox = World.TryGet<CheckboxComponent>(Button); Checkbox != nullptr) {
        Checkbox->Checked = !Checkbox->Checked;
        AskAction(World, Button, Checkbox->Checked ? 1.0f : 0.0f, Use);
    } else {
        AskAction(World, Button, 0.0f, Use);
    }
    PlayClick(World, Button, Use);
}

bool SetSliderValue(FocusWorld& World, world::EntityId Entity, f32 Asked, UiInputUse& Use) {
    auto* Slider = World.TryGet<SliderComponent>(Entity);
    if (Slider == nullptr) {
        return false;
    }
    const f32 Next = Slider->Clamp(Asked);
    if (Next == Slider->Value) {
        return false;
    }
    Slider->Value = Next;
    AskAction(World, Entity, Next, Use);
    return true;
}

f32 SliderValueAt(FocusWorld& World, world::EntityId Entity, const SliderComponent& Slider, f32 PointerX) {
    const UiSliderStyle* Style = World.GetResource<UiStyles>().FindSlider(Slider.Style);
    const auto* Placed = World.TryGet<NodeRuntimeComponent>(Entity);
    if (Style == nullptr || Placed == nullptr) {
        return Slider.Value;
    }
    const SliderTrack Track = PlaceSliderTrack(*Placed, *Style, World.GetResource<UiScale>().Factor);
    const f32 Fraction = Track.TravelPixels > 0.0f
        ? std::clamp((PointerX - Track.TravelStart.x) / Track.TravelPixels, 0.0f, 1.0f)
        : 0.0f;
    return Slider.Min + (Fraction * (Slider.Max - Slider.Min));
}

bool StepSlider(FocusWorld& World, world::EntityId Entity, const UiInput& Input, UiInputUse& Use) {
    const auto* Slider = World.TryGet<SliderComponent>(Entity);
    if (Slider == nullptr || !(Input.LeftPressed || Input.RightPressed)) {
        return false;
    }
    const f32 Step = Slider->Step > 0.0f ? Slider->Step : (Slider->Max - Slider->Min) / 10.0f;
    if (SetSliderValue(World, Entity, Slider->Value + (Input.RightPressed ? Step : -Step), Use)) {
        PlayClick(World, Entity, Use);
    }
    return true;
}

std::optional<core::Vec2> NavigationDirection(const UiInput& Input) {
    if (Input.UpPressed) {
        return core::Vec2{0.0f, -1.0f};
    }
    if (Input.DownPressed) {
        return core::Vec2{0.0f, 1.0f};
    }
    if (Input.LeftPressed) {
        return core::Vec2{-1.0f, 0.0f};
    }
    if (Input.RightPressed) {
        return core::Vec2{1.0f, 0.0f};
    }
    return std::nullopt;
}

void Navigate(
    FocusWorld& World,
    const InputTargets& Targets,
    const UiInput& Input,
    InputFocus& Focus,
    UiInputUse& Use
) {
    world::EntityId Focused = World.Resolve(Focus.Focused);
    if (Targets.OpenDropdown.IsValid() && Focused == Targets.OpenDropdown) {
        Focused = TakeFocusToChosenOption(World, Targets, Focus);
    } else if (Focused.IsValid() && !CanFocus(World, Targets, Focused)) {
        Focused = {};
        Focus.Focused = {};
    }
    const auto* Editing = Focused.IsValid() ? World.TryGet<TextInputRuntimeComponent>(Focused) : nullptr;
    if (Targets.Menu == nullptr || (Editing != nullptr && Editing->Editing)) {
        return;
    }
    if (Focused.IsValid() && StepSlider(World, Focused, Input, Use)) {
        Use.NavigationUsed = true;
    } else if (const std::optional<core::Vec2> Direction = NavigationDirection(Input); Direction.has_value()) {
        const world::EntityId Next =
            Focused.IsValid() ? FindNeighbor(World, Targets, Focused, *Direction) : FindFirst(World, Targets);
        if (Next.IsValid()) {
            Focused = Next;
            Focus.Focused = World.MakeRef(Next);
            ScrollIntoView(World, Next);
        }
        Use.NavigationUsed = Use.NavigationUsed || Focused.IsValid();
    }
    if (Input.ConfirmPressed && Focused.IsValid()) {
        Activate(World, Targets, Focused, Focus, Use);
        Use.NavigationUsed = true;
    }
    if (Input.CancelPressed && Targets.OpenDropdown.IsValid()) {
        SetDropdownOpen(World, Targets.OpenDropdown, false, Focus);
        Use.NavigationUsed = true;
    } else if (Input.CancelPressed && !Targets.Menu->CancelAction.IsEmpty()) {
        Use.Actions.push_back(UiRequestedAction{.Action = Targets.Menu->CancelAction});
        Use.NavigationUsed = true;
    }
}

void FocusSystem(FocusWorld& World) {
    PLANA_PROFILE_SCOPE("ui.focus");
    const UiInput& Input = World.GetResource<UiInput>();
    InputFocus& Focus = World.GetResource<InputFocus>();
    UiInputUse& Use = World.GetResource<UiInputUse>();
    InputTargets Targets = FindInputTargets(World);
    Use.AllInputUsed = Targets.Menu != nullptr;

    world::EntityId Held{};
    World.Each<InteractionRuntimeComponent>([&](world::EntityId Entity, const InteractionRuntimeComponent& State) {
        if (State.Value == UiInteraction::Pressed) {
            Held = Entity;
        }
    });
    if (ScrollByWheel(World, Targets, Input)) {
        Use.WheelUsed = true;
    }
    const world::EntityId Pointed = FindPointed(World, Targets, Input);
    if (Input.PointerPressed && Targets.OpenDropdown.IsValid() && !Pointed.IsValid()) {
        Use.PointerUsed = true;
        SetDropdownOpen(World, Targets.OpenDropdown, false, Focus);
    } else if (Input.PointerPressed && Pointed.IsValid()) {
        Use.PointerUsed = true;
        Held = CanFocus(World, Targets, Pointed) ? Pointed : world::EntityId{};
        if (Held.IsValid()) {
            Focus.Focused = World.MakeRef(Held);
            if (World.Has<SliderComponent>(Held)) {
                PlayClick(World, Held, Use);
            }
        }
    }
    if (const auto* Slider = Held.IsValid() ? World.TryGet<SliderComponent>(Held) : nullptr;
        Slider != nullptr && Input.PointerPresent) {
        SetSliderValue(World, Held, SliderValueAt(World, Held, *Slider, Input.PointerPixels.x), Use);
    }
    if (Held.IsValid() && (Input.PointerReleased || !Input.PointerDown)) {
        Use.PointerUsed = true;
        if (Input.PointerReleased && Held == Pointed) {
            Activate(World, Targets, Held, Focus, Use);
        }
        Held = {};
    } else if (Held.IsValid()) {
        Use.PointerUsed = true;
    }

    Targets = FindInputTargets(World);
    Navigate(World, Targets, Input, Focus, Use);

    World.Each<ButtonComponent, InteractionRuntimeComponent>(
        [&](world::EntityId Entity, const ButtonComponent& Button, InteractionRuntimeComponent& State) {
            if (Button.Disabled) {
                State.Value = UiInteraction::None;
            } else if (Entity == Held) {
                State.Value = UiInteraction::Pressed;
            } else {
                State.Value = Entity == Pointed ? UiInteraction::Hovered : UiInteraction::None;
            }
        }
    );
}

using ButtonLookWorld = world::SystemWorld<
    world::Reads<
        ButtonComponent,
        InteractionRuntimeComponent,
        InputFocus,
        UiStyles,
        world::ChildOfComponent,
        NodeComponent,
        DropdownComponent,
        DropdownPopupComponent,
        TextInputComponent,
        TextInputRuntimeComponent>,
    world::Writes<PanelComponent, TextComponent>>;

UiButtonState LookState(ButtonLookWorld& World, world::EntityId Entity, const ButtonComponent& Button) {
    if (Button.Disabled) {
        return UiButtonState::Disabled;
    }
    const auto* State = World.TryGet<InteractionRuntimeComponent>(Entity);
    if (State != nullptr && State->Value == UiInteraction::Pressed) {
        return UiButtonState::Pressed;
    }
    const bool Focused = World.Resolve(World.GetResource<InputFocus>().Focused) == Entity;
    return (Focused || (State != nullptr && State->Value == UiInteraction::Hovered)) ? UiButtonState::Hovered
                                                                                     : UiButtonState::Normal;
}

// The placeholder text style of a TextInput that shows its placeholder (nothing typed or being composed); empty
// otherwise.
core::StringId PlaceholderStyle(ButtonLookWorld& World, world::EntityId Field) {
    const auto* Input = World.TryGet<TextInputComponent>(Field);
    const auto* State = World.TryGet<TextInputRuntimeComponent>(Field);
    if (Input == nullptr || !Input->Text.empty() || (State != nullptr && !State->Composition.empty())) {
        return {};
    }
    const UiTextInputStyle* Style = World.GetResource<UiStyles>().FindTextInput(Input->Style);
    return Style != nullptr ? Style->Placeholder : core::StringId{};
}

void ButtonLookSystem(ButtonLookWorld& World) {
    PLANA_PROFILE_SCOPE("ui.button_look");
    const UiStyles& Styles = World.GetResource<UiStyles>();
    World.Each<ButtonComponent>([&](world::EntityId Entity, const ButtonComponent& Button) {
        const UiButtonStyle* Style = Styles.FindButton(Button.Style);
        if (Style == nullptr) {
            return;
        }
        const UiButtonStyle::Look& Look = Style->Get(LookState(World, Entity, Button));
        if (auto* Panel = World.TryGet<PanelComponent>(Entity); Panel != nullptr) {
            Panel->Style = Look.Panel;
        }
    });
    std::unordered_map<u64, world::EntityId> DropdownOfChosen;
    World.Each<DropdownComponent>([&](world::EntityId Entity, const DropdownComponent& Dropdown) {
        const std::vector<world::EntityId> Options = FindDropdownOptions(World, Entity);
        if (Dropdown.Selected < Options.size()) {
            DropdownOfChosen.insert_or_assign(Options[Dropdown.Selected].Pack64(), Entity);
        }
    });
    std::unordered_map<u64, const TextComponent*> ChosenText;
    World.Each<TextComponent, world::ChildOfComponent>(
        [&](world::EntityId, const TextComponent& Text, const world::ChildOfComponent& Parent) {
            const auto Found = DropdownOfChosen.find(World.Resolve(Parent.Parent).Pack64());
            if (Found != DropdownOfChosen.end()) {
                ChosenText.try_emplace(Found->second.Pack64(), &Text);
            }
        }
    );
    World.Each<TextComponent, world::ChildOfComponent>(
        [&](world::EntityId, TextComponent& Text, const world::ChildOfComponent& Parent) {
            const world::EntityId ParentEntity = World.Resolve(Parent.Parent);
            const auto* Button = World.TryGet<ButtonComponent>(ParentEntity);
            const UiButtonStyle* Style = Button != nullptr ? Styles.FindButton(Button->Style) : nullptr;
            if (Style != nullptr) {
                Text.Style = Style->Get(LookState(World, ParentEntity, *Button)).Text;
            }
            if (const core::StringId Placeholder = PlaceholderStyle(World, ParentEntity); !Placeholder.IsEmpty()) {
                Text.Style = Placeholder;
            }
            if (const auto Chosen = ChosenText.find(ParentEntity.Pack64()); Chosen != ChosenText.end() &&
                (Text.Key != Chosen->second->Key || !(Text.Args == Chosen->second->Args))) {
                Text.Key = Chosen->second->Key;
                Text.Args = Chosen->second->Args;
            }
        }
    );
}

}  // namespace

core::Result<void> AddFocusSystems(UiScheduler& Systems) {
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem<UiStage>({.Name = "ui.focus", .Stage = UiStage::Focus}, &FocusSystem, UiWrite)
        );
        !Added) {
        return Added;
    }
    return Systems.AddSystem(
        world::MakeSystem<UiStage>(
            {.Name = "ui.button_look", .Stage = UiStage::Prepare, .After = {"ui.bind"}, .Before = {"ui.text_resolve"}},
            &ButtonLookSystem
        )
    );
}

}  // namespace plana::ui
