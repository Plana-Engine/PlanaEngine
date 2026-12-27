#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "UiSystems.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Profiler.h"
#include "plana/world/Components.h"
#include "plana/world/GameResource.h"
#include "plana/world/InputPrompts.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::ui {

std::string SourceText(const UiBindSource& Source) {
    const core::Json Written = core::FieldCodec<UiBindSource>::ToJson(Source);
    return Written.AsString() != nullptr ? *Written.AsString() : std::string();
}

std::optional<UiGameField> FindGameField(const world::World& Game, const UiBindSource& Source) {
    for (const world::GameResourceSlot& Slot : Game.GetGameResources()) {
        if (Slot.Descriptor->Name != Source.Resource.GetText()) {
            continue;
        }
        for (const core::FieldDescriptor& Field : Slot.Descriptor->Fields) {
            if (Field.JsonKey == Source.Field) {
                return UiGameField{.Slot = &Slot, .Field = &Field};
            }
        }
        return std::nullopt;
    }
    return std::nullopt;
}

const core::Json* UiBindingFrame::ReadGameValue(const UiBindSource& Source) {
    const std::optional<UiGameField> Found = FindGameField(*Game, Source);
    if (!Found) {
        return nullptr;
    }
    if (const auto Cached = Fields.find(Found->Field); Cached != Fields.end()) {
        return &Cached->second;
    }
    const void* Instance = Found->Slot->Find(*Game);
    if (Instance == nullptr) {
        return nullptr;
    }
    return &Fields.emplace(Found->Field, Found->Field->ReadJson(Instance, core::FieldFilter::All)).first->second;
}

