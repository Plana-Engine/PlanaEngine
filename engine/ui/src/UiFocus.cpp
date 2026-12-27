#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <tuple>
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
        UiFileOrder,
        UiScale,
        UiTime>,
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
        UiInputResult,
        UiDrag,
        UiScrollBarDrag,
        UiPointer>>;

constexpr f32 DragStartPixels = 4.0f;

world::EntityId FindPopupOwner(auto& World, world::EntityId Entity) {
    const world::EntityId Popup =
        FindSelfOrAncestor(World, world::ParentOf(World, Entity), [&World](world::EntityId At) {
            return World.template Has<PopupComponent>(At);
        });
    return world::ParentOf(World, Popup);
}

world::EntityId FindTabs(auto& World, world::EntityId Entity) {
    return FindSelfOrAncestor(World, world::ParentOf(World, Entity), [&World](world::EntityId At) {
        return World.template Has<TabsComponent>(At);
    });
}

usize ListRowIndex(auto& World, world::EntityId Entity) {
    for (world::EntityId At = Entity; At.IsValid(); At = world::ParentOf(World, At)) {
        const auto* List = World.template TryGet<UiListRuntimeComponent>(world::ParentOf(World, At));
        if (List != nullptr) {
            const auto Row = std::ranges::find(List->RowEntities, At, [&World](const world::EntityRef& Item) {
                return World.Resolve(Item);
            });
            return static_cast<usize>(Row - List->RowEntities.begin());
        }
    }
    return 0;
}

// The order they are shown in: by their row in a UiList, or by their place in the screen file.
void SortAsShown(auto& World, std::vector<world::EntityId>& Options) {
    const std::unordered_map<u64, usize>& FilePlaces = World.template GetResource<UiFileOrder>().PlaceOf;
    std::ranges::stable_sort(Options, {}, [&](world::EntityId Option) {
        const auto Place = FilePlaces.find(Option.Pack64());
        return std::pair(ListRowIndex(World, Option), Place != FilePlaces.end() ? Place->second : usize{0});
    });
}

template <typename WorldType>
std::vector<world::EntityId> FindPopupOptions(WorldType& World, world::EntityId Owner) {
    std::vector<world::EntityId> Options;
    World.template Each<ButtonComponent>([&](world::EntityId Entity, const ButtonComponent&) {
        if (FindPopupOwner(World, Entity) == Owner) {
            Options.push_back(Entity);
        }
    });
    SortAsShown(World, Options);
    return Options;
}

struct InputTargets {
    const UiScreenLayer* ModalScreen = nullptr;
    std::unordered_set<u64> Roots;
    std::unordered_set<u64> Buttons;
    std::vector<world::EntityId> OpenPopupChain;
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

void CloseFrom(FocusWorld& World, InputTargets& Targets, usize First) {
    while (Targets.OpenPopupChain.size() > First) {
        SetOpen(World, Targets.OpenPopupChain.back(), false);
        Targets.OpenPopupChain.pop_back();
    }
}

usize Depth(FocusWorld& World, world::EntityId Entity) {
    usize Count = 0;
    for (world::EntityId At = world::ParentOf(World, Entity); At.IsValid(); At = world::ParentOf(World, At)) {
        ++Count;
    }
    return Count;
}

world::EntityId FindRoot(FocusWorld& World, world::EntityId Entity) {
    world::EntityId Root = Entity;
    for (world::EntityId At = Entity; At.IsValid(); At = world::ParentOf(World, At)) {
        Root = At;
    }
    return Root;
}

struct Topmost {
    world::EntityId Entity{};
    u32 StackIndex = 0;

