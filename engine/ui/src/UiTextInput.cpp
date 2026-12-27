#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "UiSystems.h"
#include "UiWriteKey.h"
#include "plana/core/AsciiText.h"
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

bool IsWordByte(char Byte) {
    return core::IsAsciiLetterOrDigit(Byte) || Byte == '_' || static_cast<u8>(Byte) >= 0x80u;
}

// Over what separates words, then to the end of the word.
u32 NextWord(std::string_view Text, u32 Byte) {
    while (Byte < Text.size() && !IsWordByte(Text[Byte])) {
        ++Byte;
    }
    while (Byte < Text.size() && IsWordByte(Text[Byte])) {
        ++Byte;
    }
    return Byte;
}

u32 PreviousWord(std::string_view Text, u32 Byte) {
    while (Byte > 0 && !IsWordByte(Text[Byte - 1u])) {
        --Byte;
    }
    while (Byte > 0 && IsWordByte(Text[Byte - 1u])) {
        --Byte;
    }
    return Byte;
}

u32 CountCharacters(std::string_view Text) {
    return static_cast<u32>(std::ranges::count_if(Text, [](char Byte) {
        return !IsContinuationByte(Byte);
    }));
}

u32 LineStart(std::string_view Text, u32 Byte) {
    return Byte == 0 ? 0 : static_cast<u32>(Text.rfind('\n', Byte - 1u) + 1u);
}

u32 LineEnd(std::string_view Text, u32 Byte) {
    return static_cast<u32>(std::min(Text.find('\n', Byte), Text.size()));
}

