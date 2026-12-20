#include "FieldRows.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <string>
#include <system_error>
#include <utility>

#include "plana/core/AsciiText.h"
#include "plana/core/CanonicalJson.h"

namespace plana::editor {

const core::TypeDescriptor& EditorFieldItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorFieldItem>("EditorFieldItem", "One row of the Editor's Details or World Settings list")
            .Field("Template", &EditorFieldItem::Template)
            .Field("Label", &EditorFieldItem::Label)
            .Field("Tip", &EditorFieldItem::Tip)
            .Field("Value", &EditorFieldItem::Value)
            .Field("X", &EditorFieldItem::X)
            .Field("Y", &EditorFieldItem::Y)
            .Field("Z", &EditorFieldItem::Z)
            .Field("W", &EditorFieldItem::W)
            .Field("Checked", &EditorFieldItem::Checked)
            .Field("Fraction", &EditorFieldItem::Fraction)
            .Field("Options", &EditorFieldItem::Options)
            .Field("Selected", &EditorFieldItem::Selected)
            .Build();
    return Descriptor;
}

namespace {

constexpr std::string_view RowFiles = "engine://ui/editor/field_rows/";
constexpr std::array<core::StringId, 4> AxisActions = {
    "editor.field_x"_id,
    "editor.field_y"_id,
    "editor.field_z"_id,
    "editor.field_w"_id,
};

std::string RowFile(std::string_view Kind) {
    return std::format("{}{}.ui.json", RowFiles, Kind);
}

// The shortest text that reads back as the same value; Single is true for an f32 field (0.05, not 0.0500000007).
std::string ShowNumber(const core::Json& Value, bool Single) {
    if (Value.IsInteger()) {
        return std::format("{}", Value.AsI64().value_or(0));
    }
    if (Single) {
        return std::format("{}", Value.AsF32().value_or(0.0f));
    }
    return std::format("{}", Value.AsF64().value_or(0.0));
}

std::optional<f64> ParseNumber(std::string_view Text) {
    while (!Text.empty() && Text.front() == ' ') {
        Text.remove_prefix(1);
    }
    while (!Text.empty() && Text.back() == ' ') {
        Text.remove_suffix(1);
    }
    f64 Value = 0.0;
    const auto [End, Error] = std::from_chars(Text.data(), Text.data() + Text.size(), Value);
    if (Error != std::errc{} || End != Text.data() + Text.size() || Text.empty()) {
        return std::nullopt;
    }
    return Value;
}

bool IsNumberKind(core::FieldKind Kind) {
    switch (Kind) {
        case core::FieldKind::Int32:
        case core::FieldKind::UInt32:
        case core::FieldKind::Int64:
        case core::FieldKind::UInt64:
        case core::FieldKind::Float32:
        case core::FieldKind::Float64:
            return true;
        case core::FieldKind::Bool:
        case core::FieldKind::String:
        case core::FieldKind::Vector2:
        case core::FieldKind::Vector3:
        case core::FieldKind::Vector4:
        case core::FieldKind::Quaternion:
        case core::FieldKind::WorldPosition64:
        case core::FieldKind::Uuid:
        case core::FieldKind::Enum:
        case core::FieldKind::Array:
        case core::FieldKind::Object:
        case core::FieldKind::StringId:
            return false;
    }
    return false;
}

bool IsWholeKind(core::FieldKind Kind) {
    return Kind == core::FieldKind::Int32 || Kind == core::FieldKind::UInt32 || Kind == core::FieldKind::Int64 ||
        Kind == core::FieldKind::UInt64;
}

usize VectorSize(core::FieldKind Kind) {
    switch (Kind) {
        case core::FieldKind::Vector2:
            return 2;
        case core::FieldKind::Vector3:
        case core::FieldKind::Quaternion:
        case core::FieldKind::WorldPosition64:
            return 3;
        case core::FieldKind::Vector4:
            return 4;
        case core::FieldKind::Bool:
        case core::FieldKind::Int32:
        case core::FieldKind::UInt32:
        case core::FieldKind::Int64:
        case core::FieldKind::UInt64:
        case core::FieldKind::Float32:
        case core::FieldKind::Float64:
        case core::FieldKind::String:
        case core::FieldKind::Uuid:
        case core::FieldKind::Enum:
        case core::FieldKind::Array:
        case core::FieldKind::Object:
        case core::FieldKind::StringId:
            return 0;
    }
    return 0;
}

// A number stored as the field's kind: whole kinds round, and a value outside the field's limits is refused.
std::optional<core::Json> NumberValue(const core::FieldDescriptor& Field, f64 Value) {
    if (IsWholeKind(Field.Kind)) {
        Value = std::round(Value);
    }
    if (!core::FieldDescriptor::CheckLimits(Field.Minimum, Field.Maximum, core::Json(Value))) {
        return std::nullopt;
    }
    if (Field.Kind == core::FieldKind::UInt32 || Field.Kind == core::FieldKind::UInt64) {
        return Value < 0.0 ? std::nullopt : std::optional<core::Json>(core::Json(static_cast<u64>(Value)));
    }
    if (IsWholeKind(Field.Kind)) {
        return core::Json(static_cast<i64>(Value));
    }
    return core::Json(Value);
}

struct Limits {
    f64 Minimum = 0.0;
    f64 Maximum = 0.0;
};

// A number field's limits when it has both, so a slider can show it.
std::optional<Limits> FindLimits(const core::FieldDescriptor& Field) {
    if (!Field.Minimum.has_value() || !Field.Maximum.has_value() || *Field.Maximum <= *Field.Minimum) {
        return std::nullopt;
    }
    return Limits{.Minimum = *Field.Minimum, .Maximum = *Field.Maximum};
}

EditorFieldItem MakeFieldItem(const core::FieldDescriptor& Field, const core::Json& Current, bool Editable) {
    EditorFieldItem Item{
        .Label = Field.CppName,
        .Tip = Field.Description.empty() ? Field.JsonKey : Field.Description,
    };
    if (!Editable) {
        Item.Template = RowFile("readonly");
        Item.Value = Current.IsString() ? *Current.AsString() : core::ToCompactJsonText(Current);
        return Item;
    }
    if (const usize Size = VectorSize(Field.Kind); Size > 0) {
        Item.Template = RowFile(std::format("vector{}", Size));
        std::array<std::string*, 4> Parts = {&Item.X, &Item.Y, &Item.Z, &Item.W};
        for (usize Index = 0; Index < Size && Index < Current.Size(); ++Index) {
            *Parts[Index] = ShowNumber(Current[Index], Field.Kind != core::FieldKind::WorldPosition64);
        }
        if (Field.Kind == core::FieldKind::Quaternion) {
            Item.Label = Field.CppName + " (pitch, yaw, roll deg)";
        }
        return Item;
    }
    switch (Field.Kind) {
        case core::FieldKind::Bool:
            Item.Template = RowFile("bool");
            Item.Checked = Current.AsBool().value_or(false);
            return Item;
        case core::FieldKind::Enum:
            Item.Template = RowFile("enum");
            Item.Value = Current.IsString() ? *Current.AsString() : "";
            for (const core::EnumEntry& Option : Field.EnumOptions) {
                if (Option.Name == Item.Value) {
                    Item.Selected = static_cast<u32>(Item.Options.size());
                }
                Item.Options.push_back(Option.Name);
            }
            return Item;
        case core::FieldKind::String:
        case core::FieldKind::StringId:
        case core::FieldKind::Uuid:
            Item.Value = Current.IsString() ? *Current.AsString() : "";
            return Item;
        case core::FieldKind::Array:
        case core::FieldKind::Object:
            Item.Value = core::ToCompactJsonText(Current);
            return Item;
        case core::FieldKind::Int32:
        case core::FieldKind::UInt32:
        case core::FieldKind::Int64:
        case core::FieldKind::UInt64:
        case core::FieldKind::Float32:
        case core::FieldKind::Float64:
            Item.Value = ShowNumber(Current, Field.Kind == core::FieldKind::Float32);
            if (const std::optional<Limits> Range = FindLimits(Field); Range.has_value()) {
                Item.Template = RowFile("range");
                const f64 Span = Range->Maximum - Range->Minimum;
                Item.Fraction =
                    static_cast<f32>(std::clamp((Current.AsF64().value_or(0.0) - Range->Minimum) / Span, 0.0, 1.0));
            }
            return Item;
        case core::FieldKind::Vector2:
        case core::FieldKind::Vector3:
        case core::FieldKind::Vector4:
        case core::FieldKind::Quaternion:
        case core::FieldKind::WorldPosition64:
            return Item;
    }
    return Item;
}

std::optional<core::Json> ReadTextEdit(const core::FieldDescriptor& Field, const std::string& Text) {
    if (IsNumberKind(Field.Kind)) {
        const std::optional<f64> Number = ParseNumber(Text);
        return Number.has_value() ? NumberValue(Field, *Number) : std::nullopt;
    }
    switch (Field.Kind) {
        case core::FieldKind::String:
        case core::FieldKind::StringId:
        case core::FieldKind::Uuid:
            return core::Json(Text);
        case core::FieldKind::Array:
        case core::FieldKind::Object:
            return core::Json::Parse(Text);
        case core::FieldKind::Bool:
        case core::FieldKind::Int32:
        case core::FieldKind::UInt32:
        case core::FieldKind::Int64:
        case core::FieldKind::UInt64:
        case core::FieldKind::Float32:
        case core::FieldKind::Float64:
        case core::FieldKind::Vector2:
        case core::FieldKind::Vector3:
        case core::FieldKind::Vector4:
        case core::FieldKind::Quaternion:
        case core::FieldKind::WorldPosition64:
        case core::FieldKind::Enum:
            return std::nullopt;
    }
    return std::nullopt;
}

}  // namespace