    void Offer(world::EntityId Other, const NodeRuntimeComponent& Placed) {
        if (!Entity.IsValid() || Placed.StackIndex > StackIndex) {
            Entity = Other;
            StackIndex = Placed.StackIndex;
        }
    }
};

void CollectActiveLayerButtons(FocusWorld& World, InputTargets& Targets) {
    const std::vector<UiScreenLayer>& Layers = World.GetResource<UiScreens>().Layers;
    usize FirstLayer = 0;
    for (usize Layer = Layers.size(); Layer > 0; --Layer) {
        if (Layers[Layer - 1].InputMode == UiInputMode::Menu) {
            Targets.ModalScreen = &Layers[Layer - 1];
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
}

void ResolveOpenPopupChain(FocusWorld& World, InputTargets& Targets) {
    std::vector<world::EntityId> Opened;
    const auto Collect = [&](world::EntityId Entity, bool Open) {
        if (!Open) {
            return;
        }
        const auto* Button = World.TryGet<ButtonComponent>(Entity);
        const auto* Placed = World.TryGet<NodeRuntimeComponent>(Entity);
        const bool Usable = Targets.Buttons.contains(Entity.Pack64()) && Button != nullptr && !Button->Disabled &&
            Placed != nullptr && Placed->Shown;
        if (Usable) {
            Opened.push_back(Entity);
        } else {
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
        if (Targets.OpenPopupChain.empty() || FindPopupOwner(World, Owner) == Targets.OpenPopupChain.back()) {
            Targets.OpenPopupChain.push_back(Owner);
        } else {
            SetOpen(World, Owner, false);
        }
    }
}

void RestrictButtonsToPopupChain(FocusWorld& World, InputTargets& Targets) {
    if (Targets.OpenPopupChain.empty()) {
        return;
    }
    std::unordered_set<u64> Usable;
    for (const world::EntityId Owner : Targets.OpenPopupChain) {
        Usable.insert(Owner.Pack64());
        for (const world::EntityId Option : FindPopupOptions(World, Owner)) {
            Usable.insert(Option.Pack64());
        }
    }
    const world::EntityId Outer = Targets.OpenPopupChain.front();
    if (World.Has<MenuComponent>(Outer)) {
        World.Each<MenuComponent>([&](world::EntityId Entity, const MenuComponent&) {
            if (Targets.Buttons.contains(Entity.Pack64()) &&
                world::ParentOf(World, Entity) == world::ParentOf(World, Outer)) {
                Usable.insert(Entity.Pack64());
            }
        });
    }
    Targets.Buttons = std::move(Usable);
    if (World.Has<DropdownComponent>(Targets.OpenPopupChain.back())) {
        Targets.OpenDropdown = Targets.OpenPopupChain.back();
        Targets.Options = FindPopupOptions(World, Targets.OpenDropdown);
    }
}

InputTargets UpdateInputTargets(FocusWorld& World) {
    InputTargets Targets;
    CollectActiveLayerButtons(World, Targets);
    ResolveOpenPopupChain(World, Targets);
    RestrictButtonsToPopupChain(World, Targets);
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

bool IsCoveredBy(FocusWorld& World, world::EntityId Scroller, world::EntityId Pointed) {
    if (!Pointed.IsValid() ||
        World.Get<NodeRuntimeComponent>(Pointed).StackIndex < World.Get<NodeRuntimeComponent>(Scroller).StackIndex) {
        return false;
    }
    for (world::EntityId At = Pointed; At.IsValid(); At = world::ParentOf(World, At)) {
        if (At == Scroller) {
            return false;
        }
    }
    return true;
}

bool ScrollByWheel(
    FocusWorld& World,
    const InputTargets& Targets,
    const UiInput& Input,
    world::EntityId PointedButton
) {
    constexpr f32 WheelStepPixels = 96.0f;
    if (!Input.PointerPresent || Input.WheelSteps == 0.0f) {
        return false;
    }
    Topmost Under;
    World.Each<ScrollPositionComponent, NodeComponent, NodeRuntimeComponent>([&](world::EntityId Entity,
                                                                                 const ScrollPositionComponent&,
                                                                                 const NodeComponent& Style,
                                                                                 const NodeRuntimeComponent& Placed) {
        if (Scrolls(Style) && Placed.Shown && Contains(Placed, Input.PointerPixels) &&
            Targets.Roots.contains(FindRoot(World, Entity).Pack64())) {
            Under.Offer(Entity, Placed);
        }
    });
    if (!Under.Entity.IsValid() || IsCoveredBy(World, Under.Entity, PointedButton)) {
        return false;
    }
    ScrollBy(World, Under.Entity, -Input.WheelSteps * WheelStepPixels);
    return true;
}

std::optional<ScrollBarPlace> FindScrollBar(FocusWorld& World, world::EntityId Entity) {
    const auto* Scroll = World.TryGet<ScrollPositionComponent>(Entity);
    const auto* Placed = World.TryGet<NodeRuntimeComponent>(Entity);
    const UiScrollBarStyle* Style =
        Scroll != nullptr ? World.GetResource<UiStyles>().FindScrollBar(Scroll->Bar) : nullptr;
    if (Placed == nullptr || Style == nullptr) {
        return std::nullopt;
    }
    return PlaceScrollBar(*Placed, *Style, PixelsPerReferencePixel(World));
}

bool IsOnTrack(const ScrollBarPlace& Bar, core::Vec2 Point) {
    const core::Vec2 Offset = Point - Bar.TrackMin;
    return Offset.x >= 0.0f && Offset.y >= 0.0f && Offset.x <= Bar.TrackSize.x && Offset.y <= Bar.TrackSize.y;
}

bool PressScrollBar(
    FocusWorld& World,
    const InputTargets& Targets,
    const UiInput& Input,
    world::EntityId PointedButton
) {
    if (!Input.PointerPresent) {
        return false;
    }
    Topmost Pressed;
    World.Each<ScrollPositionComponent, NodeComponent, NodeRuntimeComponent>([&](world::EntityId Entity,
                                                                                 const ScrollPositionComponent&,
                                                                                 const NodeComponent& Style,
                                                                                 const NodeRuntimeComponent& Placed) {
        if (!Scrolls(Style) || !Placed.Shown || !Targets.Roots.contains(FindRoot(World, Entity).Pack64())) {
            return;
        }
        if (const std::optional<ScrollBarPlace> Bar = FindScrollBar(World, Entity);
            Bar.has_value() && IsOnTrack(*Bar, Input.PointerPixels)) {
            Pressed.Offer(Entity, Placed);
        }
    });
    const std::optional<ScrollBarPlace> Bar = FindScrollBar(World, Pressed.Entity);
    if (!Bar.has_value() || IsCoveredBy(World, Pressed.Entity, PointedButton)) {
        return false;
    }
    const f32 OnThumb = Input.PointerPixels.y - Bar->ThumbMin.y;
    const bool HitThumb = OnThumb >= 0.0f && OnThumb <= Bar->ThumbSize.y;
    World.GetResource<UiScrollBarDrag>() = UiScrollBarDrag{
        .Node = World.MakeRef(Pressed.Entity),
        .GrabPixels = HitThumb ? OnThumb : Bar->ThumbSize.y * 0.5f,
    };
    return true;
}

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
    const std::optional<ScrollBarPlace> Bar = FindScrollBar(World, Node);
    if (!Bar.has_value() || !Input.PointerPresent) {
        return true;
    }
    const f32 ThumbTop = Input.PointerPixels.y - Drag.GrabPixels - Bar->TrackMin.y;
    const f32 Fraction = Bar->TravelPixels > 0.0f ? std::clamp(ThumbTop / Bar->TravelPixels, 0.0f, 1.0f) : 0.0f;
    World.Get<ScrollPositionComponent>(Node).OffsetPixels.y =
        Fraction * Bar->ReachPixels / PixelsPerReferencePixel(World);
    return true;
}

world::EntityId FindPointed(FocusWorld& World, const InputTargets& Targets, const UiInput& Input) {
    Topmost Pointed;
    if (Input.PointerPresent) {
        World.Each<ButtonComponent, NodeRuntimeComponent>([&](world::EntityId Entity,
                                                              const ButtonComponent&,
                                                              const NodeRuntimeComponent& Placed) {
            if (Placed.Shown && Contains(Placed, Input.PointerPixels) && Targets.Buttons.contains(Entity.Pack64())) {
                Pointed.Offer(Entity, Placed);
            }
        });
    }
    return Pointed.Entity;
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
            const bool Earlier = std::tie(Position.y, Position.x) < std::tie(FirstPosition.y, FirstPosition.x);
            if (CanFocus(World, Targets, Entity) && (!First.IsValid() || Earlier)) {
                First = Entity;
                FirstPosition = Position;
            }
        }
    );
    return First;
}

void AskAction(
    FocusWorld& World,
    world::EntityId Button,
    core::UiControlValue Value,
    UiInputResult& Use,
    std::string Text = {}
) {
    if (const auto* Action = World.TryGet<UiActionComponent>(Button); Action != nullptr) {
        Use.Actions.push_back(MakeAction(World, Button, Action->Name, Value, std::move(Text)));
    }
}

void PlayClick(FocusWorld& World, world::EntityId Button, UiInputResult& Use) {
    const auto* Look = World.TryGet<ButtonComponent>(Button);
    const UiButtonStyle* Style = Look != nullptr ? World.GetResource<UiStyles>().FindButton(Look->Style) : nullptr;
    if (Style != nullptr && Style->ClickSound.IsSet()) {
        Use.Sounds.push_back(Style->ClickSound);
    }
}

void OpenPopupOf(FocusWorld& World, InputTargets& Targets, world::EntityId Owner) {
    const world::EntityId Holder = FindPopupOwner(World, Owner);
    const auto Kept = std::ranges::find(Targets.OpenPopupChain, Holder);
    CloseFrom(
        World,
        Targets,
        Kept == Targets.OpenPopupChain.end() ? 0u : static_cast<usize>(Kept - Targets.OpenPopupChain.begin()) + 1u
    );
    SetOpen(World, Owner, true);
    Targets.OpenPopupChain.push_back(Owner);
}

void ClosePopupOf(FocusWorld& World, InputTargets& Targets, world::EntityId Owner) {
    if (const auto Found = std::ranges::find(Targets.OpenPopupChain, Owner); Found != Targets.OpenPopupChain.end()) {
        CloseFrom(World, Targets, static_cast<usize>(Found - Targets.OpenPopupChain.begin()));
    }
}

// The pointer crosses the rows beside an open submenu on its way into it.
bool HeadsForSubmenu(FocusWorld& World, const InputTargets& Targets, usize SubmenuAt) {
    const UiPointer& Pointer = World.GetResource<UiPointer>();
    if (SubmenuAt >= Targets.OpenPopupChain.size() || !Pointer.LastPixels.has_value()) {
        return false;
    }
    const world::EntityId Submenu = Targets.OpenPopupChain[SubmenuAt];
    bool Heads = false;
    World.Each<PopupComponent, world::ChildOfComponent, NodeRuntimeComponent>([&](world::EntityId,
                                                                                  const PopupComponent&,
                                                                                  const world::ChildOfComponent& Parent,
                                                                                  const NodeRuntimeComponent& Placed) {
        if (World.Resolve(Parent.Parent) != Submenu) {
            return;
        }
        const f32 Side = Pointer.LastPixels->x < Placed.PositionPixels.x ? 1.0f : -1.0f;
        const f32 Toward = Pointer.MovedPixels.x * Side;
        Heads = Toward > 0.0f && std::abs(Pointer.MovedPixels.y) <= 2.0f * Toward;
    });
    return Heads;
}

void FollowPointerThroughMenus(FocusWorld& World, InputTargets& Targets, world::EntityId Pointed) {
    if (Targets.OpenPopupChain.empty() || !Pointed.IsValid() ||
        !World.Has<MenuComponent>(Targets.OpenPopupChain.front())) {
        return;
    }
    const world::EntityId Holder = FindPopupOwner(World, Pointed);
    const auto Inside = std::ranges::find(Targets.OpenPopupChain, Holder);
    if (Inside != Targets.OpenPopupChain.end() &&
        HeadsForSubmenu(World, Targets, static_cast<usize>(Inside - Targets.OpenPopupChain.begin()) + 1u)) {
        return;
    }
    if (World.Has<MenuComponent>(Pointed) && !IsOpen(World, Pointed)) {
        if (Inside != Targets.OpenPopupChain.end() ||
            world::ParentOf(World, Pointed) == world::ParentOf(World, Targets.OpenPopupChain.front())) {
            OpenPopupOf(World, Targets, Pointed);
        }
    } else if (Inside != Targets.OpenPopupChain.end() && !World.Has<MenuComponent>(Pointed)) {
        CloseFrom(World, Targets, static_cast<usize>(Inside - Targets.OpenPopupChain.begin()) + 1u);
    }
}

void SelectTab(FocusWorld& World, world::EntityId Button, UiInputResult& Use) {
    const world::EntityId Tabs = FindTabs(World, Button);
    const core::StringId Page = World.Get<TabButtonComponent>(Button).Page;
    if (Tabs.IsValid()) {
        World.Get<TabsComponent>(Tabs).Selected = Page;
    }
    AskAction(World, Button, {}, Use, std::string(Page.GetText()));
}

world::EntityId TakeFocusToChosenOption(FocusWorld& World, const InputTargets& Targets, InputFocus& Focus) {
    const u32 Selected = World.Get<DropdownComponent>(Targets.OpenDropdown).Selected;
    if (Selected >= Targets.Options.size() || !CanFocus(World, Targets, Targets.Options[Selected])) {
        return {};
    }
    Focus.Focused = World.MakeRef(Targets.Options[Selected]);
    return Targets.Options[Selected];
}

void ChooseOption(
    FocusWorld& World,
    InputTargets& Targets,
    u32 Index,
    InputFocus& Focus,
    UiInputResult& Use,
    bool KeepFocus
) {
    const world::EntityId Dropdown = Targets.OpenDropdown;
    World.Get<DropdownComponent>(Dropdown).Selected = Index;
    AskAction(World, Dropdown, {.Option = Index}, Use);
    ClosePopupOf(World, Targets, Dropdown);
    if (KeepFocus) {
        Focus.Focused = World.MakeRef(Dropdown);
    }
}

void Activate(
    FocusWorld& World,
    InputTargets& Targets,
    world::EntityId Button,
    InputFocus& Focus,
    UiInputResult& Use,
    bool KeepFocus
) {
    if (World.Has<SliderComponent>(Button) || World.Has<TextInputComponent>(Button) ||
        World.Has<SplitterComponent>(Button)) {
        return;
    }
    const bool InMenuPopup = !Targets.OpenPopupChain.empty() &&
        World.Has<MenuComponent>(Targets.OpenPopupChain.front()) && FindPopupOwner(World, Button).IsValid();
    const bool IsSubmenu = InMenuPopup && World.Has<MenuComponent>(Button);
    const auto Option = std::ranges::find(Targets.Options, Button);
    if (Option != Targets.Options.end()) {
        ChooseOption(World, Targets, static_cast<u32>(Option - Targets.Options.begin()), Focus, Use, KeepFocus);
    } else if (IsSubmenu) {
        OpenPopupOf(World, Targets, Button);
    } else if (World.Has<DropdownComponent>(Button) || World.Has<MenuComponent>(Button)) {
        if (IsOpen(World, Button)) {
            ClosePopupOf(World, Targets, Button);
        } else {
            OpenPopupOf(World, Targets, Button);
        }
    } else if (World.Has<TabButtonComponent>(Button)) {
        SelectTab(World, Button, Use);
    } else if (auto* Checkbox = World.TryGet<CheckboxComponent>(Button); Checkbox != nullptr) {
        Checkbox->Checked = !Checkbox->Checked;
        AskAction(World, Button, {.Checked = Checkbox->Checked}, Use);
    } else {
        AskAction(World, Button, {}, Use);
    }
    if (InMenuPopup && !IsSubmenu && !World.Has<DropdownComponent>(Button)) {
        const world::EntityId Outer = Targets.OpenPopupChain.front();
        CloseFrom(World, Targets, 0u);
        if (KeepFocus) {
            Focus.Focused = World.MakeRef(Outer);
        }
    }
    PlayClick(World, Button, Use);
}

bool SetSliderValue(FocusWorld& World, world::EntityId Entity, f32 Asked, UiInputResult& Use) {
    auto* Slider = World.TryGet<SliderComponent>(Entity);
    if (Slider == nullptr) {
        return false;
    }
    const f32 Next = Slider->Clamp(Asked);
    if (Next == Slider->Value) {
        return false;
    }
    Slider->Value = Next;
    AskAction(World, Entity, {.Slider = Next}, Use);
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

// How far the pointer goes for the whole of an endless slider, however wide that is drawn.
constexpr f32 EndlessTravelUnits = 200.0f;

// Taken by its thumb, a slider moves only with the pointer; elsewhere the thumb jumps to it.
f32 FindThumbOffset(FocusWorld& World, world::EntityId Entity, const SliderComponent& Slider, f32 PointerX) {
    const UiSliderStyle* Style = World.GetResource<UiStyles>().FindSlider(Slider.Style);
    const auto* Placed = World.TryGet<NodeRuntimeComponent>(Entity);
    if (Style == nullptr || Placed == nullptr) {
        return 0.0f;
    }
    const SliderTrack Track = PlaceSliderTrack(*Placed, *Style, World.GetResource<UiScale>().Factor);
    const f32 Offset = PointerX - (Track.TravelStart.x + (Slider.Fraction() * Track.TravelPixels));
    return std::abs(Offset) <= 0.5f * Track.ThumbSize.x ? Offset : 0.0f;
}

bool StepSlider(FocusWorld& World, world::EntityId Entity, const UiInput& Input, UiInputResult& Use) {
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

bool IsEditing(FocusWorld& World, world::EntityId Entity) {
    const auto* Editing = World.TryGet<TextInputRuntimeComponent>(Entity);
    return Editing != nullptr && Editing->Editing;
}

// A menu screen, and an open menu or dropdown list on any screen.
bool TakesNavigation(const InputTargets& Targets) {
    return Targets.ModalScreen != nullptr || !Targets.OpenPopupChain.empty();
}

// The focused button, after focus left a button that can no longer have it or moved into a dropdown that opened.
world::EntityId UpdateFocused(FocusWorld& World, const InputTargets& Targets, InputFocus& Focus) {
    const world::EntityId Focused = World.Resolve(Focus.Focused);
    const bool NavigationWorks = TakesNavigation(Targets);
    if (NavigationWorks && Targets.OpenDropdown.IsValid() && Focused == Targets.OpenDropdown) {
        return TakeFocusToChosenOption(World, Targets, Focus);
    }
    if (CanFocus(World, Targets, Focused) && (NavigationWorks || World.Has<TextInputComponent>(Focused))) {
        return Focused;
    }
    Focus.Focused = {};
    return {};
}

world::EntityId FindFirstOption(FocusWorld& World, const InputTargets& Targets) {
    const std::vector<world::EntityId> Options = FindPopupOptions(World, Targets.OpenPopupChain.back());
    const auto First = std::ranges::find_if(Options, [&](world::EntityId Option) {
        return CanFocus(World, Targets, Option);
    });
    return First != Options.end() ? *First : world::EntityId{};
}

world::EntityId MoveFocus(
    FocusWorld& World,
    const InputTargets& Targets,
    world::EntityId Focused,
    core::Vec2 Direction,
    InputFocus& Focus
) {
    world::EntityId Next{};
    if (Focused.IsValid()) {
        Next = FindNeighbor(World, Targets, Focused, Direction);
    } else if (Targets.OpenDropdown.IsValid()) {
        Next = TakeFocusToChosenOption(World, Targets, Focus);
    } else if (!Targets.OpenPopupChain.empty()) {
        Next = FindFirstOption(World, Targets);
    } else {
        Next = FindFirst(World, Targets);
    }
    if (!Next.IsValid()) {
        return Focused;
    }
    Focus.Focused = World.MakeRef(Next);
    ScrollIntoView(World, Next);
    return Next;
}

bool Cancel(FocusWorld& World, InputTargets& Targets, InputFocus& Focus, UiInputResult& Use) {
    if (!Targets.OpenPopupChain.empty()) {
        const world::EntityId Inner = Targets.OpenPopupChain.back();
        CloseFrom(World, Targets, Targets.OpenPopupChain.size() - 1u);
        Focus.Focused = World.MakeRef(Inner);
        return true;
    }
    if (Targets.ModalScreen != nullptr && !Targets.ModalScreen->CancelAction.IsEmpty()) {
        Use.Actions.push_back(UiRequestedAction{.Action = Targets.ModalScreen->CancelAction});
        return true;
    }
    return false;
}

void Navigate(FocusWorld& World, InputTargets& Targets, const UiInput& Input, InputFocus& Focus, UiInputResult& Use) {
    world::EntityId Focused = UpdateFocused(World, Targets, Focus);
    if (!TakesNavigation(Targets) || IsEditing(World, Focused)) {
        return;
    }
    if (Focused.IsValid() && StepSlider(World, Focused, Input, Use)) {
        Use.NavigationUsed = true;
    } else if (const std::optional<core::Vec2> Direction = NavigationDirection(Input); Direction.has_value()) {
        Focused = MoveFocus(World, Targets, Focused, *Direction, Focus);
        Use.NavigationUsed = Use.NavigationUsed || Focused.IsValid();
    } else if (Input.GamepadInUse && !Focused.IsValid()) {
        if (const world::EntityId First = FindFirst(World, Targets); First.IsValid()) {
            Focused = First;
            Focus.Focused = World.MakeRef(First);
        }
    }
    if (Input.ConfirmPressed && Focused.IsValid()) {
        Activate(World, Targets, Focused, Focus, Use, /*KeepFocus=*/true);
        Use.NavigationUsed = true;
    }
    if (Input.CancelPressed && Cancel(World, Targets, Focus, Use)) {
        Use.NavigationUsed = true;
    }
}

f32 Along(core::Vec2 Value, usize Axis) {
    return Axis == 0u ? Value.x : Value.y;
}

usize ParentAxis(FocusWorld& World, world::EntityId Entity) {
    const auto* Parent = World.TryGet<NodeComponent>(world::ParentOf(World, Entity));
    const bool Row = Parent == nullptr || Parent->FlexDirection == UiFlexDirection::Row ||
        Parent->FlexDirection == UiFlexDirection::RowReverse;
    return Row ? 0u : 1u;
}

// How much the node on the other side of the splitter can still give away.
f32 FindRoomBeside(FocusWorld& World, world::EntityId Splitter, world::EntityId Target, usize Axis) {
    constexpr f32 SmallestNeighborPixels = 160.0f;
    const f32 Own = Along(World.Get<NodeRuntimeComponent>(Splitter).PositionPixels, Axis);
    const bool TargetIsBefore = Along(World.Get<NodeRuntimeComponent>(Target).PositionPixels, Axis) < Own;
    const world::EntityId Parent = world::ParentOf(World, Splitter);
    f32 NearestPixels = std::numeric_limits<f32>::max();
    f32 Room = std::numeric_limits<f32>::max();
    World.Each<NodeRuntimeComponent>([&](world::EntityId Entity, const NodeRuntimeComponent& Placed) {
        const f32 Away = Along(Placed.PositionPixels, Axis) - Own;
        if (Entity == Splitter || !Placed.Shown || (Away > 0.0f) != TargetIsBefore || std::abs(Away) >= NearestPixels ||
            world::ParentOf(World, Entity) != Parent) {
            return;
        }
        NearestPixels = std::abs(Away);
        Room =
            std::max((Along(Placed.SizePixels, Axis) / PixelsPerReferencePixel(World)) - SmallestNeighborPixels, 0.0f);
    });
    return Room;
}

void StartSplitterDrag(FocusWorld& World, world::EntityId Splitter, core::Vec2 PointerPixels) {
    const world::EntityId Target = World.Resolve(World.Get<SplitterComponent>(Splitter).Target);
    const auto* Placed = World.TryGet<NodeRuntimeComponent>(Target);
    const auto* Own = World.TryGet<NodeRuntimeComponent>(Splitter);
    auto* Drag = World.TryGet<SplitterRuntimeComponent>(Splitter);
    if (Placed == nullptr || Own == nullptr || Drag == nullptr) {
        return;
    }
    const usize Axis = ParentAxis(World, Splitter);
    *Drag = SplitterRuntimeComponent{
        .Dragging = true,
        .StartPointerPixels = Along(PointerPixels, Axis),
        .StartSizeReferencePixels = Along(Placed->SizePixels, Axis) / PixelsPerReferencePixel(World),
        .Direction = Along(Placed->PositionPixels, Axis) < Along(Own->PositionPixels, Axis) ? 1.0f : -1.0f,
    };
    Drag->LargestReferencePixels = Drag->StartSizeReferencePixels + FindRoomBeside(World, Splitter, Target, Axis);
}

void FollowSplitterDrag(FocusWorld& World, world::EntityId Splitter, core::Vec2 PointerPixels) {
    const auto& Drag = World.Get<SplitterRuntimeComponent>(Splitter);
    const auto& Limits = World.Get<SplitterComponent>(Splitter);
    auto* Target = World.TryGet<NodeComponent>(World.Resolve(Limits.Target));
    if (!Drag.Dragging || Target == nullptr) {
        return;
    }
    const usize Axis = ParentAxis(World, Splitter);
    const f32 Moved = (Along(PointerPixels, Axis) - Drag.StartPointerPixels) / PixelsPerReferencePixel(World);
    UiLength& Size = Axis == 0u ? Target->Width : Target->Height;
    const f32 Asked = std::min(Drag.StartSizeReferencePixels + (Drag.Direction * Moved), Drag.LargestReferencePixels);
    Size = UiLength::Px(std::max(Asked, Limits.MinPixels));
}

void StartHold(FocusWorld& World, world::EntityId Held, const UiInput& Input, UiInputResult& Use) {
    if (const auto* Slider = World.TryGet<SliderComponent>(Held); Slider != nullptr) {
        World.GetResource<UiPointer>().ThumbOffsetPixels =
            Slider->Endless ? Input.PointerPixels.x : FindThumbOffset(World, Held, *Slider, Input.PointerPixels.x);
        PlayClick(World, Held, Use);
    }
    if (World.Has<SplitterComponent>(Held)) {
        StartSplitterDrag(World, Held, Input.PointerPixels);
    }
    if (World.Has<DragSourceComponent>(Held)) {
        World.GetResource<UiDrag>() =
            UiDrag{.Source = World.MakeRef(Held), .StartPixels = Input.PointerPixels, .Dragging = false};
    }
}

void FollowHold(FocusWorld& World, world::EntityId Held, const UiInput& Input, UiInputResult& Use) {
    if (const auto* Slider = World.TryGet<SliderComponent>(Held); Slider != nullptr) {
        const f32 ThumbX = Input.PointerPixels.x - World.GetResource<UiPointer>().ThumbOffsetPixels;
        const f32 Middle = 0.5f * (Slider->Min + Slider->Max);
        const f32 PerPixel = (Slider->Max - Slider->Min) / (EndlessTravelUnits * PixelsPerReferencePixel(World));
        SetSliderValue(
            World,
            Held,
            Slider->Endless ? Middle + (ThumbX * PerPixel) : SliderValueAt(World, Held, *Slider, ThumbX),
            Use
        );
    }
    if (World.Has<SplitterComponent>(Held) && World.Has<SplitterRuntimeComponent>(Held)) {
        FollowSplitterDrag(World, Held, Input.PointerPixels);
    }
    UiDrag& Dragged = World.GetResource<UiDrag>();
    if (World.Resolve(Dragged.Source) == Held &&
        glm::length(Input.PointerPixels - Dragged.StartPixels) >= DragStartPixels) {
        Dragged.Dragging = true;
    }
}

world::EntityId FindDropTarget(FocusWorld& World, const InputTargets& Targets, core::Vec2 Pointer) {
    Topmost Found;
    World.Each<DropTargetComponent, NodeRuntimeComponent>(
        [&](world::EntityId Entity, const DropTargetComponent&, const NodeRuntimeComponent& Placed) {
            if (Placed.Shown && Contains(Placed, Pointer) && Targets.Roots.contains(FindRoot(World, Entity).Pack64())) {
                Found.Offer(Entity, Placed);
            }
        }
    );
    return Found.Entity;
}

// Lets go of what is held, without a click or a drop. Returns whether it was being dragged.
bool StopHold(FocusWorld& World, world::EntityId Held) {
    if (auto* Drag = World.TryGet<SplitterRuntimeComponent>(Held); Drag != nullptr) {
        Drag->Dragging = false;
    }
    const UiDrag Dragged = std::exchange(World.GetResource<UiDrag>(), UiDrag{});
    return World.Resolve(Dragged.Source) == Held && Dragged.Dragging;
}

bool EndHold(
    FocusWorld& World,
    const InputTargets& Targets,
    world::EntityId Held,
    const UiInput& Input,
    UiInputResult& Use
) {
    if (!StopHold(World, Held)) {
        return false;
    }
    const world::EntityId Target = FindDropTarget(World, Targets, Input.PointerPixels);
    if (Target.IsValid()) {
        Use.Actions.push_back(MakeAction(
            World,
            Target,
            World.Get<DropTargetComponent>(Target).Action,
            {},
            World.Get<DragSourceComponent>(Held).Payload
        ));
    }
    return true;
}

void ClearFocusWhenPointerMoves(FocusWorld& World, const UiInput& Input, InputFocus& Focus) {
    UiPointer& Pointer = World.GetResource<UiPointer>();
    const core::Vec2 FromPixels = Pointer.LastPixels.value_or(Input.PointerPixels);
    const bool Moved = Input.PointerPresent && FromPixels != Input.PointerPixels;
    Pointer.MovedPixels = Moved ? Input.PointerPixels - FromPixels : core::Vec2{0.0f, 0.0f};
    Pointer.LastPixels = Input.PointerPresent ? std::optional(Input.PointerPixels) : std::nullopt;
    Pointer.Moved = Moved;
    if (Moved && !IsEditing(World, World.Resolve(Focus.Focused))) {
        Focus.Focused = {};
    }
}

world::EntityId FindHeld(FocusWorld& World) {
    world::EntityId Held{};
    World.Each<InteractionRuntimeComponent>([&](world::EntityId Entity, const InteractionRuntimeComponent& State) {
        if (State.Value == UiInteraction::Pressed) {
            Held = Entity;
        }
    });
    return Held;
}

// Returns the button that the press holds.
world::EntityId PressPointer(
    FocusWorld& World,
    InputTargets& Targets,
    world::EntityId Pointed,
    const UiInput& Input,
    InputFocus& Focus,
    UiInputResult& Use
) {
    Focus.Focused = {};
    Use.PointerUsed = Pointed.IsValid() || !Targets.OpenPopupChain.empty();
    if (!Pointed.IsValid()) {
        CloseFrom(World, Targets, 0u);
    }
    if (!CanFocus(World, Targets, Pointed)) {
        return {};
    }
    if (World.Has<TextInputComponent>(Pointed)) {
        Focus.Focused = World.MakeRef(Pointed);
    }
    StartHold(World, Pointed, Input, Use);
    if (World.Has<MenuComponent>(Pointed)) {
        Activate(World, Targets, Pointed, Focus, Use, /*KeepFocus=*/false);
    }
    return Pointed;
}

// What a click on the row takes, wherever on the row it lands: the part of it that can be dragged.
[[nodiscard]] world::EntityId FindRowControl(FocusWorld& World, world::EntityId Pointed) {
    const world::EntityId Row = FindSelfOrAncestor(World, Pointed, [&World](world::EntityId At) {
        return World.Has<UiListRuntimeComponent>(world::ParentOf(World, At));
    });
    world::EntityId Control = Pointed;
    World.Each<DragSourceComponent>([&](world::EntityId Entity, const DragSourceComponent&) {
        const world::EntityId Owner = FindSelfOrAncestor(World, Entity, [Row](world::EntityId At) {
            return At == Row;
        });
        if (Owner.IsValid()) {
            Control = Entity;
        }
    });
    return Control;
}

// The right button takes the row as a click does and opens the menu that is meant for it.
void OpenRowMenu(
    FocusWorld& World,
    InputTargets& Targets,
    world::EntityId Pointed,
    const UiInput& Input,
    InputFocus& Focus,
    UiInputResult& Use
) {
    CloseFrom(World, Targets, 0u);
    if (!CanFocus(World, Targets, Pointed) || !FindListRow(World, Pointed).has_value()) {
        return;
    }
    world::EntityId Menu{};
    World.Each<MenuComponent>([&](world::EntityId Entity, const MenuComponent& Kind) {
        const world::EntityId Region = world::ParentOf(World, Entity);
        const world::EntityId Shared = FindSelfOrAncestor(World, Pointed, [Region](world::EntityId At) {
            return At == Region;
        });
        if (Kind.AtPointer && Shared.IsValid()) {
            Menu = Entity;
        }
    });
    if (!Menu.IsValid()) {
        return;
    }
    Use.PointerUsed = true;
    Activate(World, Targets, FindRowControl(World, Pointed), Focus, Use, /*KeepFocus=*/false);
    const auto& Region = World.Get<NodeRuntimeComponent>(world::ParentOf(World, Menu));
    const core::Vec2 Place = (Input.PointerPixels - Region.PositionPixels) / PixelsPerReferencePixel(World);
    auto& Node = World.Get<NodeComponent>(Menu);
    Node.Left = UiLength::Px(Place.x);
    Node.Top = UiLength::Px(Place.y);
    OpenPopupOf(World, Targets, Menu);
}

void ReleasePointer(
    FocusWorld& World,
    InputTargets& Targets,
    world::EntityId Held,
    world::EntityId Pointed,
    const UiInput& Input,
    InputFocus& Focus,
    UiInputResult& Use
) {
    const bool Dropped = EndHold(World, Targets, Held, Input, Use);
    if (World.Has<MenuComponent>(Held)) {
        // The press opened the menu; letting go over one of its rows picks that row.
        if (Pointed != Held && CanFocus(World, Targets, Pointed) && FindPopupOwner(World, Pointed).IsValid()) {
            Activate(World, Targets, Pointed, Focus, Use, /*KeepFocus=*/false);
        }
    } else if (Held == Pointed && !Dropped) {
        Activate(World, Targets, Held, Focus, Use, /*KeepFocus=*/false);
    }
}

// Returns the button that is still held after this frame's pointer input.
world::EntityId FollowPointer(
    FocusWorld& World,
    InputTargets& Targets,
    world::EntityId Held,
    world::EntityId Pointed,
    const UiInput& Input,
    InputFocus& Focus,
    UiInputResult& Use
) {
    if (Input.MenuPressed && !Held.IsValid()) {
        OpenRowMenu(World, Targets, Pointed, Input, Focus, Use);
    } else if (Input.PointerPressed) {
        Held = PressPointer(World, Targets, Pointed, Input, Focus, Use);
    } else if (World.GetResource<UiPointer>().Moved) {
        // A pointer at rest leaves the menus to the keys.
        FollowPointerThroughMenus(World, Targets, Pointed);
    }
    if (!Held.IsValid()) {
        return {};
    }
    Use.PointerUsed = true;
    if (Input.CancelPressed && StopHold(World, Held)) {
        Use.NavigationUsed = true;
        return {};
    }
    if (Input.PointerPresent) {
        FollowHold(World, Held, Input, Use);
    }
    if (Input.PointerReleased) {
        ReleasePointer(World, Targets, Held, Pointed, Input, Focus, Use);
    } else if (!Input.PointerDown) {
        StopHold(World, Held);
    }
    // A tap that began and ended in this frame shows as pressed for the frame, so whoever looks at it sees it.
    return (Input.PointerDown && !Input.PointerReleased) || Input.PointerPressed ? Held : world::EntityId{};
}

void WriteInteractions(FocusWorld& World, world::EntityId Held, world::EntityId Pointed) {
    const f32 PassedSec = static_cast<f32>(std::max(World.GetResource<UiTime>().DeltaSec, 0.001));
    World.Each<ButtonComponent, InteractionRuntimeComponent>(
        [&](world::EntityId Entity, const ButtonComponent& Button, InteractionRuntimeComponent& State) {
            if (Button.Disabled) {
                State.Value = UiInteraction::None;
            } else if (Entity == Held) {
                State.Value = UiInteraction::Pressed;
            } else {
                State.Value = Entity == Pointed ? UiInteraction::Hovered : UiInteraction::None;
            }
            State.PointedSec = Entity == Pointed && Entity != Held ? State.PointedSec + PassedSec : 0.0f;
        }
    );
}

void FocusSystem(FocusWorld& World) {
    PLANA_PROFILE_SCOPE("ui.focus");
    const UiInput& Input = World.GetResource<UiInput>();
    InputFocus& Focus = World.GetResource<InputFocus>();
    UiInputResult& Use = World.GetResource<UiInputResult>();
    InputTargets Targets = UpdateInputTargets(World);
    Use.AllInputUsed = Targets.ModalScreen != nullptr;
    ClearFocusWhenPointerMoves(World, Input, Focus);

    if (Input.FocusLost && !Targets.OpenPopupChain.empty()) {
        CloseFrom(World, Targets, 0u);
        Targets = UpdateInputTargets(World);
    }
    world::EntityId Held = FindHeld(World);
    if (Held.IsValid() && World.Get<ButtonComponent>(Held).Disabled) {
        StopHold(World, Held);
        Held = {};
    }
    world::EntityId Pointed = FindPointed(World, Targets, Input);
    if (ScrollByWheel(World, Targets, Input, Pointed)) {
        Use.WheelUsed = true;
    }
    if (Input.PointerPressed && !Held.IsValid() && PressScrollBar(World, Targets, Input, Pointed)) {
        Focus.Focused = {};
    }
    if (FollowScrollBar(World, Input)) {
        Use.PointerUsed = true;
        Held = {};
        Pointed = {};
    } else {
        const std::vector<world::EntityId> OpenBefore = Targets.OpenPopupChain;
        Held = FollowPointer(World, Targets, Held, Pointed, Input, Focus, Use);
        if (Targets.OpenPopupChain != OpenBefore) {
            Targets = UpdateInputTargets(World);
        }
    }
    Navigate(World, Targets, Input, Focus, Use);
    WriteInteractions(World, Held, Pointed);
    if (const UiDrag& Drag = World.GetResource<UiDrag>(); Drag.Dragging) {
        Use.Dragged = World.Get<DragSourceComponent>(World.Resolve(Drag.Source)).Payload;
    }
    Use.PointerOverUi = Use.PointerUsed || Held.IsValid() || Pointed.IsValid() || !Targets.OpenPopupChain.empty() ||
        Targets.ModalScreen != nullptr;
}

using ButtonLookWorld = world::SystemWorld<
    world::Reads<
        ButtonComponent,
        InteractionRuntimeComponent,
        InputFocus,
        UiStyles,
        UiFileOrder,
        world::ChildOfComponent,
        NodeComponent,
        DropdownComponent,
        PopupComponent,
        MenuRuntimeComponent,
        TabsComponent,
        TabButtonComponent,
        TextInputComponent,
        TextInputRuntimeComponent,
        UiListRuntimeComponent>,
    world::Writes<PanelComponent, TextComponent, TextRuntimeComponent>>;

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

core::StringId PlaceholderStyle(ButtonLookWorld& World, world::EntityId Field) {
    const auto* Input = World.TryGet<TextInputComponent>(Field);
    const auto* State = World.TryGet<TextInputRuntimeComponent>(Field);
    if (Input == nullptr || !Input->Text.empty() || (State != nullptr && !State->Composition.empty())) {
        return {};
    }
    const UiTextInputStyle* Style = World.GetResource<UiStyles>().FindTextInput(Input->Style);
    return Style != nullptr ? Style->Placeholder : core::StringId{};
}

std::unordered_map<u64, world::EntityId> FindChosenDropdownOptions(ButtonLookWorld& World) {
    struct DropdownSelection {
        world::EntityId Dropdown{};
        u32 Selected = 0;
        std::vector<world::EntityId> Options;
    };
    std::unordered_map<u64, DropdownSelection> Dropdowns;
    World.Each<DropdownComponent>([&](world::EntityId Entity, const DropdownComponent& Dropdown) {
        Dropdowns.emplace(
            Entity.Pack64(),
            DropdownSelection{.Dropdown = Entity, .Selected = Dropdown.Selected, .Options = {}}
        );
    });
    std::unordered_map<u64, world::EntityId> Chosen;
    if (Dropdowns.empty()) {
        return Chosen;
    }
    World.Each<ButtonComponent>([&](world::EntityId Entity, const ButtonComponent&) {
        const world::EntityId Owner = FindPopupOwner(World, Entity);
        if (const auto Found = Owner.IsValid() ? Dropdowns.find(Owner.Pack64()) : Dropdowns.end();
            Found != Dropdowns.end()) {
            Found->second.Options.push_back(Entity);
        }
    });
    for (auto& [_, Selection] : Dropdowns) {
        SortAsShown(World, Selection.Options);
        if (Selection.Selected < Selection.Options.size()) {
            Chosen.insert_or_assign(Selection.Options[Selection.Selected].Pack64(), Selection.Dropdown);
        }
    }
    return Chosen;
}

// Each dropdown with the text of its chosen option.
std::unordered_map<u64, const TextComponent*> FindChosenOptionTexts(ButtonLookWorld& World) {
    const std::unordered_map<u64, world::EntityId> DropdownOfChosen = FindChosenDropdownOptions(World);
    std::unordered_map<u64, const TextComponent*> Texts;
    if (DropdownOfChosen.empty()) {
        return Texts;
    }
    World.Each<TextComponent, world::ChildOfComponent>(
        [&](world::EntityId, const TextComponent& Text, const world::ChildOfComponent& Parent) {
            const auto Found = DropdownOfChosen.find(World.Resolve(Parent.Parent).Pack64());
            if (Found != DropdownOfChosen.end()) {
                Texts.try_emplace(Found->second.Pack64(), &Text);
            }
        }
    );
    return Texts;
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
    const std::unordered_map<u64, const TextComponent*> ChosenText = FindChosenOptionTexts(World);
    World.Each<TextComponent, TextRuntimeComponent>(
        [&](world::EntityId Entity, TextComponent& Text, TextRuntimeComponent& Shown) {
            Shown.Style = Text.Style;
            const auto* Parent = World.TryGet<world::ChildOfComponent>(Entity);
            const world::EntityId ParentEntity = Parent != nullptr ? World.Resolve(Parent->Parent) : world::EntityId{};
            if (!ParentEntity.IsValid()) {
                return;
            }
            const auto* Button = World.TryGet<ButtonComponent>(ParentEntity);
            const UiButtonStyle* Style = Button != nullptr ? Styles.FindButton(Button->Style) : nullptr;
            if (Text.Style.IsEmpty() && Style != nullptr) {
                Shown.Style = Style->Get(LookState(World, ParentEntity, *Button)).Text;
            }
            if (const core::StringId Placeholder = PlaceholderStyle(World, ParentEntity); !Placeholder.IsEmpty()) {
                Shown.Style = Placeholder;
            }
            if (const auto Chosen = ChosenText.find(ParentEntity.Pack64());
                Chosen != ChosenText.end() && (Text.Key != Chosen->second->Key || Text.Args != Chosen->second->Args)) {
                Text.Key = Chosen->second->Key;
                Text.Args = Chosen->second->Args;
            }
        }
    );
}

}  // namespace

core::Result<void> AddFocusSystems(UiScheduler& Systems) {
    return Systems.AddSystems({
        world::MakeSystem<UiStage>({.Name = "ui.focus", .Stage = UiStage::Focus}, &FocusSystem, UiWrite),
        world::MakeSystem<UiStage>(
            {.Name = "ui.button_look", .Stage = UiStage::Prepare, .After = {"ui.bind"}, .Before = {"ui.text_resolve"}},
            &ButtonLookSystem,
            UiWrite
        ),
    });
}

}  // namespace plana::ui
