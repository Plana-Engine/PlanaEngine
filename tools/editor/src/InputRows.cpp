#include "InputRows.h"

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <utility>

#include "EditorShell.h"
#include "plana/core/AsciiText.h"
#include "plana/core/EnumNames.h"

namespace plana::editor {

namespace {

constexpr std::string_view KeysRow = "engine://editor/ui/field_rows/keys.ui.json";
constexpr std::string_view KeysHeadingRow = "engine://editor/ui/field_rows/keys_heading.ui.json";
constexpr std::string_view ImageRow = "engine://editor/ui/field_rows/image.ui.json";

std::string WithoutSpaces(std::string_view Text) {
    std::string Result = core::ToLowerAscii(Text);
    std::erase(Result, ' ');
    return Result;
}

std::vector<std::string> Under(const std::vector<std::string>& Path, std::string_view Key) {
    std::vector<std::string> Result = Path;
    Result.emplace_back(Key);
    return Result;
}

platform::InputKeyList KeysOf(const platform::InputKeyList& Keys, platform::InputDeviceKind Device) {
    platform::InputKeyList Found;
    std::ranges::copy_if(Keys.Keys, std::back_inserter(Found.Keys), [Device](platform::KeyCode Key) {
        return platform::IsGamepadKey(Key) == (Device == platform::InputDeviceKind::Gamepad);
    });
    return Found;
}

template <typename ValueType>
std::vector<core::StringId> SortedNames(const platform::InputNameMap<ValueType>& Map) {
    std::vector<core::StringId> Names;
    for (const auto& [Name, _] : Map) {
        Names.push_back(Name);
    }
    std::ranges::sort(Names, {}, &core::StringId::GetText);
    return Names;
}

class BindingRows {
public:
    BindingRows(
        FieldRows& InRows,
        const FieldSections& InSections,
        const std::optional<std::vector<std::string>>& InAddingKeyTo,
        const EditorShell& InShell
    )
        : Rows(InRows)
        , Sections(InSections)
        , AddingKeyTo(InAddingKeyTo)
        , Shell(InShell) {}

    void AddContext(core::StringId Name, const platform::InputContextBindings& Context) {
        const std::string Text(Name.GetText());
        const bool EngineOwn = Name == platform::FreeFlyCameraInputContext || Name == platform::UiInputContext;
        if (!Rows.AddGroup(
                GroupName(Text),
                Shell.Translate("editor.input.context", {{"name", Text}}),
                Sections,
                !EngineOwn
            )) {
            return;
        }
        const std::vector<std::string> Path{"contexts", Text};
        AddPlainFields(platform::InputContextBindings::DescribeType(), &Context, Path);
        AddKeysHeading();
        if (Context.Move.has_value()) {
            const std::vector<std::string> Move = Under(Path, "move");
            AddKeys(
                Shell.Translate("editor.input.move_forward"),
                Under(Move, "forward"),
                Context.Move->Forward,
                Shell.Translate("editor.input.stick_note")
            );
            AddKeys(
                Shell.Translate("editor.input.move_backward"),
                Under(Move, "backward"),
                Context.Move->Backward,
                Shell.Translate("editor.input.stick_note")
            );
            AddKeys(
                Shell.Translate("editor.input.move_left"),
                Under(Move, "left"),
                Context.Move->Left,
                Shell.Translate("editor.input.stick_note")
            );
            AddKeys(
                Shell.Translate("editor.input.move_right"),
                Under(Move, "right"),
                Context.Move->Right,
                Shell.Translate("editor.input.stick_note")
            );
        }
        for (const core::StringId Action : SortedNames(Context.Actions)) {
            AddKeys(
                std::string(Action.GetText()),
                Under(Under(Path, "actions"), Action.GetText()),
                Context.Actions.at(Action)
            );
        }
        for (const core::StringId AxisName : SortedNames(Context.Axes)) {
            const std::string Axis(AxisName.GetText());
            if (Rows.AddGroup(
                    GroupName(std::format("{}/{}", Text, Axis)),
                    Shell.Translate("editor.input.axis", {{"context", Text}, {"name", Axis}}),
                    Sections
                )) {
                AddAxis(Context.Axes.at(AxisName), Under(Under(Path, "axes"), Axis));
            }
        }
    }

    // The fields of Type that are not maps, lists or structures; those get rows of their own.
    void AddPlainFields(const core::TypeDescriptor& Type, const void* Instance, std::vector<std::string> Path) {
        const FieldSection Section{
            .Owner = std::string(platform::InputBindingsParams::TuningName),
            .Path = std::move(Path),
        };
        for (const core::FieldDescriptor& Field : Type.Fields) {
            if (IsShownField(Field) && Field.Kind != core::FieldKind::Object && Field.Kind != core::FieldKind::Array) {
                Rows.AddField(Section, Field, Instance);
            }
        }
    }

    [[nodiscard]] static std::string GroupName(std::string_view Name) {
        return std::format("{}/{}", platform::InputBindingsParams::TuningName, Name);
    }

private:
    void AddKeysHeading() {
        Rows.Items.push_back(EditorFieldItem{.Template = std::string(KeysHeadingRow)});
        Rows.Sources.push_back(FieldRowSource{.Kind = FieldRowKind::KeysHeading});
    }