void FieldRows::AddHeader(std::string_view Owner, bool Open) {
    Items.push_back(
        EditorFieldItem{.Template = RowFile("header"), .Label = std::string(Owner), .Value = Open ? "▼" : "▶"}
    );
    Sources.push_back(FieldRowSource{.Kind = FieldRowKind::Header, .Owner = std::string(Owner)});
}

void FieldRows::AddFields(
    std::string_view Owner,
    const core::TypeDescriptor& Type,
    const void* Instance,
    bool Editable
) {
    for (const core::FieldDescriptor& Field : Type.Fields) {
        core::Json Current = Field.ReadJson(Instance);
        Items.push_back(MakeFieldItem(Field, Current, Editable && Field.PassesFilter(core::FieldFilter::Editable)));
        Sources.push_back(
            FieldRowSource{
                .Kind = FieldRowKind::Field,
                .Owner = std::string(Owner),
                .Field = &Field,
                .Current = std::move(Current),
            }
        );
    }
}

void FieldRows::AddButton(std::string_view Owner, std::string Label) {
    Items.push_back(EditorFieldItem{.Template = RowFile("button"), .Label = std::move(Label)});
    Sources.push_back(FieldRowSource{.Kind = FieldRowKind::Button, .Owner = std::string(Owner)});
}

