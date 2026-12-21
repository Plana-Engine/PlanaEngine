// ui.focus: Button interactions, the input focus, pressed Buttons' actions, Checkbox, Slider, Dropdown, Menu and Tabs
// changes, Splitter drags, drag and drop, and wheel scrolling from the frame's UiInput; moving the focus scrolls the
// focused Button into view. Navigation waits while the focused TextInput is being edited (ui.text_input takes the
// keys).
// ui.button_look: each Button's panel and text style from its button style and state (an open Menu and a selected
// TabButton look pressed), and the text of each Dropdown's chosen option on the Dropdown.

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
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
        NodeRuntimeComponent,
        PopupComponent,
        MenuComponent,
        TabButtonComponent,
        SplitterComponent,
        DragSourceComponent,
        DropTargetComponent,
        TextInputComponent,
        TextInputRuntimeComponent,
        UiListRuntimeComponent,
        world::NameComponent,
        world::ChildOfComponent,
        UiInput,
        UiScreens,
        UiStyles,
        UiScale>,
    world::Writes<
        NodeComponent,
        InteractionRuntimeComponent,
        CheckboxComponent,
        SliderComponent,
        DropdownComponent,
        DropdownRuntimeComponent,
        MenuRuntimeComponent,
        TabsComponent,
        SplitterRuntimeComponent,
        ScrollPositionComponent,
        InputFocus,
        UiInputUse,
        UiDrag,
        UiScrollBarDrag,
        UiPointer>>;

// How far, in display pixels, a press on a DragSource moves before it is a drag rather than a click.
constexpr f32 DragStartPixels = 4.0f;

world::EntityId ParentOf(auto& World, world::EntityId Entity) {
    const auto* Parent = World.template TryGet<world::ChildOfComponent>(Entity);
    return Parent != nullptr ? World.Resolve(Parent->Parent) : world::EntityId{};
}

// The Dropdown or Menu whose Popup holds Entity (the nearest one), or nothing.
world::EntityId FindPopupOwner(auto& World, world::EntityId Entity) {
    for (world::EntityId At = ParentOf(World, Entity); At.IsValid(); At = ParentOf(World, At)) {
        if (World.template Has<PopupComponent>(At)) {
            return ParentOf(World, At);
        }
    }
    return {};
}

// The Tabs a TabButton or TabPage sits in (the nearest one), or nothing.
world::EntityId FindTabs(auto& World, world::EntityId Entity) {
    for (world::EntityId At = ParentOf(World, Entity); At.IsValid(); At = ParentOf(World, At)) {
        if (World.template Has<TabsComponent>(At)) {
            return At;
        }
    }
    return {};
}

template <typename WorldType>
std::vector<world::EntityId> FindPopupOptions(WorldType& World, world::EntityId Owner) {
    // Any Button in Owner's Popup, also one wrapped in a row Node (a UiList item), but not one in a submenu's Popup.
    std::vector<world::EntityId> Options;
    World.template Each<ButtonComponent>([&](world::EntityId Entity, const ButtonComponent&) {
        if (FindPopupOwner(World, Entity) == Owner) {
            Options.push_back(Entity);
        }
    });
    return Options;
}

struct InputTargets {
    const UiScreenLayer* Menu = nullptr;
    std::unordered_set<u64> Roots;
    std::unordered_set<u64> Buttons;
    // The open Dropdowns and Menus, outermost first: each later one sits in the Popup of the one before (a submenu).
    std::vector<world::EntityId> Open;
    // The innermost open Dropdown's options, in order.
    world::EntityId OpenDropdown{};
    std::vector<world::EntityId> Options;
};

bool IsOpen(FocusWorld& World, world::EntityId Owner) {
    const auto* Dropdown = World.TryGet<DropdownRuntimeComponent>(Owner);
    const auto* Menu = World.TryGet<MenuRuntimeComponent>(Owner);
    return (Dropdown != nullptr && Dropdown->Open) || (Menu != nullptr && Menu->Open);
}