    void AddAxis(const platform::InputAxisBinding& Axis, const std::vector<std::string>& Path) {
        AddKeysHeading();
        AddKeys(Shell.Translate("editor.input.positive_keys"), Under(Path, "positive_keys"), Axis.PositiveKeys);
        AddKeys(Shell.Translate("editor.input.negative_keys"), Under(Path, "negative_keys"), Axis.NegativeKeys);
        const core::TypeDescriptor& Type = platform::InputAxisBinding::DescribeType();
        if (const core::FieldDescriptor* const Sources = Type.FindField("sources"); Sources != nullptr) {
            Rows.AddField(
                FieldSection{.Owner = std::string(platform::InputBindingsParams::TuningName), .Path = Path},
                *Sources,
                &Axis
            );
        }
        AddPlainFields(platform::InputAxisBinding::DescribeType(), &Axis, Path);
    }

    void AddKeys(
        std::string Label,
        std::vector<std::string> Path,
        const platform::InputKeyList& Keys,
        std::string_view Note = ""
    ) {
        const bool Waiting = AddingKeyTo == Path;
        const std::string Text = KeyListText(Keys);
        Rows.Items.push_back(
            EditorFieldItem{
                .Template = std::string(KeysRow),
                .Label = Label,
                .LabelStyle = Waiting ? "editor_question" : "editor_body",
                .Tip = std::format(
                    "{}: {}{}",
                    Label,
                    Text.empty() ? Shell.Translate("editor.shortcut.no_key") : Text,
                    Note
                ),
                .X = KeyListText(KeysOf(Keys, platform::InputDeviceKind::KeyboardMouse)),
                .Y = KeyListText(KeysOf(Keys, platform::InputDeviceKind::Gamepad)),
            }
        );
        Rows.Sources.push_back(
            FieldRowSource{
                .Kind = FieldRowKind::Keys,
                .Owner = std::string(platform::InputBindingsParams::TuningName),
                .Path = std::move(Path),
                .Current = core::FieldCodec<platform::InputKeyList>::ToJson(Keys),
            }
        );
    }

