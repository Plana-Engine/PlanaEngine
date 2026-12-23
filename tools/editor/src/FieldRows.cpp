#include "FieldRows.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

#include "InputRows.h"
#include "plana/core/AsciiText.h"
#include "plana/core/CanonicalJson.h"

namespace plana::editor {

const core::TypeDescriptor& EditorFieldItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorFieldItem>("One row of the Editor's Details, World Settings or Project Settings list")
            .Field("Template", &EditorFieldItem::Template)
            .Field("Label", &EditorFieldItem::Label)
            .Field("LabelStyle", &EditorFieldItem::LabelStyle)
            .Field("Tip", &EditorFieldItem::Tip)
            .Field("Value", &EditorFieldItem::Value)
            .Field("X", &EditorFieldItem::X)
            .Field("Y", &EditorFieldItem::Y)
            .Field("Z", &EditorFieldItem::Z)
            .Field("W", &EditorFieldItem::W)
            .Field("Checked", &EditorFieldItem::Checked)
            .Field("Fraction", &EditorFieldItem::Fraction)
            .Field("Drawing", &EditorFieldItem::Drawing)
            .Field("Options", &EditorFieldItem::Options)
            .Field("Selected", &EditorFieldItem::Selected)
            .Build();
    return Descriptor;
}