void SetOpen(FocusWorld& World, world::EntityId Owner, bool Open) {
    if (auto* Dropdown = World.TryGet<DropdownRuntimeComponent>(Owner); Dropdown != nullptr) {
        Dropdown->Open = Open;
    }
    if (auto* Menu = World.TryGet<MenuRuntimeComponent>(Owner); Menu != nullptr) {
        Menu->Open = Open;
    }
}

// Closes the open Dropdowns and Menus from index First on (0: all of them).
void CloseFrom(FocusWorld& World, InputTargets& Targets, usize First) {
    while (Targets.Open.size() > First) {
        SetOpen(World, Targets.Open.back(), false);
        Targets.Open.pop_back();
    }
}

usize Depth(FocusWorld& World, world::EntityId Entity) {
    usize Count = 0;
    for (world::EntityId At = ParentOf(World, Entity); At.IsValid(); At = ParentOf(World, At)) {
        ++Count;
    }
    return Count;
}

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
    std::vector<world::EntityId> Opened;
    const auto Collect = [&](world::EntityId Entity, bool Open) {
        const auto* Button = World.TryGet<ButtonComponent>(Entity);
        const auto* Placed = World.TryGet<NodeRuntimeComponent>(Entity);
        const bool Usable = Targets.Buttons.contains(Entity.Pack64()) && Button != nullptr && !Button->Disabled &&
            Placed != nullptr && Placed->Shown;
        if (Open && Usable) {
            Opened.push_back(Entity);
        } else if (Open) {
            SetOpen(World, Entity, false);
        }
    };
    World.Each<DropdownRuntimeComponent>([&](world::EntityId Entity, const DropdownRuntimeComponent& State) {
        Collect(Entity, State.Open);
    });
    World.Each<MenuRuntimeComponent>([&](world::EntityId Entity, const MenuRuntimeComponent& State) {
        Collect(Entity, State.Open);
    });
    std::ranges::stable_sort(Opened, {}, [&](world::EntityId Entity) {
        return Depth(World, Entity);
    });
    for (const world::EntityId Owner : Opened) {
        if (Targets.Open.empty() || FindPopupOwner(World, Owner) == Targets.Open.back()) {
            Targets.Open.push_back(Owner);
        } else {
            SetOpen(World, Owner, false);
        }
    }
    if (Targets.Open.empty()) {
        return Targets;
    }
    std::unordered_set<u64> Usable;
    for (const world::EntityId Owner : Targets.Open) {
        Usable.insert(Owner.Pack64());
        for (const world::EntityId Option : FindPopupOptions(World, Owner)) {
            Usable.insert(Option.Pack64());
        }
    }
    const world::EntityId Outer = Targets.Open.front();
    if (World.Has<MenuComponent>(Outer)) {
        World.Each<MenuComponent>([&](world::EntityId Entity, const MenuComponent&) {
            if (Targets.Buttons.contains(Entity.Pack64()) && ParentOf(World, Entity) == ParentOf(World, Outer)) {
                Usable.insert(Entity.Pack64());
            }
        });
    }
    Targets.Buttons = std::move(Usable);
    if (World.Has<DropdownComponent>(Targets.Open.back())) {
        Targets.OpenDropdown = Targets.Open.back();
        Targets.Options = FindPopupOptions(World, Targets.OpenDropdown);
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

// A press on a scroll bar takes its thumb: on the thumb where it was pressed, on the track at the thumb's middle (the
// content jumps there). True when the press landed on a bar.
bool PressScrollBar(FocusWorld& World, const InputTargets& Targets, const UiInput& Input) {
    if (!Input.PointerPresent) {
        return false;
    }
    const UiStyles& Styles = World.GetResource<UiStyles>();
    const f32 Scale = World.GetResource<UiScale>().Factor;
    world::EntityId Pressed{};
    std::optional<ScrollBarPlace> PressedBar;
    u32 TopIndex = 0;
    World.Each<ScrollPositionComponent, NodeComponent, NodeRuntimeComponent>([&](world::EntityId Entity,
                                                                                 const ScrollPositionComponent& Scroll,
                                                                                 const NodeComponent& Style,
                                                                                 const NodeRuntimeComponent& Placed) {
        const UiScrollBarStyle* BarStyle = Styles.FindScrollBar(Scroll.Bar);
        if (BarStyle == nullptr || !Scrolls(Style) || !Placed.Shown ||
            (Pressed.IsValid() && Placed.StackIndex <= TopIndex) ||
            !Targets.Roots.contains(FindRoot(World, Entity).Pack64())) {
            return;
        }
        const std::optional<ScrollBarPlace> Bar = PlaceScrollBar(Placed, *BarStyle, Scale);
        const core::Vec2 Offset = Input.PointerPixels - (Bar.has_value() ? Bar->TrackMin : core::Vec2{0.0f, 0.0f});
        if (Bar.has_value() && Offset.x >= 0.0f && Offset.y >= 0.0f && Offset.x <= Bar->TrackSize.x &&
            Offset.y <= Bar->TrackSize.y) {
            Pressed = Entity;
            PressedBar = Bar;
            TopIndex = Placed.StackIndex;
        }
    });
    if (!Pressed.IsValid() || !PressedBar.has_value()) {
        return false;
    }
    const f32 OnThumb = Input.PointerPixels.y - PressedBar->ThumbMin.y;
    const bool HitThumb = OnThumb >= 0.0f && OnThumb <= PressedBar->ThumbSize.y;
    World.GetResource<UiScrollBarDrag>() = UiScrollBarDrag{
        .Node = World.MakeRef(Pressed),
        .GrabPixels = HitThumb ? OnThumb : PressedBar->ThumbSize.y * 0.5f,
    };
    return true;
}

// The held thumb follows the pointer; letting go drops it. True while a thumb is held.
bool FollowScrollBar(FocusWorld& World, const UiInput& Input) {
    UiScrollBarDrag& Drag = World.GetResource<UiScrollBarDrag>();
    const world::EntityId Node = World.Resolve(Drag.Node);
    if (!Node.IsValid()) {
        return false;
    }
    if (!Input.PointerDown) {
        Drag = UiScrollBarDrag{};
        return true;
    }
    auto* Scroll = World.TryGet<ScrollPositionComponent>(Node);
    const auto* Placed = World.TryGet<NodeRuntimeComponent>(Node);
    const UiScrollBarStyle* Style =
        Scroll != nullptr ? World.GetResource<UiStyles>().FindScrollBar(Scroll->Bar) : nullptr;
    const f32 Scale = std::max(World.GetResource<UiScale>().Factor, 0.001f);
    const std::optional<ScrollBarPlace> Bar =
        (Placed != nullptr && Style != nullptr) ? PlaceScrollBar(*Placed, *Style, Scale) : std::nullopt;
    if (!Bar.has_value() || !Input.PointerPresent) {
        return true;
    }
    const f32 ThumbTop = Input.PointerPixels.y - Drag.GrabPixels - Bar->TrackMin.y;
    const f32 Fraction = Bar->TravelPixels > 0.0f ? std::clamp(ThumbTop / Bar->TravelPixels, 0.0f, 1.0f) : 0.0f;
    Scroll->OffsetPixels.y = Fraction * Bar->ReachPixels / Scale;
    return true;
}

world::EntityId FindPointed(FocusWorld& World, const InputTargets& Targets, const UiInput& Input) {
    world::EntityId Pointed{};
    u32 TopIndex = 0;
    if (!Input.PointerPresent) {
        return Pointed;
    }
    World.Each<ButtonComponent, NodeRuntimeComponent>(
        [&](world::EntityId Entity, const ButtonComponent&, const NodeRuntimeComponent& Placed) {
            if (Placed.Shown && Contains(Placed, Input.PointerPixels) &&
                (!Pointed.IsValid() || Placed.StackIndex > TopIndex) && Targets.Buttons.contains(Entity.Pack64())) {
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

void AskAction(FocusWorld& World, world::EntityId Button, f32 Value, UiInputUse& Use, std::string Text = {}) {
    if (const auto* Action = World.TryGet<UiActionComponent>(Button); Action != nullptr) {
        Use.Actions.push_back(MakeAction(World, Button, Action->Name, Value, std::move(Text)));
    }
}

void PlayClick(FocusWorld& World, world::EntityId Button, UiInputUse& Use) {
    const auto* Look = World.TryGet<ButtonComponent>(Button);
    const UiButtonStyle* Style = Look != nullptr ? World.GetResource<UiStyles>().FindButton(Look->Style) : nullptr;
    if (Style != nullptr && Style->ClickSound.IsSet()) {
        Use.Sounds.push_back(Style->ClickSound);
    }
}

// Opens Owner (a Dropdown or Menu): what is open stays open only up to the Dropdown or Menu whose Popup holds Owner.
void OpenOwner(FocusWorld& World, InputTargets& Targets, world::EntityId Owner) {
    const world::EntityId Holder = FindPopupOwner(World, Owner);
    const auto Kept = std::ranges::find(Targets.Open, Holder);
    CloseFrom(World, Targets, Kept == Targets.Open.end() ? 0u : static_cast<usize>(Kept - Targets.Open.begin()) + 1u);
    SetOpen(World, Owner, true);
    Targets.Open.push_back(Owner);
}

// Closes Owner and whatever opened from it.
void CloseOwner(FocusWorld& World, InputTargets& Targets, world::EntityId Owner) {
    if (const auto Found = std::ranges::find(Targets.Open, Owner); Found != Targets.Open.end()) {
        CloseFrom(World, Targets, static_cast<usize>(Found - Targets.Open.begin()));
    }
}

// Pointing at a Menu beside the open menu bar menu, or at a submenu in an open Popup, opens it; pointing at an item
// of an open Popup closes the submenus below that Popup.
void FollowPointerThroughMenus(FocusWorld& World, InputTargets& Targets, world::EntityId Pointed) {
    if (Targets.Open.empty() || !Pointed.IsValid() || !World.Has<MenuComponent>(Targets.Open.front())) {
        return;
    }
    const world::EntityId Holder = FindPopupOwner(World, Pointed);
    const auto Inside = std::ranges::find(Targets.Open, Holder);
    if (World.Has<MenuComponent>(Pointed) && !IsOpen(World, Pointed)) {
        if (Inside != Targets.Open.end() || ParentOf(World, Pointed) == ParentOf(World, Targets.Open.front())) {
            OpenOwner(World, Targets, Pointed);
        }
    } else if (Inside != Targets.Open.end() && !World.Has<MenuComponent>(Pointed)) {
        CloseFrom(World, Targets, static_cast<usize>(Inside - Targets.Open.begin()) + 1u);
    }
}

void SelectTab(FocusWorld& World, world::EntityId Button, UiInputUse& Use) {
    const world::EntityId Tabs = FindTabs(World, Button);
    const core::StringId Page = World.Get<TabButtonComponent>(Button).Page;
    if (Tabs.IsValid()) {
        World.Get<TabsComponent>(Tabs).Selected = Page;
    }
    AskAction(World, Button, 0.0f, Use, std::string(Page.GetText()));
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
    InputTargets& Targets,
    world::EntityId Button,
    InputFocus& Focus,
    UiInputUse& Use,
    bool KeepFocus
) {
    if (World.Has<SliderComponent>(Button) || World.Has<TextInputComponent>(Button) ||
        World.Has<SplitterComponent>(Button)) {
        return;
    }
    const bool InMenu = !Targets.Open.empty() && World.Has<MenuComponent>(Targets.Open.front()) &&
        FindPopupOwner(World, Button).IsValid();
    if (const auto Option = std::ranges::find(Targets.Options, Button); Option != Targets.Options.end()) {
        const auto Index = static_cast<u32>(Option - Targets.Options.begin());
        const world::EntityId Dropdown = Targets.OpenDropdown;
        World.Get<DropdownComponent>(Dropdown).Selected = Index;
        AskAction(World, Dropdown, static_cast<f32>(Index), Use);
        CloseOwner(World, Targets, Dropdown);
        if (KeepFocus) {
            Focus.Focused = World.MakeRef(Dropdown);
        }
    } else if (World.Has<DropdownComponent>(Button)) {
        OpenOwner(World, Targets, Button);
    } else if (World.Has<MenuComponent>(Button)) {
        if (IsOpen(World, Button)) {
            CloseOwner(World, Targets, Button);
        } else {
            OpenOwner(World, Targets, Button);
        }
    } else if (World.Has<TabButtonComponent>(Button)) {
        SelectTab(World, Button, Use);
    } else if (auto* Checkbox = World.TryGet<CheckboxComponent>(Button); Checkbox != nullptr) {
        Checkbox->Checked = !Checkbox->Checked;
        AskAction(World, Button, Checkbox->Checked ? 1.0f : 0.0f, Use);
    } else {
        AskAction(World, Button, 0.0f, Use);
    }
    if (InMenu) {
        const world::EntityId Outer = Targets.Open.front();
        CloseFrom(World, Targets, 0u);
        if (KeepFocus) {
            Focus.Focused = World.MakeRef(Outer);
        }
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

void Navigate(FocusWorld& World, InputTargets& Targets, const UiInput& Input, InputFocus& Focus, UiInputUse& Use) {
    world::EntityId Focused = World.Resolve(Focus.Focused);
    if (Targets.OpenDropdown.IsValid() && Focused == Targets.OpenDropdown) {
        Focused = TakeFocusToChosenOption(World, Targets, Focus);
    } else if (Focused.IsValid() && !CanFocus(World, Targets, Focused)) {
        Focused = {};
        Focus.Focused = {};
    }
    const auto* Editing = Focused.IsValid() ? World.TryGet<TextInputRuntimeComponent>(Focused) : nullptr;
    if (Targets.Menu == nullptr) {
        if (Focused.IsValid() && !World.Has<TextInputComponent>(Focused)) {
            Focus.Focused = {};
        }
        return;
    }
    if (Editing != nullptr && Editing->Editing) {
        return;
    }
    if (Focused.IsValid() && StepSlider(World, Focused, Input, Use)) {
        Use.NavigationUsed = true;
    } else if (const std::optional<core::Vec2> Direction = NavigationDirection(Input); Direction.has_value()) {
        const world::EntityId Next = Focused.IsValid()
            ? FindNeighbor(World, Targets, Focused, *Direction)
            : (Targets.OpenDropdown.IsValid() ? TakeFocusToChosenOption(World, Targets, Focus)
                                              : FindFirst(World, Targets));
        if (Next.IsValid()) {
            Focused = Next;
            Focus.Focused = World.MakeRef(Next);
            ScrollIntoView(World, Next);
        }
        Use.NavigationUsed = Use.NavigationUsed || Focused.IsValid();
    }
    if (Input.ConfirmPressed && Focused.IsValid()) {
        Activate(World, Targets, Focused, Focus, Use, true);
        Use.NavigationUsed = true;
    }
    if (Input.CancelPressed && !Targets.Open.empty()) {
        const world::EntityId Inner = Targets.Open.back();
        CloseFrom(World, Targets, Targets.Open.size() - 1u);
        Focus.Focused = World.MakeRef(Inner);
        Use.NavigationUsed = true;
    } else if (Input.CancelPressed && !Targets.Menu->CancelAction.IsEmpty()) {
        Use.Actions.push_back(UiRequestedAction{.Action = Targets.Menu->CancelAction});
        Use.NavigationUsed = true;
    }
}

f32 Along(core::Vec2 Value, usize Axis) {
    return Axis == 0u ? Value.x : Value.y;
}

// Axis 0 (x) when Entity's parent lays its children in a row, 1 (y) in a column.
usize ParentAxis(FocusWorld& World, world::EntityId Entity) {
    const auto* Parent = World.TryGet<NodeComponent>(ParentOf(World, Entity));
    const bool Row = Parent == nullptr || Parent->FlexDirection == UiFlexDirection::Row ||
        Parent->FlexDirection == UiFlexDirection::RowReverse;
    return Row ? 0u : 1u;
}

// A press starts: a Slider plays its click, a Splitter starts its drag, a DragSource waits to become a drag.
void StartHold(FocusWorld& World, world::EntityId Held, const UiInput& Input, UiInputUse& Use) {
    if (World.Has<SliderComponent>(Held)) {
        PlayClick(World, Held, Use);
    }
    if (const auto* Splitter = World.TryGet<SplitterComponent>(Held); Splitter != nullptr) {
        const world::EntityId Target = World.Resolve(Splitter->Target);
        const auto* Placed = World.TryGet<NodeRuntimeComponent>(Target);
        const auto* Own = World.TryGet<NodeRuntimeComponent>(Held);
        auto* Drag = World.TryGet<SplitterRuntimeComponent>(Held);
        if (Placed != nullptr && Own != nullptr && Drag != nullptr) {
            const usize Axis = ParentAxis(World, Held);
            const f32 Factor = std::max(World.GetResource<UiScale>().Factor, 0.001f);
            *Drag = SplitterRuntimeComponent{
                .Dragging = true,
                .StartPointerPixels = Along(Input.PointerPixels, Axis),
                .StartSizePixels = Along(Placed->SizePixels, Axis) / Factor,
                .Direction = Along(Placed->PositionPixels, Axis) < Along(Own->PositionPixels, Axis) ? 1.0f : -1.0f,
            };
        }
    }
    if (World.Has<DragSourceComponent>(Held)) {
        World.GetResource<UiDrag>() =
            UiDrag{.Source = World.MakeRef(Held), .StartPixels = Input.PointerPixels, .Dragging = false};
    }
}

// The held Button follows the pointer: a Slider's value, a Splitter's target size, a DragSource's drag.
void FollowHold(FocusWorld& World, world::EntityId Held, const UiInput& Input, UiInputUse& Use) {
    if (const auto* Slider = World.TryGet<SliderComponent>(Held); Slider != nullptr) {
        SetSliderValue(World, Held, SliderValueAt(World, Held, *Slider, Input.PointerPixels.x), Use);
    }
    const auto* Splitter = World.TryGet<SplitterComponent>(Held);
    const auto* Drag = World.TryGet<SplitterRuntimeComponent>(Held);
    if (Splitter != nullptr && Drag != nullptr && Drag->Dragging) {
        if (auto* Target = World.TryGet<NodeComponent>(World.Resolve(Splitter->Target)); Target != nullptr) {
            const usize Axis = ParentAxis(World, Held);
            const f32 Factor = std::max(World.GetResource<UiScale>().Factor, 0.001f);
            const f32 Moved = (Along(Input.PointerPixels, Axis) - Drag->StartPointerPixels) / Factor;
            const UiLength Size =
                UiLength::Px(std::max(Drag->StartSizePixels + (Drag->Direction * Moved), Splitter->MinPixels));
            (Axis == 0u ? Target->Width : Target->Height) = Size;
        }
    }
    UiDrag& Dragged = World.GetResource<UiDrag>();
    if (World.Resolve(Dragged.Source) == Held &&
        glm::length(Input.PointerPixels - Dragged.StartPixels) >= DragStartPixels) {
        Dragged.Dragging = true;
    }
}

// The topmost shown DropTarget under the pointer on the screens that take input, or nothing.
world::EntityId FindDropTarget(FocusWorld& World, const InputTargets& Targets, core::Vec2 Pointer) {
    world::EntityId Found{};
    u32 TopIndex = 0;
    World.Each<DropTargetComponent, NodeRuntimeComponent>(
        [&](world::EntityId Entity, const DropTargetComponent&, const NodeRuntimeComponent& Placed) {
            if (Placed.Shown && Contains(Placed, Pointer) && (!Found.IsValid() || Placed.StackIndex > TopIndex) &&
                Targets.Roots.contains(FindRoot(World, Entity).Pack64())) {
                Found = Entity;
                TopIndex = Placed.StackIndex;
            }
        }
    );
    return Found;
}

// The press ends: a Splitter's drag stops, a dragged DragSource drops on the DropTarget under the pointer. True when
// the release was a drag rather than a click.
bool EndHold(
    FocusWorld& World,
    const InputTargets& Targets,
    world::EntityId Held,
    const UiInput& Input,
    UiInputUse& Use
) {
    if (auto* Drag = World.TryGet<SplitterRuntimeComponent>(Held); Drag != nullptr) {
        Drag->Dragging = false;
    }
    UiDrag& Dragged = World.GetResource<UiDrag>();
    const bool WasDrag = World.Resolve(Dragged.Source) == Held && Dragged.Dragging;
    Dragged = UiDrag{};
    if (!WasDrag) {
        return false;
    }
    const world::EntityId Target = FindDropTarget(World, Targets, Input.PointerPixels);
    if (Target.IsValid()) {
        Use.Actions.push_back(MakeAction(
            World,
            Target,
            World.Get<DropTargetComponent>(Target).Action,
            0.0f,
            World.Get<DragSourceComponent>(Held).Payload
        ));
    }
    return true;
}

void FocusSystem(FocusWorld& World) {
    PLANA_PROFILE_SCOPE("ui.focus");
    const UiInput& Input = World.GetResource<UiInput>();
    InputFocus& Focus = World.GetResource<InputFocus>();
    UiInputUse& Use = World.GetResource<UiInputUse>();
    InputTargets Targets = FindInputTargets(World);
    const std::vector<world::EntityId> OpenBeforePointer = Targets.Open;
    Use.AllInputUsed = Targets.Menu != nullptr;

    UiPointer& Pointer = World.GetResource<UiPointer>();
    const bool PointerMoved =
        Input.PointerPresent && Pointer.LastPixels.has_value() && *Pointer.LastPixels != Input.PointerPixels;
    Pointer.LastPixels = Input.PointerPresent ? std::optional<core::Vec2>(Input.PointerPixels) : std::nullopt;
    if (PointerMoved) {
        const world::EntityId Focused = World.Resolve(Focus.Focused);
        const auto* Editing = Focused.IsValid() ? World.TryGet<TextInputRuntimeComponent>(Focused) : nullptr;
        if (Editing == nullptr || !Editing->Editing) {
            Focus.Focused = {};
        }
    }

    world::EntityId Held{};
    World.Each<InteractionRuntimeComponent>([&](world::EntityId Entity, const InteractionRuntimeComponent& State) {
        if (State.Value == UiInteraction::Pressed) {
            Held = Entity;
        }
    });
    if (ScrollByWheel(World, Targets, Input)) {
        Use.WheelUsed = true;
    }
    if (Input.PointerPressed && !Held.IsValid() && PressScrollBar(World, Targets, Input)) {
        Focus.Focused = {};
    }
    if (FollowScrollBar(World, Input)) {
        Use.PointerUsed = true;
        Navigate(World, Targets, Input, Focus, Use);
        World.Each<ButtonComponent, InteractionRuntimeComponent>(
            [](world::EntityId, const ButtonComponent&, InteractionRuntimeComponent& State) {
                State.Value = UiInteraction::None;
            }
        );
        return;
    }
    const world::EntityId Pointed = FindPointed(World, Targets, Input);
    if (!Input.PointerPressed) {
        FollowPointerThroughMenus(World, Targets, Pointed);
    }
    if (Input.PointerPressed && !Targets.Open.empty() && !Pointed.IsValid()) {
        Use.PointerUsed = true;
        Focus.Focused = {};
        CloseFrom(World, Targets, 0u);
    } else if (Input.PointerPressed && Pointed.IsValid()) {
        Use.PointerUsed = true;
        Held = CanFocus(World, Targets, Pointed) ? Pointed : world::EntityId{};
        Focus.Focused =
            (Held.IsValid() && World.Has<TextInputComponent>(Held)) ? World.MakeRef(Held) : world::EntityRef{};
        if (Held.IsValid()) {
            StartHold(World, Held, Input, Use);
        }
    } else if (Input.PointerPressed) {
        Focus.Focused = {};
    }
    if (Held.IsValid() && Input.PointerPresent) {
        FollowHold(World, Held, Input, Use);
    }
    if (Held.IsValid() && (Input.PointerReleased || !Input.PointerDown)) {
        Use.PointerUsed = true;
        const bool Dropped = Input.PointerReleased && EndHold(World, Targets, Held, Input, Use);
        if (Input.PointerReleased && Held == Pointed && !Dropped) {
            Activate(World, Targets, Held, Focus, Use, false);
        }
        Held = {};
    } else if (Held.IsValid()) {
        Use.PointerUsed = true;
    }

    if (Targets.Open != OpenBeforePointer) {
        Targets = FindInputTargets(World);
    }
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
        PopupComponent,
        MenuRuntimeComponent,
        TabsComponent,
        TabButtonComponent,
        TextInputComponent,
        TextInputRuntimeComponent>,
    world::Writes<PanelComponent, TextComponent>>;

// An open Menu and the TabButton of its Tabs' shown page look pressed.
bool LooksPressed(ButtonLookWorld& World, world::EntityId Entity) {
    if (const auto* Menu = World.TryGet<MenuRuntimeComponent>(Entity); Menu != nullptr && Menu->Open) {
        return true;
    }
    const auto* Tab = World.TryGet<TabButtonComponent>(Entity);
    const world::EntityId Tabs = Tab != nullptr ? FindTabs(World, Entity) : world::EntityId{};
    return Tabs.IsValid() && World.Get<TabsComponent>(Tabs).Selected == Tab->Page;
}

UiButtonState LookState(ButtonLookWorld& World, world::EntityId Entity, const ButtonComponent& Button) {
    if (Button.Disabled) {
        return UiButtonState::Disabled;
    }
    const auto* State = World.TryGet<InteractionRuntimeComponent>(Entity);
    if ((State != nullptr && State->Value == UiInteraction::Pressed) || LooksPressed(World, Entity)) {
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

// Maps each Dropdown's chosen option Button (EntityId::Pack64) to that Dropdown in one pass over the UI's Buttons.
std::unordered_map<u64, world::EntityId> FindChosenDropdownOptions(ButtonLookWorld& World) {
    struct DropdownSelection {
        world::EntityId Dropdown{};
        u32 Selected = 0;
        u32 Seen = 0;
    };
    std::unordered_map<u64, DropdownSelection> Dropdowns;
    World.Each<DropdownComponent>([&](world::EntityId Entity, const DropdownComponent& Dropdown) {
        Dropdowns.emplace(Entity.Pack64(), DropdownSelection{.Dropdown = Entity, .Selected = Dropdown.Selected});
    });
    std::unordered_map<u64, world::EntityId> Chosen;
    if (Dropdowns.empty()) {
        return Chosen;
    }
    World.Each<ButtonComponent>([&](world::EntityId Entity, const ButtonComponent&) {
        const world::EntityId Owner = FindPopupOwner(World, Entity);
        if (const auto Found = Owner.IsValid() ? Dropdowns.find(Owner.Pack64()) : Dropdowns.end();
            Found != Dropdowns.end()) {
            if (Found->second.Seen++ == Found->second.Selected) {
                Chosen.insert_or_assign(Entity.Pack64(), Found->second.Dropdown);
            }
        }
    });
    return Chosen;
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
    const std::unordered_map<u64, world::EntityId> DropdownOfChosen = FindChosenDropdownOptions(World);
    std::unordered_map<u64, const TextComponent*> ChosenText;
    if (!DropdownOfChosen.empty()) {
        World.Each<TextComponent, world::ChildOfComponent>(
            [&](world::EntityId, const TextComponent& Text, const world::ChildOfComponent& Parent) {
                const auto Found = DropdownOfChosen.find(World.Resolve(Parent.Parent).Pack64());
                if (Found != DropdownOfChosen.end()) {
                    ChosenText.try_emplace(Found->second.Pack64(), &Text);
                }
            }
        );
    }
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