    FieldRows& Rows;
    const FieldSections& Sections;
    const std::optional<std::vector<std::string>>& AddingKeyTo;
    const EditorShell& Shell;
};

// The key lists under Value that hold Name, each by its place below the context.
void FindKeyUses(
    const core::Json& Value,
    const core::Json& Name,
    const std::vector<std::string>& At,
    std::vector<std::vector<std::string>>& Found
) {
    if (Value.IsArray() && std::ranges::contains(Value.Elements(), Name)) {
        Found.push_back(At);
    } else if (Value.IsObject()) {
        for (const auto& [Key, Inner] : Value.Members()) {
            FindKeyUses(Inner, Name, Under(At, Key), Found);
        }
    }
}

[[nodiscard]] std::string PickKeyNames(std::string_view Text, bool Known) {
    std::string Picked;
    const core::Json Names = ReadKeyListText(Text);
    for (const core::Json& Name : Names.Elements()) {
        if (core::EnumFromName<platform::KeyCode>(*Name.AsString()).has_value() == Known) {
            Picked += (Picked.empty() ? "" : ", ") + *Name.AsString();
        }
    }
    return Picked;
}

}  // namespace

std::string KeyText(platform::KeyCode Key) {
    std::string_view Name = core::EnumName(Key);
    for (const std::string_view Prefix : {std::string_view("Key"), std::string_view("Digit")}) {
        if (Name.size() == Prefix.size() + 1u && Name.starts_with(Prefix)) {
            return std::string(Name.substr(Prefix.size()));
        }
    }
    std::string Text;
    for (const char Letter : Name) {
        if (!Text.empty() && core::IsAsciiUpper(Letter)) {
            Text += ' ';
        }
        Text += Letter;
    }
    return Text;
}

std::string KeyListText(const platform::InputKeyList& Keys) {
    std::string Text;
    for (const platform::KeyCode Key : Keys.Keys) {
        Text += Text.empty() ? "" : ", ";
        Text += KeyText(Key);
    }
    return Text;
}

core::Json ReadKeyListText(std::string_view Text) {
    core::Json Names = core::Json::MakeArray();
    while (!Text.empty()) {
        const usize Comma = Text.find(',');
        std::string_view Word = Text.substr(0, Comma);
        while (Word.starts_with(' ')) {
            Word.remove_prefix(1);
        }
        Text = Comma == std::string_view::npos ? std::string_view{} : Text.substr(Comma + 1u);
        const std::string Wanted = WithoutSpaces(Word);
        if (Wanted.empty()) {
            continue;
        }
        std::string Name(Word);
        for (const platform::KeyCode Key : core::EnumValues<platform::KeyCode>) {
            if (Wanted == WithoutSpaces(KeyText(Key)) || Wanted == core::ToLowerAscii(core::EnumName(Key))) {
                Name = core::EnumName(Key);
                break;
            }
        }
        Names.PushBack(std::move(Name));
    }
    return Names;
}

std::string ListKeyUses(const core::Json& Bindings, const std::vector<std::string>& Path, const core::Json& Name) {
    constexpr usize ContextDepth = 2;  // "contexts" and the context's name
    if (Path.size() <= ContextDepth) {
        return {};
    }
    const std::vector<std::string> Context(Path.begin(), Path.begin() + ContextDepth);
    std::vector<std::vector<std::string>> Found;
    FindKeyUses(Bindings[Path[0]][Path[1]], Name, Context, Found);
    std::string Text;
    for (const std::vector<std::string>& Use : Found) {
        if (Use != Path) {
            const std::string Owner = Use[ContextDepth] == "actions" ? std::string{} : Use[Use.size() - 2u] + "/";
            Text += (Text.empty() ? "" : ", ") + Owner + Use.back();
        }
    }
    return Text;
}

std::string ListUnknownKeys(std::string_view Text) {
    return PickKeyNames(Text, false);
}

std::string KeepKnownKeys(std::string_view Text) {
    return PickKeyNames(Text, true);
}

core::Json ReplaceDeviceKeys(const core::Json& Current, platform::InputDeviceKind Device, std::string_view Text) {
    using Codec = core::FieldCodec<platform::InputKeyList>;
    const core::Result<platform::InputKeyList> Keys = Codec::FromJson(Current);
    const core::Json Typed = ReadKeyListText(Text);
    if (!Keys || Typed == Codec::ToJson(KeysOf(*Keys, Device))) {
        return Current;
    }
    const bool Gamepad = Device == platform::InputDeviceKind::Gamepad;
    const core::Json Others = Codec::ToJson(
        KeysOf(*Keys, Gamepad ? platform::InputDeviceKind::KeyboardMouse : platform::InputDeviceKind::Gamepad)
    );
    core::Json Names = core::Json::MakeArray();
    for (const core::Json* Part : {Gamepad ? &Others : &Typed, Gamepad ? &Typed : &Others}) {
        for (const core::Json& Name : Part->Elements()) {
            if (!std::ranges::contains(Names.Elements(), Name)) {
                Names.PushBack(Name);
            }
        }
    }
    return Names;
}

void AddInputBindingRows(
    FieldRows& Rows,
    const platform::InputBindingsParams& Bindings,
    const FieldSections& Sections,
    const std::optional<std::vector<std::string>>& AddingKeyTo,
    const EditorShell& Shell
) {
    BindingRows Adder(Rows, Sections, AddingKeyTo, Shell);
    Adder.AddPlainFields(platform::InputBindingsParams::DescribeType(), &Bindings, {});
    std::vector<core::StringId> Names = Bindings.ListContextNames();
    // The game's own contexts first, then the engine's free camera and UI keys.
    std::ranges::stable_partition(Names, [](core::StringId Name) {
        return Name != platform::FreeFlyCameraInputContext && Name != platform::UiInputContext;
    });
    for (const core::StringId Name : Names) {
        Adder.AddContext(Name, Bindings.Contexts.at(Name));
    }
    if (Rows.AddGroup(BindingRows::GroupName("gamepad"), Shell.Translate("editor.input.sticks"), Sections)) {
        Adder.AddPlainFields(platform::GamepadCurveParams::DescribeType(), &Bindings.Gamepad, {"gamepad"});
    }
}

void AddInputPromptRows(
    FieldRows& Rows,
    const platform::InputPromptParams& Prompts,
    const FieldSections& Sections,
    const EditorShell& Shell
) {
    struct Device {
        std::string Label;
        std::string_view Key;
        const std::vector<platform::InputPromptImage>& Images;
    };
    const std::array<Device, 4> Devices{{
        {.Label = Shell.Translate("editor.input.keyboard_mouse"),
         .Key = "keyboard_mouse",
         .Images = Prompts.KeyboardMouse},
        {.Label = "Xbox", .Key = "xbox", .Images = Prompts.Xbox},
        {.Label = "PlayStation", .Key = "play_station", .Images = Prompts.PlayStation},
        {.Label = "Switch", .Key = "switch", .Images = Prompts.Switch},
    }};
    const core::FieldDescriptor* const ImageField = platform::InputPromptImage::DescribeType().FindField("image");
    const std::string Owner(platform::InputPromptParams::TuningName);
    for (const Device& Shown : Devices) {
        if (!Rows.AddGroup(std::format("{}/{}", Owner, Shown.Key), Shown.Label, Sections)) {
            continue;
        }
        for (usize Index = 0; Index < Shown.Images.size(); ++Index) {
            const platform::InputPromptImage& Prompt = Shown.Images[Index];
            Rows.AddField(
                FieldSection{.Owner = Owner, .Path = {std::string(Shown.Key), std::format("{}", Index)}},
                *ImageField,
                &Prompt
            );
            Rows.Items.back().Template = ImageRow;
            Rows.Items.back().Label = KeyText(Prompt.Key);
        }
    }
}

}  // namespace plana::editor