// Tabs, and line ends in a field of one line, become a space, so pasted words stay apart; other control characters go.
std::string CleanText(std::string_view Text, u32 Limit, bool KeepLines) {
    std::string Out;
    u32 Characters = 0;
    for (u32 Byte = 0; Byte < Text.size();) {
        const u32 Next = NextCharacter(Text, Byte);
        if (Text[Byte] == '\n' || Text[Byte] == '\t') {
            if (Characters == Limit) {
                break;
            }
            Out.push_back(KeepLines && Text[Byte] == '\n' ? '\n' : ' ');
            ++Characters;
        } else if (static_cast<u8>(Text[Byte]) >= 0x20u && Text[Byte] != 0x7F) {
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

constexpr f64 DoubleClickSec = 0.4;
constexpr f32 DragStartPixels = 3.0f;
constexpr f64 TypingRunPauseSec = 1.0;
constexpr usize MaxUndoStates = 200;

struct Editor {
    TextInputComponent& Field;
    TextInputRuntimeComponent& State;
    bool Changed = false;
    bool Restored = false;

    [[nodiscard]] TextInputState Capture() const {
        return {.Text = Field.Text, .CaretByte = State.CaretByte, .AnchorByte = State.AnchorByte};
    }

    void Restore(std::vector<TextInputState>& From, std::vector<TextInputState>& To) {
        if (From.empty()) {
            return;
        }
        To.push_back(Capture());
        TextInputState Kept = std::move(From.back());
        From.pop_back();
        Field.Text = std::move(Kept.Text);
        State.CaretByte = Kept.CaretByte;
        State.AnchorByte = Kept.AnchorByte;
        Changed = true;
        Restored = true;
    }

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
        if (Field.ReadOnly) {
            return;
        }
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
        if (Field.ReadOnly) {
            return;
        }
        EraseSelection();
        const u32 Room = Field.MaxCharacters - std::min(Field.MaxCharacters, CountCharacters(Field.Text));
        const std::string Clean = CleanText(Typed, Room, Field.MultiLine);
        if (Clean.empty()) {
            return;
        }
        Field.Text.insert(State.CaretByte, Clean);
        Place(State.CaretByte + static_cast<u32>(Clean.size()), false);
        Changed = true;
    }

    void EraseSelectionOr(u32 From, u32 To) {
        if (HasSelection()) {
            EraseSelection();
        } else {
            Erase(From, To);
        }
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
        NodeComponent,
        UiInput,
        UiScreens,
        UiScale,
        UiTime>,
    world::Writes<TextInputComponent, TextInputRuntimeComponent, ScrollPositionComponent, InputFocus, UiInputResult>>;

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
    return Placed.InsidePadding().MinPixels;
}

u32 CaretByteAt(TextInputWorld& World, world::EntityId Field, const TextInputComponent& Input, core::Vec2 Pointer) {
    const world::EntityId Value = FindValueText(World, Field);
    const auto* Text = Value.IsValid() ? World.TryGet<TextRuntimeComponent>(Value) : nullptr;
    const auto* Placed = Value.IsValid() ? World.TryGet<NodeRuntimeComponent>(Value) : nullptr;
    if (Text == nullptr || Placed == nullptr || Input.Text.empty()) {
        return static_cast<u32>(Input.Text.size());
    }
    const core::Vec2 Local = Pointer - TextOrigin(*Placed);
    const f32 Line = std::clamp(
        std::floor(Local.y / std::max(Text->LineHeightPixels, 1.0f)),
        0.0f,
        static_cast<f32>(std::max(Text->LineCount, 1u) - 1u)
    );
    return std::min(
        NearestCaretByte(Text->CaretStops, Local.x, static_cast<u32>(Line)),
        static_cast<u32>(Input.Text.size())
    );
}

void ForgetEdits(TextInputRuntimeComponent& State) {
    State.UndoStates.clear();
    State.RedoStates.clear();
    State.InTypingRun = false;
}

void StartEditing(TextInputRuntimeComponent& State, u32 Caret, f64 Now) {
    if (!State.Editing) {
        ForgetEdits(State);
    }
    State.InTypingRun = false;
    State.Typed = State.Typed && State.Editing;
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
    const f32 X = Typed
        ? FindCaretStop(Text->CaretStops, State.CaretByte + static_cast<u32>(State.Composition.size())).XPixels
        : 0.0f;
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
    ToNextField,
    ToFieldBefore,
    Above,
    Below,
};

// Up or Down in a MultiLine field, by Stops, where its text was last laid out.
EditEnd MoveToLine(Editor& Edit, std::span<const UiCaretStop> Stops, const UiEdit& Press) {
    const bool Up = Press.Key == UiEditKey::Up;
    const UiCaretStop From = FindCaretStop(Stops, Edit.State.CaretByte);
    if (Up ? From.Line == 0u : Stops.empty() || From.Line == Stops.back().Line) {
        return Up ? EditEnd::Above : EditEnd::Below;
    }
    const u32 Byte = NearestCaretByte(Stops, From.XPixels, Up ? From.Line - 1u : From.Line + 1u);
    Edit.Place(std::min(Byte, static_cast<u32>(Edit.Field.Text.size())), Press.Extend);
    return EditEnd::StillEditing;
}

EditEnd ApplyKey(
    Editor& Edit,
    const UiEdit& Press,
    std::span<const UiCaretStop> Stops,
    std::string_view ClipboardText,
    UiInputResult& Use
) {
    const std::string_view Text = Edit.Field.Text;
    const u32 Caret = Edit.State.CaretByte;
    const u32 Previous = Press.ByWord ? PreviousWord(Text, Caret) : PreviousCharacter(Text, Caret);
    const u32 Next = Press.ByWord ? NextWord(Text, Caret) : NextCharacter(Text, Caret);
    switch (Press.Key) {
        case UiEditKey::Type:
            Edit.Insert(Press.Text);
            break;
        case UiEditKey::Up:
        case UiEditKey::Down:
            return Edit.Field.MultiLine ? MoveToLine(Edit, Stops, Press) : EditEnd::StillEditing;
        case UiEditKey::NewLine:
            if (Edit.Field.MultiLine) {
                Edit.Insert("\n");
            }
            break;
        case UiEditKey::Backspace:
            Edit.EraseSelectionOr(Previous, Caret);
            break;
        case UiEditKey::Delete:
            Edit.EraseSelectionOr(Caret, Next);
            break;
        case UiEditKey::Left:
            Edit.Move(Previous, Press.Extend, false);
            break;
        case UiEditKey::Right:
            Edit.Move(Next, Press.Extend, true);
            break;
        case UiEditKey::Home:
            Edit.Place(Press.ByWord ? 0u : LineStart(Text, Caret), Press.Extend);
            break;
        case UiEditKey::End:
            Edit.Place(Press.ByWord ? static_cast<u32>(Text.size()) : LineEnd(Text, Caret), Press.Extend);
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
            Edit.Insert(ClipboardText);
            break;
        case UiEditKey::Undo:
            Edit.Restore(Edit.State.UndoStates, Edit.State.RedoStates);
            break;
        case UiEditKey::Redo:
            Edit.Restore(Edit.State.RedoStates, Edit.State.UndoStates);
            Edit.Place(Edit.State.CaretByte, false);
            break;
        case UiEditKey::Submit:
            return EditEnd::Done;
        case UiEditKey::Cancel:
            return EditEnd::Cancelled;
        case UiEditKey::NextField:
            return Press.Extend ? EditEnd::ToFieldBefore : EditEnd::ToNextField;
    }
    return EditEnd::StillEditing;
}

EditEnd ApplyEdits(Editor& Edit, std::span<const UiCaretStop> Stops, const UiInput& Input, UiInputResult& Use) {
    if (!Input.ComposingText.empty() && Edit.HasSelection()) {
        Edit.EraseSelection();
    }
    // The IME finishes its text before it passes on an arrow key, often in the same frame.
    const bool ImeHasKeys = !Input.ComposingText.empty() ||
        (!Edit.State.Composition.empty() && !std::ranges::contains(Input.Edits, UiEditKey::Type, &UiEdit::Key));
    Edit.State.Composition = CleanText(Input.ComposingText, std::numeric_limits<u32>::max(), false);
    for (const UiEdit& Press : Input.Edits) {
        const bool Always =
            Press.Key == UiEditKey::Type || Press.Key == UiEditKey::Submit || Press.Key == UiEditKey::Cancel;
        if (ImeHasKeys && !Always) {
            continue;
        }
        if (const EditEnd End = ApplyKey(Edit, Press, Stops, Input.ClipboardText, Use); End != EditEnd::StillEditing) {
            return End;
        }
    }
    return EditEnd::StillEditing;
}

// With the syllable the IME has not finished yet, as the field shows it.
void AskAction(TextInputWorld& World, world::EntityId Field, core::UiTextEdit Edit, UiInputResult& Use) {
    if (const auto* Action = World.TryGet<UiActionComponent>(Field); Action != nullptr) {
        std::string Text = World.Get<TextInputComponent>(Field).Text;
        if (const auto& State = World.Get<TextInputRuntimeComponent>(Field); !State.Composition.empty()) {
            Text.insert(std::min(static_cast<usize>(State.CaretByte), Text.size()), State.Composition);
        }
        Use.Actions.push_back(MakeAction(World, Field, Action->Name, {.TextEdit = Edit}, std::move(Text)));
    }
}

// Clicking or Enter keeps the unfinished syllable where it was typed.
void KeepComposition(
    TextInputWorld& World,
    world::EntityId Entity,
    TextInputComponent& Field,
    TextInputRuntimeComponent& State,
    UiInputResult& Use
) {
    if (!State.Editing || State.Composition.empty()) {
        return;
    }
    Editor Edit{.Field = Field, .State = State};
    Edit.Insert(std::exchange(State.Composition, {}));
    Use.CompositionCommitted = true;
    if (Edit.Changed) {
        State.Typed = true;
        AskAction(World, Entity, core::UiTextEdit::Typed, Use);
    }
}

void LeaveField(
    TextInputWorld& World,
    world::EntityId Entity,
    bool IsFocused,
    TextInputComponent& Field,
    TextInputRuntimeComponent& State,
    UiInputResult& Use
) {
    KeepComposition(World, Entity, Field, State, Use);
    if (State.Editing && State.Typed && !IsFocused) {
        AskAction(World, Entity, core::UiTextEdit::Left, Use);
    }
    StopEditing(State);
}

void KeepForUndo(const Editor& Edit, TextInputState Before, const UiInput& Input, f64 Now) {
    TextInputRuntimeComponent& State = Edit.State;
    if (!Edit.Changed || Edit.Restored) {
        State.InTypingRun = State.InTypingRun && !Edit.Restored && Before.CaretByte == State.CaretByte;
        return;
    }
    const bool Typing =
        Before.CaretByte == Before.AnchorByte && std::ranges::all_of(Input.Edits, [](const UiEdit& Press) {
            return Press.Key == UiEditKey::Type;
        });
    const bool GoesOn = Typing && State.InTypingRun && Now - State.CaretMovedSec < TypingRunPauseSec;
    State.InTypingRun = Typing;
    State.RedoStates.clear();
    if (GoesOn) {
        return;
    }
    if (State.UndoStates.size() == MaxUndoStates) {
        State.UndoStates.erase(State.UndoStates.begin());
    }
    State.UndoStates.push_back(std::move(Before));
}

EditEnd EditField(
    TextInputWorld& World,
    world::EntityId Entity,
    TextInputComponent& Field,
    TextInputRuntimeComponent& State,
    UiInputResult& Use
) {
    Editor Edit{.Field = Field, .State = State};
    const auto CaretBefore = std::tuple(State.CaretByte, State.AnchorByte, State.Composition);
    TextInputState Before = Edit.Capture();
    const auto* const Laid = World.TryGet<TextRuntimeComponent>(FindValueText(World, Entity));
    const EditEnd End = ApplyEdits(
        Edit,
        Laid != nullptr ? std::span<const UiCaretStop>(Laid->CaretStops) : std::span<const UiCaretStop>(),
        World.GetResource<UiInput>(),
        Use
    );
    KeepForUndo(Edit, std::move(Before), World.GetResource<UiInput>(), World.GetResource<UiTime>().ElapsedSec);
    if (Edit.Changed || CaretBefore != std::tie(State.CaretByte, State.AnchorByte, State.Composition)) {
        State.CaretMovedSec = World.GetResource<UiTime>().ElapsedSec;
    }
    if (Edit.Changed || State.Composition != std::get<2>(CaretBefore)) {
        State.Typed = State.Typed || Edit.Changed;
        AskAction(World, Entity, core::UiTextEdit::Typed, Use);
    }
    if (End == EditEnd::Above || End == EditEnd::Below) {
        AskAction(World, Entity, End == EditEnd::Above ? core::UiTextEdit::Above : core::UiTextEdit::Below, Use);
        return EditEnd::StillEditing;
    }
    if (End == EditEnd::Done) {
        KeepComposition(World, Entity, Field, State, Use);
        AskAction(World, Entity, core::UiTextEdit::Submitted, Use);
        if (Field.ClearOnSubmit) {
            Field.Text.clear();
            State.Typed = false;
            StartEditing(State, 0u, World.GetResource<UiTime>().ElapsedSec);
            ForgetEdits(State);
            return EditEnd::StillEditing;
        }
    }
    if (End == EditEnd::Cancelled && Field.ClearOnCancel && !Field.Text.empty()) {
        Field.Text.clear();
        AskAction(World, Entity, core::UiTextEdit::Typed, Use);
    }
    if (End == EditEnd::ToNextField || End == EditEnd::ToFieldBefore) {
        LeaveField(World, Entity, false, Field, State, Use);
    } else if (End != EditEnd::StillEditing) {
        StopEditing(State);
    }
    return End;
}

void PlaceCaretWithPointer(
    TextInputWorld& World,
    world::EntityId Entity,
    TextInputComponent& Field,
    TextInputRuntimeComponent& State,
    UiInputResult& Use
) {
    const UiInput& Input = World.GetResource<UiInput>();
    const f64 Now = World.GetResource<UiTime>().ElapsedSec;
    const auto* Interaction = World.TryGet<InteractionRuntimeComponent>(Entity);
    const UiInteraction Pointer = Interaction != nullptr ? Interaction->Value : UiInteraction::None;
    if (Pointer != UiInteraction::None && Input.PointerPressed) {
        KeepComposition(World, Entity, Field, State, Use);
        const bool WasEditing = State.Editing;
        const u32 Anchor = State.AnchorByte;
        const bool Twice = WasEditing && Now - State.PressedSec < DoubleClickSec;
        const u32 Caret = CaretByteAt(World, Entity, Field, Input.PointerPixels);
        StartEditing(State, Caret, Now);
        State.ByPointer = true;
        State.PressedSec = Now;
        State.PressedPixels = Input.PointerPixels;
        if (WasEditing && Input.PointerExtends) {
            State.AnchorByte = std::min(Anchor, static_cast<u32>(Field.Text.size()));
        } else if (Twice) {
            State.AnchorByte = PreviousWord(Field.Text, Caret);
            State.CaretByte = NextWord(Field.Text, State.AnchorByte);
        } else if (!WasEditing && Field.SelectOnClick) {
            State.AnchorByte = 0;
            State.CaretByte = static_cast<u32>(Field.Text.size());
        }
    } else if (
        Pointer == UiInteraction::Pressed && Input.PointerDown && State.Editing &&
        glm::length(Input.PointerPixels - State.PressedPixels) >= DragStartPixels
    ) {
        State.PressedPixels = core::Vec2(-DragStartPixels);
        State.CaretByte = CaretByteAt(World, Entity, Field, Input.PointerPixels);
        State.CaretMovedSec = Now;
    }
}

void ReportEditing(
    TextInputWorld& World,
    world::EntityId Entity,
    const TextInputComponent& Field,
    const TextInputRuntimeComponent& State,
    UiInputResult& Use
) {
    Use.TextEditing = true;
    Use.AllInputUsed = true;
    Use.NavigationUsed = true;
    if (const auto* Placed = World.TryGet<NodeRuntimeComponent>(Entity); Placed != nullptr) {
        Use.TextAreaMinPixels = Placed->PositionPixels;
        Use.TextAreaSizePixels = Placed->SizePixels;
        Use.TextCaretOffsetPixels = CaretOffset(World, Entity, *Placed, Field, State);
    }
}

// The field after From, or before it, as they are read: line by line in its list, or else beside it. None at the end.
world::EntityId FindFieldBeside(TextInputWorld& World, world::EntityId From, bool Before) {
    const auto IsList = [&World](world::EntityId At) {
        return World.Has<UiListRuntimeComponent>(At);
    };
    const world::EntityId List = FindSelfOrAncestor(World, world::ParentOf(World, From), IsList);
    const world::EntityId Around = List.IsValid() ? List : world::ParentOf(World, From);
    const auto PlaceOf = [](const NodeRuntimeComponent& Placed) {
        return std::pair(Placed.PositionPixels.y, Placed.PositionPixels.x);
    };
    const auto Start = PlaceOf(World.Get<NodeRuntimeComponent>(From));
    world::EntityId Found{};
    auto FoundPlace = Start;
    World.Each<TextInputComponent, ButtonComponent, NodeRuntimeComponent>([&](world::EntityId Entity,
                                                                              const TextInputComponent&,
                                                                              const ButtonComponent& Button,
                                                                              const NodeRuntimeComponent& Placed) {
        const auto Place = PlaceOf(Placed);
        const bool Ahead = Before ? Place < Start : Place > Start;
        const bool Nearer = !Found.IsValid() || (Before ? Place > FoundPlace : Place < FoundPlace);
        const bool Beside = FindSelfOrAncestor(World, Entity, [Around](world::EntityId At) {
                                return At == Around;
                            }).IsValid();
        if (Ahead && Nearer && Beside && Placed.Shown && !Button.Disabled) {
            Found = Entity;
            FoundPlace = Place;
        }
    });
    return Found;
}

// Typing in the field replaces all of its text.
void MoveEditing(TextInputWorld& World, world::EntityId From, bool Before, InputFocus& Focus, UiInputResult& Use) {
    const world::EntityId Next = FindFieldBeside(World, From, Before);
    Focus.Focused = Next.IsValid() ? World.MakeRef(Next) : world::EntityRef{};
    if (!Next.IsValid()) {
        return;
    }
    const auto& Field = World.Get<TextInputComponent>(Next);
    auto& State = World.Get<TextInputRuntimeComponent>(Next);
    StartEditing(State, static_cast<u32>(Field.Text.size()), World.GetResource<UiTime>().ElapsedSec);
    State.AnchorByte = 0;
    State.ByPointer = true;
    ScrollIntoView(World, Next);
    ReportEditing(World, Next, Field, State, Use);
}

void TextInputSystem(TextInputWorld& World) {
    PLANA_PROFILE_SCOPE("ui.text_input");
    InputFocus& Focus = World.GetResource<InputFocus>();
    UiInputResult& Use = World.GetResource<UiInputResult>();
    const world::EntityId Focused = World.Resolve(Focus.Focused);
    const bool HasModalScreen =
        std::ranges::contains(World.GetResource<UiScreens>().Layers, UiInputMode::Menu, &UiScreenLayer::InputMode);
    EditEnd End = EditEnd::StillEditing;
    World.Each<TextInputComponent, TextInputRuntimeComponent>(
        [&](world::EntityId Entity, TextInputComponent& Field, TextInputRuntimeComponent& State) {
            const auto* Button = World.TryGet<ButtonComponent>(Entity);
            const bool IsFocused = Entity == Focused;
            if (!IsFocused || Button == nullptr || Button->Disabled) {
                LeaveField(World, Entity, IsFocused, Field, State, Use);
                return;
            }
            const bool WasEditing = State.Editing;
            if (WasEditing) {
                End = EditField(World, Entity, Field, State, Use);
            }
            PlaceCaretWithPointer(World, Entity, Field, State, Use);
            if (!WasEditing && !State.Editing && World.GetResource<UiInput>().ConfirmPressed) {
                StartEditing(State, static_cast<u32>(Field.Text.size()), World.GetResource<UiTime>().ElapsedSec);
                State.ByPointer = false;
            }
            if (State.Editing) {
                ReportEditing(World, Entity, Field, State, Use);
            } else if (!HasModalScreen || (WasEditing && State.ByPointer)) {
                Focus.Focused = {};
            }
        }
    );
    if (End == EditEnd::ToNextField || End == EditEnd::ToFieldBefore) {
        MoveEditing(World, Focused, End == EditEnd::ToFieldBefore, Focus, Use);
    }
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
                if (!Field.ReadOnly) {
                    Scroll.OffsetPixels.y = 0.0f;
                }
                return;
            }
            const UiTextInputStyle* Style = World.GetResource<UiStyles>().FindTextInput(Field.Style);
            const f32 CaretWidth = (Style != nullptr ? Style->CaretWidthPixels : 0.0f) * Factor;
            const UiCaretStop Caret =
                FindCaretStop(Text->CaretStops, State.CaretByte + static_cast<u32>(State.Composition.size()));
            const core::Vec2 Applied = Box->ScrollOffsetPixels;
            const core::Vec2 CaretMin = TextOrigin(*Placed) + Applied - TextOrigin(*Box) +
                core::Vec2(Caret.XPixels, static_cast<f32>(Caret.Line) * Text->LineHeightPixels);
            const core::Vec2 CaretMax = CaretMin + core::Vec2(CaretWidth, Text->LineHeightPixels);
            const core::Vec2 Room = Box->InsidePadding().SizePixels;
            const core::Vec2 Offset = glm::max(glm::min(glm::max(Applied, CaretMax - Room), CaretMin), 0.0f) / Factor;
            Scroll.OffsetPixels.x = Offset.x;
            if (Field.MultiLine) {
                Scroll.OffsetPixels.y = Offset.y;
            }
        }
    );
}

}  // namespace

