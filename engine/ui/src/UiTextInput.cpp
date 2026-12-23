#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "UiSystems.h"
#include "UiWriteKey.h"
#include "plana/core/Profiler.h"
#include "plana/ui/UiStyle.h"
#include "plana/world/Components.h"
#include "plana/world/SystemWorld.h"

namespace plana::ui {

namespace {

bool IsContinuationByte(char Byte) {
    return (static_cast<u8>(Byte) & 0xC0u) == 0x80u;
}

u32 NextCharacter(std::string_view Text, u32 Byte) {
    if (Byte >= Text.size()) {
        return static_cast<u32>(Text.size());
    }
    ++Byte;
    while (Byte < Text.size() && IsContinuationByte(Text[Byte])) {
        ++Byte;
    }
    return Byte;
}

u32 PreviousCharacter(std::string_view Text, u32 Byte) {
    if (Byte == 0) {
        return 0;
    }
    --Byte;
    while (Byte > 0 && IsContinuationByte(Text[Byte])) {
        --Byte;
    }
    return Byte;
}

u32 CountCharacters(std::string_view Text) {
    return static_cast<u32>(std::ranges::count_if(Text, [](char Byte) {
        return !IsContinuationByte(Byte);
    }));
}

std::string OneLine(std::string_view Text, u32 Limit) {
    std::string Out;
    u32 Characters = 0;
    for (u32 Byte = 0; Byte < Text.size();) {
        const u32 Next = NextCharacter(Text, Byte);
        if (static_cast<u8>(Text[Byte]) >= 0x20u && Text[Byte] != 0x7F) {
            if (Characters == Limit) {
                break;
            }
            Out.append(Text.substr(Byte, Next - Byte));
            ++Characters;
        }
        Byte = Next;
    }
    return Out;
}

struct Editor {
    TextInputComponent& Field;
    TextInputRuntimeComponent& State;
    bool Changed = false;

    [[nodiscard]] u32 SelectionMin() const {
        return std::min(State.CaretByte, State.AnchorByte);
    }

    [[nodiscard]] u32 SelectionMax() const {
        return std::max(State.CaretByte, State.AnchorByte);
    }

    [[nodiscard]] bool HasSelection() const {
        return State.CaretByte != State.AnchorByte;
    }

    void Place(u32 Byte, bool Extend) {
        State.CaretByte = Byte;
        if (!Extend) {
            State.AnchorByte = Byte;
        }
    }

    void Erase(u32 From, u32 To) {
        if (To > From) {
            Field.Text.erase(From, To - From);
            Changed = true;
        }
        Place(From, false);
    }

    void EraseSelection() {
        Erase(SelectionMin(), SelectionMax());
    }

    void Insert(std::string_view Typed) {
        EraseSelection();
        const u32 Room = Field.MaxCharacters - std::min(Field.MaxCharacters, CountCharacters(Field.Text));
        const std::string Line = OneLine(Typed, Room);
        if (Line.empty()) {
            return;
        }
        Field.Text.insert(State.CaretByte, Line);
        Place(State.CaretByte + static_cast<u32>(Line.size()), false);
        Changed = true;
    }

    void Move(u32 Byte, bool Extend, bool ToSelectionEnd) {
        if (HasSelection() && !Extend) {
            Place(ToSelectionEnd ? SelectionMax() : SelectionMin(), false);
        } else {
            Place(Byte, Extend);
        }
    }