namespace {

using BindWorld = world::SystemWorld<
    world::Reads<UiBindComponent, world::ChildOfComponent, TextInputRuntimeComponent>,
    world::Writes<
        UiBindingFrame,
        TextComponent,
        PanelComponent,
        ImageNodeComponent,
        world::VisibilityComponent,
        UiWorldAnchorComponent,
        CheckboxComponent,
        SliderComponent,
        DropdownComponent,
        TextInputComponent,
        NodeComponent,
        ButtonComponent,
        DragSourceComponent,
        TextureNodeComponent,
        DrawingNodeComponent,
        UiTransformComponent,
        UiOpacityComponent,
        UiRadialFillComponent,
        UiAnimationComponent,
        TextLayoutComponent>>;

bool IsText(core::FieldKind Kind) {
    return Kind == core::FieldKind::String || Kind == core::FieldKind::StringId;
}

bool IsBool(core::FieldKind Kind) {
    return Kind == core::FieldKind::Bool;
}

bool IsWholeNumber(core::FieldKind Kind) {
    return Kind == core::FieldKind::Int32 || Kind == core::FieldKind::UInt32 || Kind == core::FieldKind::Int64 ||
        Kind == core::FieldKind::UInt64;
}

bool IsNumber(core::FieldKind Kind) {
    return IsWholeNumber(Kind) || Kind == core::FieldKind::Float32 || Kind == core::FieldKind::Float64;
}

bool IsVector2(core::FieldKind Kind) {
    return Kind == core::FieldKind::Vector2;
}

bool IsPosition(core::FieldKind Kind) {
    return Kind == core::FieldKind::WorldPosition64 || Kind == core::FieldKind::Vector3;
}

bool IsTextArg(core::FieldKind Kind) {
    return IsText(Kind) || IsBool(Kind) || IsNumber(Kind) || Kind == core::FieldKind::Enum;
}

// The value keeps what it had when the JSON is of another kind: a list item's fields are not checked on load.
void Assign(std::string& Out, const core::Json& Value) {
    if (const std::string* Text = Value.AsString(); Text != nullptr) {
        Out = *Text;
    }
}

void Assign(core::StringId& Out, const core::Json& Value) {
    if (const std::string* Text = Value.AsString(); Text != nullptr) {
        Out = core::StringId::FromText(*Text);
    }
}

void Assign(bool& Out, const core::Json& Value) {
    Out = Value.AsBool().value_or(Out);
}

template <typename FieldType>
void Assign(FieldType& Out, const core::Json& Value) {
    if (const core::Result<FieldType> Read = core::FieldCodec<FieldType>::FromJson(Value); Read) {
        Out = *Read;
    }
}

struct TargetRule {
    std::string_view Component;
    bool (*Accepts)(core::FieldKind) = nullptr;
    void (*Write)(BindWorld& World, world::EntityId Entity, const UiBinding& Binding, const core::Json& Value) =
        nullptr;
};

template <typename Component, auto SetValue>
TargetRule Rule(bool (*Accepts)(core::FieldKind)) {
    return TargetRule{
        .Component = Component::DescribeType().Name,
        .Accepts = Accepts,
        .Write = [](BindWorld& World, world::EntityId Entity, const UiBinding&, const core::Json& Value) {
            if (auto* Written = World.TryGet<Component>(Entity); Written != nullptr) {
                SetValue(*Written, Value);
            }
        },
    };
}

template <typename Component, auto Field>
TargetRule FieldRule(bool (*Accepts)(core::FieldKind)) {
    return Rule<Component, [](Component& Written, const core::Json& Value) {
        Assign(Written.*Field, Value);
    }>(Accepts);
}

void WriteTextArg(BindWorld& World, world::EntityId Entity, const UiBinding& Binding, const core::Json& Value) {
    if (auto* Text = World.TryGet<TextComponent>(Entity);
        Text != nullptr && (Value.IsString() || Value.IsNumber() || Value.IsBool())) {
        Text->Args.Set(Binding.ArgName, Value);
    }
}

void WriteVisibility(BindWorld& World, world::EntityId Entity, const UiBinding&, const core::Json& Value) {
    if (const std::optional<bool> Visible = Value.AsBool();
        Visible.has_value() && World.Has<world::VisibilityComponent>(Entity)) {
        World.Set(
            Entity,
            world::VisibilityComponent{.Value = *Visible ? world::Visibility::Inherited : world::Visibility::Hidden}
        );
    }
}

void WriteTextInput(BindWorld& World, world::EntityId Entity, const UiBinding&, const core::Json& Value) {
    const auto* State = World.TryGet<TextInputRuntimeComponent>(Entity);
    const bool Editing = State != nullptr && State->Editing;
    if (auto* Input = World.TryGet<TextInputComponent>(Entity); Input != nullptr && !Editing) {
        Assign(Input->Text, Value);
    }
}

void SetSlider(SliderComponent& Slider, const core::Json& Value) {
    if (const std::optional<f64> Number = Value.AsF64(); Number.has_value()) {
        Slider.Value = Slider.Clamp(static_cast<f32>(*Number));
    }
}

void SetDropdown(DropdownComponent& Dropdown, const core::Json& Value) {
    if (const std::optional<f64> Number = Value.AsF64(); Number.has_value()) {
        Dropdown.Selected = static_cast<u32>(std::max(*Number, 0.0));
    }
}

void SetNodeDisplay(NodeComponent& Node, const core::Json& Value) {
    if (const std::optional<bool> Shown = Value.AsBool(); Shown.has_value()) {
        Node.Display = *Shown ? UiDisplay::Flex : UiDisplay::None;
    }
}

TargetRule RuleOf(UiBindTarget Target) {
    switch (Target) {
        case UiBindTarget::TextArg:
            return {.Component = TextComponent::DescribeType().Name, .Accepts = &IsTextArg, .Write = &WriteTextArg};
        case UiBindTarget::TextKey:
            return FieldRule<TextComponent, &TextComponent::Key>(&IsText);
        case UiBindTarget::TextStyle:
            return FieldRule<TextComponent, &TextComponent::Style>(&IsText);
        case UiBindTarget::PanelStyle:
            return FieldRule<PanelComponent, &PanelComponent::Style>(&IsText);
        case UiBindTarget::ButtonStyle:
            return FieldRule<ButtonComponent, &ButtonComponent::Style>(&IsText);
        case UiBindTarget::Image:
            return FieldRule<ImageNodeComponent, &ImageNodeComponent::Image>(&IsText);
        case UiBindTarget::Visibility:
            return {
                .Component = world::VisibilityComponent::DescribeType().Name,
                .Accepts = &IsBool,
                .Write = &WriteVisibility,
            };
        case UiBindTarget::WorldAnchor:
            return FieldRule<UiWorldAnchorComponent, &UiWorldAnchorComponent::Position>(&IsPosition);
        case UiBindTarget::CheckboxChecked:
            return FieldRule<CheckboxComponent, &CheckboxComponent::Checked>(&IsBool);
        case UiBindTarget::SliderValue:
            return Rule<SliderComponent, &SetSlider>(&IsNumber);
        case UiBindTarget::SliderEndless:
            return FieldRule<SliderComponent, &SliderComponent::Endless>(&IsBool);
        case UiBindTarget::DropdownSelected:
            return Rule<DropdownComponent, &SetDropdown>(&IsWholeNumber);
        case UiBindTarget::TextInputText:
            return {
                .Component = TextInputComponent::DescribeType().Name,
                .Accepts = &IsText,
                .Write = &WriteTextInput,
            };
        case UiBindTarget::NodeLeft:
            return FieldRule<NodeComponent, &NodeComponent::Left>(&IsText);
        case UiBindTarget::NodeTop:
            return FieldRule<NodeComponent, &NodeComponent::Top>(&IsText);
        case UiBindTarget::NodeWidth:
            return FieldRule<NodeComponent, &NodeComponent::Width>(&IsText);
        case UiBindTarget::NodeHeight:
            return FieldRule<NodeComponent, &NodeComponent::Height>(&IsText);
        case UiBindTarget::NodeDisplay:
            return Rule<NodeComponent, &SetNodeDisplay>(&IsBool);
        case UiBindTarget::ButtonDisabled:
            return FieldRule<ButtonComponent, &ButtonComponent::Disabled>(&IsBool);
        case UiBindTarget::DragPayload:
            return FieldRule<DragSourceComponent, &DragSourceComponent::Payload>(&IsText);
        case UiBindTarget::Texture:
            return FieldRule<TextureNodeComponent, &TextureNodeComponent::Texture>(&IsText);
        case UiBindTarget::Drawing:
            return FieldRule<DrawingNodeComponent, &DrawingNodeComponent::Drawing>(&IsText);
        case UiBindTarget::TransformTranslation:
            return FieldRule<UiTransformComponent, &UiTransformComponent::TranslationPixels>(&IsVector2);
        case UiBindTarget::TransformScale:
            return FieldRule<UiTransformComponent, &UiTransformComponent::Scale>(&IsVector2);
        case UiBindTarget::TransformRotation:
            return FieldRule<UiTransformComponent, &UiTransformComponent::Rotation>(&IsNumber);
        case UiBindTarget::Opacity:
            return FieldRule<UiOpacityComponent, &UiOpacityComponent::Value>(&IsNumber);
        case UiBindTarget::AnimationReplayTrigger:
            return FieldRule<UiAnimationComponent, &UiAnimationComponent::ReplayTrigger>(&IsWholeNumber);
        case UiBindTarget::TextVisibleRatio:
            return FieldRule<TextLayoutComponent, &TextLayoutComponent::VisibleRatio>(&IsNumber);
        case UiBindTarget::RadialFraction:
            return FieldRule<UiRadialFillComponent, &UiRadialFillComponent::Fraction>(&IsNumber);
    }
    std::unreachable();
}

// An object without a described type can hold any kind, which is known only when it is read.
bool FitsTarget(UiBindTarget Target, core::FieldKind Kind) {
    return Kind == core::FieldKind::Object || RuleOf(Target).Accepts(Kind);
}

const core::Json* ReadSource(
    BindWorld& World,
    UiBindingFrame& Frame,
    world::EntityId Entity,
    const UiBindSource& Source
) {
    if (Source.Resource != UiListItemSource) {
        return Frame.ReadGameValue(Source);
    }
    const core::Json* Item = FindItem(World, Frame, Entity);
    return Item != nullptr && !Source.Field.empty() ? Item->Find(Source.Field) : Item;
}

void BindSystem(BindWorld& World) {
    PLANA_PROFILE_SCOPE("ui.bind");
    auto& Frame = World.GetResource<UiBindingFrame>();
    if (Frame.Game == nullptr) {
        return;
    }
    World.Each<UiBindComponent>([&](world::EntityId Entity, const UiBindComponent& Bind) {
        for (const UiBinding& Binding : Bind.Bindings) {
            if (const core::Json* Value = ReadSource(World, Frame, Entity, Binding.From); Value != nullptr) {
                RuleOf(Binding.To).Write(World, Entity, Binding, *Value);
            }
        }
    });
}

core::Result<void> CheckBindingSource(
    const UiBindSource& Source,
    UiBindTarget Target,
    const world::World* Game,
    const UiListItemKind* Item
) {
    const std::string Written = SourceText(Source);
    if (Source.Resource == UiListItemSource) {
        if (Item == nullptr) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("source '{}' names a list item outside a UiList template", Written)
            );
        }
        if (!Source.Field.empty() && Item->ElementKind != core::FieldKind::Object) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("source '{}': the list's items are not objects", Written)
            );
        }
        core::FieldKind Kind = Item->ElementKind;
        if (!Source.Field.empty() && Item->Type != nullptr) {
            const core::FieldDescriptor* Field = Item->Type->FindField(Source.Field);
            if (Field == nullptr) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format("source '{}': a {} has no such field", Written, Item->Type->Name)
                );
            }
            Kind = Field->Kind;
        }
        if (!FitsTarget(Target, Kind)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("source '{}' is a {} item, which its target cannot take", Written, core::EnumName(Kind))
            );
        }
        return {};
    }
    if (Game == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "bindings need the game world (UiWorld::SetGameWorld)");
    }
    const std::optional<UiGameField> Found = FindGameField(*Game, Source);
    if (!Found) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("source '{}': the game has no such resource field", Written)
        );
    }
    if (!FitsTarget(Target, Found->Field->Kind)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "source '{}' is a {} field, which its target cannot take",
                Written,
                core::EnumName(Found->Field->Kind)
            )
        );
    }
    return {};
}