namespace {

constexpr std::string_view RowFiles = "engine://editor/ui/field_rows/";
constexpr std::array<core::StringId, 4> AxisActions = {
    "editor.field_x"_id,
    "editor.field_y"_id,
    "editor.field_z"_id,
    "editor.field_w"_id,
};

std::string ShowJsonNumber(const core::Json& Value, bool Single) {
    if (Value.IsInteger()) {
        return std::format("{}", Value.AsI64().value_or(0));
    }
    if (Single) {
        return ShowNumber(Value.AsF32().value_or(0.0f));
    }
    return std::format("{}", Value.AsF64().value_or(0.0));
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
        case core::FieldKind::EntityRef:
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
        case core::FieldKind::EntityRef:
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

// The part of "Group.Field" before the dot; empty for a plain field.
std::string_view GroupOf(const core::FieldDescriptor& Field) {
    const std::string_view Name = Field.CppName;
    const usize Dot = Name.find('.');
    return Dot == std::string_view::npos ? std::string_view{} : Name.substr(0, Dot);
}

// A field's name without its group, which the group's row or the section's header shows.
std::string_view NameInGroup(const core::FieldDescriptor& Field) {
    const std::string_view Name = Field.CppName;
    const usize Dot = Name.find('.');
    return Dot == std::string_view::npos ? Name : Name.substr(Dot + 1u);
}

EditorFieldItem MakeFieldItem(const core::FieldDescriptor& Field, const core::Json& Current) {
    EditorFieldItem Item{
        .Label = SpaceWords(NameInGroup(Field)),
        .Tip = Field.Description.empty() ? Field.JsonKey : std::format("{}: {}", NameInGroup(Field), Field.Description),
    };
    if (const usize Size = VectorSize(Field.Kind); Size > 0) {
        const bool Color = core::HasFieldFlag(Field.Flags, core::FieldFlags::LinearColor);
        Item.Template = FieldRowFile(Color ? "color" : std::format("vector{}", Size));
        Item.Checked = Color && Size == 4u;
        std::array<std::string*, 4> Parts = {&Item.X, &Item.Y, &Item.Z, &Item.W};
        for (usize Index = 0; Index < Size && Index < Current.Size(); ++Index) {
            *Parts[Index] = ShowJsonNumber(Current[Index], Field.Kind != core::FieldKind::WorldPosition64);
        }
        return Item;
    }
    switch (Field.Kind) {
        case core::FieldKind::Bool:
            Item.Template = FieldRowFile("bool");
            Item.Checked = Current.AsBool().value_or(false);
            return Item;
        case core::FieldKind::Enum:
            Item.Template = FieldRowFile("enum");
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
        case core::FieldKind::EntityRef:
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
            Item.Value = ShowJsonNumber(Current, Field.Kind == core::FieldKind::Float32);
            if (const std::optional<Limits> Range = FindLimits(Field); Range.has_value()) {
                Item.Template = FieldRowFile("range");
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

std::string_view Arrow(bool Open) {
    return Open ? "editor.icon.open" : "editor.icon.closed";
}

std::optional<core::Json> ReadTextEdit(const core::FieldDescriptor& Field, const std::string& Text) {
    if (IsNumberKind(Field.Kind)) {
        const std::optional<f64> Number = ParseNumber(Text);
        return Number.has_value() ? NumberValue(Field, *Number) : std::nullopt;
    }
    switch (Field.Kind) {
        case core::FieldKind::String:
        case core::FieldKind::StringId:
        case core::FieldKind::EntityRef:
            return core::Json(Text);
        case core::FieldKind::Array:
        case core::FieldKind::Object: {
            core::Result<core::Json> Parsed = core::Json::Parse(Text);
            return Parsed ? std::optional(*std::move(Parsed)) : std::nullopt;
        }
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

bool FieldRowSource::IsColor() const noexcept {
    return Kind == FieldRowKind::Field && Field != nullptr &&
        core::HasFieldFlag(Field->Flags, core::FieldFlags::LinearColor);
}

bool FieldRowSource::HasLifeKeys() const noexcept {
    return Kind == FieldRowKind::Field && Particle.has_value() && Particle->Shape == ParticleValueShape::Keys;
}

bool FieldRowSource::IsSameField(const FieldRowSource& Other) const noexcept {
    return Field != nullptr && Other.Field != nullptr && Field->JsonKey == Other.Field->JsonKey && Kind == Other.Kind &&
        OwnerKind == Other.OwnerKind && Owner == Other.Owner && Entity == Other.Entity && Path == Other.Path &&
        Particle == Other.Particle;
}

f64 KeepThreeDigits(f64 Value) {
    if (Value == 0.0 || !std::isfinite(Value)) {
        return 0.0;
    }
    const f64 Unit = std::pow(10.0, std::floor(std::log10(std::abs(Value))) - 2.0);
    // Dividing by a whole number keeps 0.3 from becoming 0.30000000000000004.
    return Unit < 1.0 ? std::round(Value / Unit) / std::round(1.0 / Unit) : std::round(Value / Unit) * Unit;
}

std::string SpaceWords(std::string_view Name) {
    const auto IsUpper = [](char Letter) {
        return Letter >= 'A' && Letter <= 'Z';
    };
    std::string Spaced;
    for (usize Index = 0; Index < Name.size(); ++Index) {
        // The last capital of a run starts the next word: "UIScale" is "UI Scale".
        const bool StartsWord = Index > 0u && IsUpper(Name[Index]) &&
            (!IsUpper(Name[Index - 1u]) || (Index + 1u < Name.size() && !IsUpper(Name[Index + 1u])));
        if (StartsWord) {
            Spaced += ' ';
        }
        Spaced += Name[Index];
    }
    return Spaced;
}

std::string ShowNumber(f32 Value) {
    return std::format("{}", Value);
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

std::string FieldRowFile(std::string_view Kind) {
    return std::format("{}{}.ui.json", RowFiles, Kind);
}

void FieldSections::Flip(const std::string& Name) {
    if (Flipped.erase(Name) == 0u) {
        Flipped.insert(Name);
    }
}

bool FieldRows::AddHeader(std::string_view Section, std::string_view Label, const FieldSections& Sections) {
    const bool Open = Sections.IsSectionOpen(Section);
    Items.push_back(
        EditorFieldItem{
            .Template = FieldRowFile("header"),
            .Label = std::string(Label),
            .Value = std::string(Arrow(Open))
        }
    );
    Sources.push_back(FieldRowSource{.Kind = FieldRowKind::Header, .Owner = std::string(Section)});
    return Open;
}

void FieldRows::AddSection(
    const FieldSection& Section,
    const core::TypeDescriptor& Type,
    const void* Instance,
    const FieldSections& Sections
) {
    const bool Open = AddHeader(Section.Section, Section.Label, Sections);
    if (Section.Removable) {
        Items.back().Checked = true;
        Sources.back().OwnerKind = Section.OwnerKind;
        Sources.back().Entity = Section.Entity;
    }
    if (!Open) {
        return;
    }
    const auto AddGroupFields = [&](std::string_view Group) {
        for (const core::FieldDescriptor& Field : Type.Fields) {
            if (IsShownField(Field) && GroupOf(Field) == Group) {
                AddField(Section, Field, Instance);
            }
        }
    };
    std::vector<std::string_view> Groups;
    for (const core::FieldDescriptor& Field : Type.Fields) {
        if (IsShownField(Field) && !std::ranges::contains(Groups, GroupOf(Field))) {
            Groups.push_back(GroupOf(Field));
        }
    }
    if (Groups.size() == 1u) {
        AddGroupFields(Groups.front());
        return;
    }
    AddGroupFields({});
    for (const std::string_view Group : Groups) {
        if (Group.empty()) {
            continue;
        }
        if (AddGroup(std::format("{}/{}", Section.Section, Group), SpaceWords(Group), Sections)) {
            AddGroupFields(Group);
        }
    }
}

bool FieldRows::AddGroup(
    std::string_view Group,
    std::string_view Label,
    const FieldSections& Sections,
    bool StartsOpen
) {
    const bool Open = StartsOpen ? Sections.IsSectionOpen(Group) : Sections.IsGroupOpen(Group);
    Items.push_back(
        EditorFieldItem{
            .Template = FieldRowFile("group"),
            .Label = std::string(Label),
            .Value = std::string(Arrow(Open))
        }
    );
    Sources.push_back(FieldRowSource{.Kind = FieldRowKind::Group, .Owner = std::string(Group)});
    return Open;
}

void FieldRows::AddFields(const FieldSection& Section, const core::TypeDescriptor& Type, const void* Instance) {
    for (const core::FieldDescriptor& Field : Type.Fields) {
        if (IsShownField(Field)) {
            AddField(Section, Field, Instance);
        }
    }
}

void FieldRows::AddField(const FieldSection& Section, const core::FieldDescriptor& Field, const void* Instance) {
    std::vector<std::string> Path = Section.Path;
    Path.push_back(Field.JsonKey);
    AddValue(
        FieldRowSource{
            .Kind = FieldRowKind::Field,
            .OwnerKind = Section.OwnerKind,
            .Owner = Section.Owner,
            .Entity = Section.Entity,
            .Field = &Field,
            .Path = std::move(Path),
            .Current = Field.ReadJson(Instance, core::FieldFilter::Saved),
        }
    );
}

EditorFieldItem& FieldRows::AddValue(FieldRowSource Source) {
    Items.push_back(MakeFieldItem(*Source.Field, Source.Current));
    Sources.push_back(std::move(Source));
    return Items.back();
}

void FieldRows::AddButton(FieldOwnerKind OwnerKind, std::string_view Owner, FieldButton Button, std::string Label) {
    Items.push_back(EditorFieldItem{.Template = FieldRowFile("button"), .Label = std::move(Label)});
    Sources.push_back(
        FieldRowSource{
            .Kind = FieldRowKind::Button,
            .OwnerKind = OwnerKind,
            .Owner = std::string(Owner),
            .Button = Button,
        }
    );
}

bool IsShownField(const core::FieldDescriptor& Field) {
    return Field.PassesFilter(core::FieldFilter::Saved);
}

bool MatchesSearch(std::string_view Text, std::string_view Search) {
    return Search.empty() || core::ToLowerAscii(Text).contains(core::ToLowerAscii(Search));
}

void FieldRows::KeepMatching(std::string_view Search) {
    if (Search.empty()) {
        return;
    }
    // The header or group rows above the current row that are not kept yet: the first row kept under them adds them.
    std::optional<usize> PendingHeader;
    std::optional<usize> PendingGroup;
    std::optional<usize> PendingKeysHeading;
    bool WholeSection = false;
    bool WholeGroup = false;
    FieldRows Kept;
    const auto Keep = [&](std::optional<usize>& Row) {
        if (Row.has_value()) {
            Kept.Items.push_back(Items[*Row]);
            Kept.Sources.push_back(Sources[*Row]);
            Row.reset();
        }
    };
    for (usize Index = 0; Index < Items.size(); ++Index) {
        // A field is also found by its full name, "Group.Field", and a header by its name without spaces.
        const FieldRowSource& Source = Sources[Index];
        std::string_view ExactName;
        if (Source.Field != nullptr) {
            ExactName = Source.Field->CppName;
        } else if (Source.Kind == FieldRowKind::Header) {
            ExactName = Source.Owner;
        }
        const bool Matches = MatchesSearch(Items[Index].Label, Search) || MatchesSearch(ExactName, Search);
        std::optional<usize> Row = Index;
        if (Sources[Index].Kind == FieldRowKind::Header) {
            WholeSection = Matches;
            WholeGroup = false;
            PendingHeader = std::exchange(Row, std::nullopt);
            PendingGroup.reset();
            PendingKeysHeading.reset();
        } else if (Sources[Index].Kind == FieldRowKind::Group) {
            WholeGroup = Matches;
            PendingGroup = std::exchange(Row, std::nullopt);
            PendingKeysHeading.reset();
        } else if (Sources[Index].Kind == FieldRowKind::KeysHeading) {
            PendingKeysHeading = std::exchange(Row, std::nullopt);
        }
        if (Matches || WholeSection || WholeGroup) {
            Keep(PendingHeader);
            Keep(PendingGroup);
            Keep(PendingKeysHeading);
            Keep(Row);
        }
    }
    *this = std::move(Kept);
}

const FieldRowSource* FieldRows::Find(const ui::UiRequestedAction& Action) const {
    return Action.Item.has_value() && *Action.Item < Sources.size() ? &Sources[*Action.Item] : nullptr;
}

core::Json MakeTuningPatch(const core::Json& Live, const std::vector<std::string>& Path, core::Json Value) {
    core::Json Patch{{Path.front(), Live[Path.front()]}};
    core::Json* Place = &Patch;
    for (const std::string& Key : Path) {
        usize Index = 0;
        const bool InList = Place->IsArray() &&
            std::from_chars(Key.data(), Key.data() + Key.size(), Index).ec == std::errc{} && Index < Place->Size();
        Place = InList ? &(*Place)[Index] : &(*Place)[Key];
    }
    *Place = std::move(Value);
    return Patch;
}

std::optional<core::Json> ReadFieldEdit(const FieldRowSource& Row, const ui::UiRequestedAction& Action) {
    if (Row.Kind == FieldRowKind::Keys) {
        const bool Gamepad = Action.Action == "editor.field_y"_id;
        if (Action.Input == 0.0f || (!Gamepad && Action.Action != "editor.field_x"_id)) {
            return std::nullopt;
        }
        const platform::InputDeviceKind Device =
            Gamepad ? platform::InputDeviceKind::Gamepad : platform::InputDeviceKind::KeyboardMouse;
        return ReplaceDeviceKeys(Row.Current, Device, Action.Text);
    }
    if (Row.Kind != FieldRowKind::Field || Row.Field == nullptr) {
        return std::nullopt;
    }
    const core::FieldDescriptor& Field = *Row.Field;
    if (Action.Action == "editor.field_text"_id) {
        return Action.Input != ui::TextInputTyped ? ReadTextEdit(Field, Action.Text) : std::nullopt;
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
    if (Axis == AxisActions.end() || Action.Input == ui::TextInputTyped) {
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