    [[nodiscard]] std::string Selected() const {
        return Field.Text.substr(SelectionMin(), SelectionMax() - SelectionMin());
    }
};

using TextInputWorld = world::SystemWorld<
    world::Reads<
        ButtonComponent,
        InteractionRuntimeComponent,
        UiActionComponent,
        NodeRuntimeComponent,
        world::ChildOfComponent,
        TextComponent,
        TextRuntimeComponent,
        UiListRuntimeComponent,
        world::NameComponent,
        UiInput,
        UiScreens,
        UiTime>,
    world::Writes<TextInputComponent, TextInputRuntimeComponent, InputFocus, UiInputUse>>;

template <typename WorldType>
world::EntityId FindValueText(WorldType& World, world::EntityId Field) {
    world::EntityId Found{};
    World.template Each<TextComponent, world::ChildOfComponent>(
        [&](world::EntityId Entity, const TextComponent&, const world::ChildOfComponent& Parent) {
            if (World.Resolve(Parent.Parent) == Field) {
                Found = Entity;
            }
        }
    );
    return Found;
}

core::Vec2 TextOrigin(const NodeRuntimeComponent& Placed) {
    return Placed.PositionPixels +
        core::Vec2{Placed.BorderPixels.x + Placed.PaddingPixels.x, Placed.BorderPixels.y + Placed.PaddingPixels.y};
}

u32 CaretByteAt(TextInputWorld& World, world::EntityId Field, const TextInputComponent& Input, f32 PointerX) {
    const world::EntityId Value = FindValueText(World, Field);
    const auto* Text = Value.IsValid() ? World.TryGet<TextRuntimeComponent>(Value) : nullptr;
    const auto* Placed = Value.IsValid() ? World.TryGet<NodeRuntimeComponent>(Value) : nullptr;
    if (Text == nullptr || Placed == nullptr || Input.Text.empty()) {
        return static_cast<u32>(Input.Text.size());
    }
    return std::min(
        NearestCaretByte(Text->CaretStops, PointerX - TextOrigin(*Placed).x),
        static_cast<u32>(Input.Text.size())
    );
}

void StartEditing(TextInputRuntimeComponent& State, u32 Caret, f64 Now) {
    State.Editing = true;
    State.CaretByte = Caret;
    State.AnchorByte = Caret;
    State.Composition.clear();
    State.CaretMovedSec = Now;
}

// The caret's distance from the field's left edge, where the IME opens its candidate list.
f32 CaretOffset(
    TextInputWorld& World,
    world::EntityId Field,
    const NodeRuntimeComponent& Box,
    const TextInputComponent& Input,
    const TextInputRuntimeComponent& State
) {
    const world::EntityId Value = FindValueText(World, Field);
    const auto* Text = Value.IsValid() ? World.TryGet<TextRuntimeComponent>(Value) : nullptr;
    const auto* Placed = Value.IsValid() ? World.TryGet<NodeRuntimeComponent>(Value) : nullptr;
    if (Text == nullptr || Placed == nullptr) {
        return 0.0f;
    }
    const bool Typed = !Input.Text.empty() || !State.Composition.empty();
    const f32 X = Typed ? CaretX(Text->CaretStops, State.CaretByte + static_cast<u32>(State.Composition.size())) : 0.0f;
    return std::clamp(TextOrigin(*Placed).x + X - Box.PositionPixels.x, 0.0f, std::max(Box.SizePixels.x, 0.0f));
}

void StopEditing(TextInputRuntimeComponent& State) {
    State.Editing = false;
    State.Composition.clear();
}

enum class EditEnd : u8 {
    StillEditing,
    Done,
    Cancelled,
};

EditEnd ApplyEdits(Editor& Edit, const UiInput& Input, UiInputUse& Use) {
    if (!Input.ComposingText.empty() && Edit.HasSelection()) {
        Edit.EraseSelection();
    }
    // The IME finishes its text before it passes on an arrow key, often in the same frame.
    const bool ImeHasKeys =
        !Input.ComposingText.empty() || (!Edit.State.Composition.empty() && Input.TypedText.empty());
    Edit.State.Composition = OneLine(Input.ComposingText, std::numeric_limits<u32>::max());
    if (!Input.TypedText.empty()) {
        Edit.Insert(Input.TypedText);
    }
    for (const UiEditPress& Press : Input.EditPresses) {
        const std::string_view Text = Edit.Field.Text;
        const u32 Caret = Edit.State.CaretByte;
        if (ImeHasKeys && Press.Key != UiEditKey::Submit && Press.Key != UiEditKey::Cancel) {
            continue;
        }
        switch (Press.Key) {
            case UiEditKey::Backspace:
                if (Edit.HasSelection()) {
                    Edit.EraseSelection();
                } else {
                    Edit.Erase(PreviousCharacter(Text, Caret), Caret);
                }
                break;
            case UiEditKey::Delete:
                if (Edit.HasSelection()) {
                    Edit.EraseSelection();
                } else {
                    Edit.Erase(Caret, NextCharacter(Text, Caret));
                }
                break;
            case UiEditKey::Left:
                Edit.Move(PreviousCharacter(Text, Caret), Press.Extend, false);
                break;
            case UiEditKey::Right:
                Edit.Move(NextCharacter(Text, Caret), Press.Extend, true);
                break;
            case UiEditKey::Home:
                Edit.Place(0, Press.Extend);
                break;
            case UiEditKey::End:
                Edit.Place(static_cast<u32>(Text.size()), Press.Extend);
                break;
            case UiEditKey::SelectAll:
                Edit.State.AnchorByte = 0;
                Edit.State.CaretByte = static_cast<u32>(Text.size());
                break;
            case UiEditKey::Copy:
            case UiEditKey::Cut:
                if (Edit.HasSelection()) {
                    Use.CopiedText = Edit.Selected();
                    if (Press.Key == UiEditKey::Cut) {
                        Edit.EraseSelection();
                    }
                }
                break;
            case UiEditKey::Paste:
                Edit.Insert(Input.ClipboardText);
                break;
            case UiEditKey::Submit:
                return EditEnd::Done;
            case UiEditKey::Cancel:
                return EditEnd::Cancelled;
        }
    }
    return EditEnd::StillEditing;
}

void AskAction(TextInputWorld& World, world::EntityId Field, f32 Value, UiInputUse& Use) {
    if (const auto* Action = World.TryGet<UiActionComponent>(Field); Action != nullptr) {
        Use.Actions.push_back(MakeAction(World, Field, Action->Name, Value, World.Get<TextInputComponent>(Field).Text));
    }
}

// Clicking or Enter keeps the unfinished syllable where it was typed.
void KeepComposition(
    TextInputWorld& World,
    world::EntityId Entity,
    TextInputComponent& Field,
    TextInputRuntimeComponent& State,
    UiInputUse& Use
) {
    if (!State.Editing || State.Composition.empty()) {
        return;
    }
    Editor Edit{.Field = Field, .State = State};
    Edit.Insert(std::exchange(State.Composition, {}));
    Use.CompositionKept = true;
    if (Edit.Changed) {
        AskAction(World, Entity, TextInputTyped, Use);
    }
}

void TextInputSystem(TextInputWorld& World) {
    PLANA_PROFILE_SCOPE("ui.text_input");
    const UiInput& Input = World.GetResource<UiInput>();
    InputFocus& Focus = World.GetResource<InputFocus>();
    UiInputUse& Use = World.GetResource<UiInputUse>();
    const f64 Now = World.GetResource<UiTime>().ElapsedSec;
    const world::EntityId Focused = World.Resolve(Focus.Focused);
    const bool InMenu = std::ranges::any_of(World.GetResource<UiScreens>().Layers, [](const UiScreenLayer& Layer) {
        return Layer.InputMode == UiInputMode::Menu;
    });
    World.Each<TextInputComponent, TextInputRuntimeComponent>(
        [&](world::EntityId Entity, TextInputComponent& Field, TextInputRuntimeComponent& State) {
            const auto* Button = World.TryGet<ButtonComponent>(Entity);
            if (Entity != Focused || Button == nullptr || Button->Disabled) {
                KeepComposition(World, Entity, Field, State, Use);
                if (State.Editing && Entity != Focused) {
                    AskAction(World, Entity, TextInputLeft, Use);
                }
                StopEditing(State);
                return;
            }
            const auto* Interaction = World.TryGet<InteractionRuntimeComponent>(Entity);
            const bool Pointed = Interaction != nullptr && Interaction->Value != UiInteraction::None;
            const bool Held = Interaction != nullptr && Interaction->Value == UiInteraction::Pressed;
            const bool WasEditing = State.Editing;
            if (WasEditing) {
                Editor Edit{.Field = Field, .State = State};
                const u32 Caret = State.CaretByte;
                const u32 Anchor = State.AnchorByte;
                const std::string Composition = State.Composition;
                const EditEnd End = ApplyEdits(Edit, Input, Use);
                if (Edit.Changed || Caret != State.CaretByte || Anchor != State.AnchorByte ||
                    Composition != State.Composition) {
                    State.CaretMovedSec = Now;
                }
                if (Edit.Changed) {
                    AskAction(World, Entity, TextInputTyped, Use);
                }
                if (End == EditEnd::Done) {
                    KeepComposition(World, Entity, Field, State, Use);
                    AskAction(World, Entity, TextInputSubmitted, Use);
                }
                if (End != EditEnd::StillEditing) {
                    StopEditing(State);
                }
            }
            if (Pointed && Input.PointerPressed) {
                KeepComposition(World, Entity, Field, State, Use);
                StartEditing(State, CaretByteAt(World, Entity, Field, Input.PointerPixels.x), Now);
            } else if (Held && Input.PointerDown && State.Editing) {
                State.CaretByte = CaretByteAt(World, Entity, Field, Input.PointerPixels.x);
                State.CaretMovedSec = Now;
            } else if (!WasEditing && Input.ConfirmPressed) {
                StartEditing(State, static_cast<u32>(Field.Text.size()), Now);
            }
            if (!State.Editing) {
                if (!InMenu) {
                    Focus.Focused = {};
                }
                return;
            }
            Use.TextEditing = true;
            Use.AllInputUsed = true;
            Use.NavigationUsed = true;
            if (const auto* Placed = World.TryGet<NodeRuntimeComponent>(Entity); Placed != nullptr) {
                Use.TextAreaMinPixels = Placed->PositionPixels;
                Use.TextAreaSizePixels = Placed->SizePixels;
                Use.TextCaretOffsetPixels = CaretOffset(World, Entity, *Placed, Field, State);
            }
        }
    );
}

using TextInputViewWorld = world::SystemWorld<
    world::Reads<
        TextInputComponent,
        TextInputRuntimeComponent,
        NodeRuntimeComponent,
        world::ChildOfComponent,
        TextComponent,
        TextRuntimeComponent,
        UiStyles,
        UiScale>,
    world::Writes<ScrollPositionComponent>>;

void TextInputViewSystem(TextInputViewWorld& World) {
    PLANA_PROFILE_SCOPE("ui.text_input_view");
    const f32 Factor = std::max(World.GetResource<UiScale>().Factor, 0.001f);
    World.Each<TextInputComponent, TextInputRuntimeComponent, ScrollPositionComponent>(
        [&](world::EntityId Entity,
            const TextInputComponent& Field,
            const TextInputRuntimeComponent& State,
            ScrollPositionComponent& Scroll) {
            const auto* Box = World.TryGet<NodeRuntimeComponent>(Entity);
            const world::EntityId Value = FindValueText(World, Entity);
            const auto* Text = Value.IsValid() ? World.TryGet<TextRuntimeComponent>(Value) : nullptr;
            const auto* Placed = Value.IsValid() ? World.TryGet<NodeRuntimeComponent>(Value) : nullptr;
            if (Box == nullptr || Text == nullptr || Placed == nullptr) {
                return;
            }
            if (!State.Editing) {
                Scroll.OffsetPixels.x = 0.0f;
                return;
            }
            const UiTextInputStyle* Style = World.GetResource<UiStyles>().FindTextInput(Field.Style);
            const f32 CaretWidth = (Style != nullptr ? Style->CaretWidthPixels : 0.0f) * Factor;
            const f32 BoxMin = TextOrigin(*Box).x;
            const f32 BoxWidth = Box->SizePixels.x - Box->BorderPixels.x - Box->BorderPixels.z - Box->PaddingPixels.x -
                Box->PaddingPixels.z;
            const f32 Applied = Box->ScrollOffsetPixels.x;
            const f32 Caret = TextOrigin(*Placed).x + Applied - BoxMin +
                CaretX(Text->CaretStops, State.CaretByte + static_cast<u32>(State.Composition.size()));
            f32 Offset = Applied;
            if (Caret < Offset) {
                Offset = Caret;
            } else if (Caret + CaretWidth > Offset + BoxWidth) {
                Offset = Caret + CaretWidth - BoxWidth;
            }
            Scroll.OffsetPixels.x = std::max(Offset / Factor, 0.0f);
        }
    );
}

}  // namespace

f32 CaretX(const std::vector<UiCaretStop>& Stops, u32 Byte) {
    f32 X = 0.0f;
    for (const UiCaretStop& Stop : Stops) {
        if (Stop.Byte > Byte) {
            break;
        }
        X = Stop.XPixels;
    }
    return X;
}

u32 NearestCaretByte(const std::vector<UiCaretStop>& Stops, f32 XPixels) {
    u32 Best = 0;
    f32 BestDistance = std::numeric_limits<f32>::max();
    for (const UiCaretStop& Stop : Stops) {
        const f32 Distance = std::abs(Stop.XPixels - XPixels);
        if (Stop.Line == 0 && Distance < BestDistance) {
            Best = Stop.Byte;
            BestDistance = Distance;
        }
    }
    return Best;
}

core::Result<void> AddTextInputSystems(UiScheduler& Systems) {
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem<UiStage>(
                {.Name = "ui.text_input", .Stage = UiStage::Focus, .After = {"ui.focus"}},
                &TextInputSystem,
                UiWrite
            )
        );
        !Added) {
        return Added;
    }
    return Systems.AddSystem(
        world::MakeSystem<UiStage>(
            {.Name = "ui.text_input_view", .Stage = UiStage::PostLayout, .After = {"ui.text_layout"}},
            &TextInputViewSystem
        )
    );
}

}  // namespace plana::ui