using InputPromptWorld =
    world::SystemWorld<world::Reads<UiBindingFrame, InputPromptComponent>, world::Writes<ImageNodeComponent>>;

void InputPromptSystem(InputPromptWorld& World) {
    PLANA_PROFILE_SCOPE("ui.input_prompt");
    const world::World* Game = World.GetResource<UiBindingFrame>().Game;
    const auto* Prompts = Game != nullptr ? Game->TryGetResource<world::InputPrompts>() : nullptr;
    World.Each<InputPromptComponent, ImageNodeComponent>(
        [&](world::EntityId, const InputPromptComponent& Prompt, ImageNodeComponent& Image) {
            const std::string* Found = Prompts != nullptr ? Prompts->FindActionImage(Prompt.Action) : nullptr;
            const std::string_view Wanted = Found != nullptr ? std::string_view(*Found) : std::string_view();
            if (Image.Image != Wanted) {
                Image.Image = std::string(Wanted);
            }
        }
    );
}

}  // namespace

core::Result<void> AddBindSystems(UiScheduler& Systems) {
    return Systems.AddSystems({
        world::MakeSystem<UiStage>(
            {.Name = "ui.bind", .Stage = UiStage::Prepare, .Before = {"ui.text_resolve"}},
            &BindSystem
        ),
        world::MakeSystem<UiStage>(
            {.Name = "ui.input_prompt", .Stage = UiStage::Prepare, .After = {"ui.bind"}},
            &InputPromptSystem
        ),
    });
}

core::Result<void> CheckEntityBindings(
    const core::Json& Components,
    const world::World* Game,
    const UiListItemKind* Item
) {
    if (!Components.Contains(UiBindComponent::DescribeType().Name)) {
        return {};
    }
    const core::Json& Bind = Components[UiBindComponent::DescribeType().Name];
    core::Result<std::vector<UiBinding>> Bindings =
        core::FieldCodec<std::vector<UiBinding>>::FromJson(Bind["bindings"]);
    if (!Bindings) {
        return core::Fail(Bindings.error().Code, std::format("UiBind: {}", Bindings.error().Message));
    }
    for (const UiBinding& Binding : *Bindings) {
        const std::string_view Target = RuleOf(Binding.To).Component;
        if (!Components.Contains(Target)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("UiBind writes {}, which this entity does not have", Target)
            );
        }
        if (core::Result<void> Checked = CheckBindingSource(Binding.From, Binding.To, Game, Item); !Checked) {
            return core::Fail(Checked.error().Code, std::format("UiBind: {}", Checked.error().Message));
        }
    }
    return {};
}

}  // namespace plana::ui