UiCaretStop FindCaretStop(std::span<const UiCaretStop> Stops, u32 Byte) {
    const auto After = std::ranges::upper_bound(Stops, Byte, {}, &UiCaretStop::Byte);
    return After == Stops.begin() ? UiCaretStop{} : *std::prev(After);
}

u32 NearestCaretByte(std::span<const UiCaretStop> Stops, f32 XPixels, u32 Line) {
    u32 Best = 0;
    f32 BestDistance = std::numeric_limits<f32>::max();
    for (const UiCaretStop& Stop : Stops) {
        const f32 Distance = std::abs(Stop.XPixels - XPixels);
        if (Stop.Line == Line && Distance < BestDistance) {
            Best = Stop.Byte;
            BestDistance = Distance;
        }
    }
    return Best;
}

core::Result<void> AddTextInputSystems(UiScheduler& Systems) {
    return Systems.AddSystems({
        world::MakeSystem<UiStage>(
            {.Name = "ui.text_input", .Stage = UiStage::Focus, .After = {"ui.focus"}},
            &TextInputSystem,
            UiWrite
        ),
        world::MakeSystem<UiStage>(
            {.Name = "ui.text_input_view", .Stage = UiStage::PostLayout, .After = {"ui.text_layout"}},
            &TextInputViewSystem
        ),
    });
}

}  // namespace plana::ui