void FieldRows::AddNote(std::string Label, std::string Value) {
    Items.push_back(
        EditorFieldItem{.Template = RowFile("readonly"), .Label = std::move(Label), .Value = std::move(Value)}
    );
    Sources.push_back(FieldRowSource{.Kind = FieldRowKind::Note});
}

bool MatchesSearch(std::string_view Text, std::string_view Search) {
    return Search.empty() || core::ToLowerAscii(Text).contains(core::ToLowerAscii(Search));
}

void FieldRows::KeepMatching(std::string_view Search) {
    if (Search.empty()) {
        return;
    }
    FieldRows Kept;
    usize Index = 0;
    while (Index < Items.size()) {
        // One section: a header (or the rows before the first header) and the rows up to the next header.
        usize End = Index + 1u;
        while (End < Items.size() && Sources[End].Kind != FieldRowKind::Header) {
            ++End;
        }
        const bool HasHeader = Sources[Index].Kind == FieldRowKind::Header;
        const bool WholeSection = HasHeader && MatchesSearch(Items[Index].Label, Search);
        const usize HeaderAt = Kept.Items.size();
        if (HasHeader) {
            Kept.Items.push_back(Items[Index]);
            Kept.Sources.push_back(Sources[Index]);
        }
        for (usize Row = HasHeader ? Index + 1u : Index; Row < End; ++Row) {
            if (WholeSection || MatchesSearch(Items[Row].Label, Search)) {
                Kept.Items.push_back(Items[Row]);
                Kept.Sources.push_back(Sources[Row]);
            }
        }
        if (HasHeader && !WholeSection && Kept.Items.size() == HeaderAt + 1u) {
            Kept.Items.pop_back();
            Kept.Sources.pop_back();
        }
        Index = End;
    }
    *this = std::move(Kept);
}

const FieldRowSource* FieldRows::Find(const ui::UiRequestedAction& Action) const {
    return Action.Item.has_value() && *Action.Item < Sources.size() ? &Sources[*Action.Item] : nullptr;
}

std::optional<core::Json> ReadFieldEdit(const FieldRowSource& Row, const ui::UiRequestedAction& Action) {
    if (Row.Kind != FieldRowKind::Field || Row.Field == nullptr) {
        return std::nullopt;
    }
    const core::FieldDescriptor& Field = *Row.Field;
    // Input 0 is a keystroke; Enter (1) and leaving the field (2) both apply the text.
    if (Action.Action == "editor.field_text"_id) {
        return Action.Input != 0.0f ? ReadTextEdit(Field, Action.Text) : std::nullopt;
    }
    if (Action.Action == "editor.field_bool"_id) {
        return core::Json(Action.Input != 0.0f);
    }
    if (Action.Action == "editor.field_slider"_id) {
        const std::optional<Limits> Range = FindLimits(Field);
        return Range.has_value()
            ? NumberValue(Field, Range->Minimum + (static_cast<f64>(Action.Input) * (Range->Maximum - Range->Minimum)))
            : std::nullopt;
    }
    if (Action.Action == "editor.field_enum"_id) {
        const auto Index = static_cast<usize>(std::max(Action.Input, 0.0f));
        return Index < Field.EnumOptions.size() ? std::optional(core::Json(Field.EnumOptions[Index].Name))
                                                : std::nullopt;
    }
    const auto Axis = std::ranges::find(AxisActions, Action.Action);
    if (Axis == AxisActions.end() || Action.Input == 0.0f) {
        return std::nullopt;
    }
    const auto Part = static_cast<usize>(Axis - AxisActions.begin());
    const std::optional<f64> Number = ParseNumber(Action.Text);
    if (!Number.has_value() || !Row.Current.IsArray() || Part >= Row.Current.Size()) {
        return std::nullopt;
    }
    core::Json Changed = Row.Current;
    Changed[Part] = core::Json(*Number);
    return Changed;
}

}  // namespace plana::editor
