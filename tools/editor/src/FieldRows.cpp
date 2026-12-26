#include "FieldRows.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>

#include "InputRows.h"
#include "plana/core/AsciiText.h"
#include "plana/core/CanonicalJson.h"

namespace plana::editor {

const core::TypeDescriptor& EditorFieldItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorFieldItem>("One row of the Editor's Details, Env. Mixer or Project Settings list")
            .Field("Key", &EditorFieldItem::Key)
            .Field("Template", &EditorFieldItem::Template)
            .Field("Label", &EditorFieldItem::Label)
            .Field("LabelStyle", &EditorFieldItem::LabelStyle)
            .Field("Tip", &EditorFieldItem::Tip)
            .Field("Note", &EditorFieldItem::Note)
            .Field("Value", &EditorFieldItem::Value)
            .Field("ValueStyle", &EditorFieldItem::ValueStyle)
            .Field("Unit", &EditorFieldItem::Unit)
            .Field("X", &EditorFieldItem::X)
            .Field("Y", &EditorFieldItem::Y)
            .Field("Z", &EditorFieldItem::Z)
            .Field("W", &EditorFieldItem::W)
            .Field("Checked", &EditorFieldItem::Checked)
            .Field("IsOptional", &EditorFieldItem::IsOptional)
            .Field("IsSet", &EditorFieldItem::IsSet)
            .Field("CanReset", &EditorFieldItem::CanReset)
            .Field("Fraction", &EditorFieldItem::Fraction)
            .Field("Endless", &EditorFieldItem::Endless)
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
constexpr std::array<core::StringId, 4> AxisDrags = {
    "editor.field_drag_x"_id,
    "editor.field_drag_y"_id,
    "editor.field_drag_z"_id,
    "editor.field_drag_w"_id,
};

// A field is as wide as this many characters; a longer number would lose its end, and with it an exponent.
std::string ShortenNumber(std::string Exact) {
    constexpr usize FieldCharacters = 10;
    const std::optional<f64> Value = ParseNumber(Exact);
    if (Value.has_value() && Exact.contains('e') && std::abs(*Value) >= 1.0 && std::abs(*Value) < 1e15) {
        return std::format("{:.0f}", *Value);
    }
    if (Exact.size() <= FieldCharacters || !Value.has_value()) {
        return Exact;
    }
    if (std::abs(*Value) < 0.001) {
        return std::format("{:.3g}", *Value);
    }
    std::string Rounded = std::format("{:.6f}", *Value);
    Rounded.erase(Rounded.find_last_not_of('0') + 1u);
    if (Rounded.ends_with('.')) {
        Rounded.pop_back();
    }
    return Rounded;
}

std::string ShowJsonNumber(const core::Json& Value, bool Single) {
    if (Value.IsInteger()) {
        return std::format("{}", Value.AsI64().value_or(0));
    }
    if (Single) {
        return ShowNumber(Value.AsF32().value_or(0.0f));
    }
    return ShortenNumber(std::format("{}", Value.AsF64().value_or(0.0)));
}

// A file by its name alone, because a list is too narrow for paths; two files of one name keep theirs.
std::string ShowOption(std::span<const core::EnumEntry> Options, std::string_view Option) {
    const auto NameOf = [](std::string_view Path) {
        return Path.contains("://") ? Path.substr(Path.rfind('/') + 1u) : Path;
    };
    const std::ptrdiff_t Alike = std::ranges::count_if(Options, [&](const core::EnumEntry& Other) {
        return NameOf(Other.Name) == NameOf(Option);
    });
    return std::string(Alike > 1 ? Option : NameOf(Option));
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

bool IsAngle(const core::FieldDescriptor& Field) {
    return Field.Kind == core::FieldKind::Quaternion || Field.JsonKey.ends_with("_deg");
}

struct Limits {
    f64 Minimum = std::numeric_limits<f64>::lowest();
    f64 Maximum = std::numeric_limits<f64>::max();
};

// What a number of the field's kind can hold, within the field's own limits.
Limits FindTypedLimits(const core::FieldDescriptor& Field) {
    Limits Range;
    switch (Field.Kind) {
        case core::FieldKind::Int32:
            Range = {.Minimum = std::numeric_limits<i32>::min(), .Maximum = std::numeric_limits<i32>::max()};
            break;
        case core::FieldKind::UInt32:
            Range = {.Minimum = 0.0, .Maximum = std::numeric_limits<u32>::max()};
            break;
        case core::FieldKind::Int64:
            // The largest f64 below 2^63; the one below 2^64 follows.
            Range = {.Minimum = -9223372036854774784.0, .Maximum = 9223372036854774784.0};
            break;
        case core::FieldKind::UInt64:
            Range = {.Minimum = 0.0, .Maximum = 18446744073709549568.0};
            break;
        case core::FieldKind::Float32:
            Range = {.Minimum = std::numeric_limits<f32>::lowest(), .Maximum = std::numeric_limits<f32>::max()};
            break;
        case core::FieldKind::Bool:
        case core::FieldKind::Float64:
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
            break;
    }
    return {
        .Minimum = std::max(Range.Minimum, Field.Minimum.value_or(Range.Minimum)),
        .Maximum = std::min(Range.Maximum, Field.Maximum.value_or(Range.Maximum)),
    };
}

// A number stored as the field's kind: whole kinds round, and a value outside the field's limits is refused.
std::optional<core::Json> NumberValue(const core::FieldDescriptor& Field, f64 Value) {
    if (IsWholeKind(Field.Kind)) {
        Value = std::round(Value);
    }
    const Limits Range = FindTypedLimits(Field);
    if (!(Value >= Range.Minimum && Value <= Range.Maximum)) {
        return std::nullopt;
    }
    if (Field.Kind == core::FieldKind::UInt32 || Field.Kind == core::FieldKind::UInt64) {
        return core::Json(static_cast<u64>(Value));
    }
    if (IsWholeKind(Field.Kind)) {
        return core::Json(static_cast<i64>(Value));
    }
    return core::Json(Value);
}

// What a number field's slider spans: the values people usually pick, else the field's limits when it has both.
std::optional<Limits> FindSliderLimits(const core::FieldDescriptor& Field) {
    if (Field.SliderMinimum.has_value() && Field.SliderMaximum.has_value()) {
        return Limits{.Minimum = *Field.SliderMinimum, .Maximum = *Field.SliderMaximum};
    }
    if (!Field.Minimum.has_value() || !Field.Maximum.has_value() || *Field.Maximum <= *Field.Minimum) {
        return std::nullopt;
    }
    return Limits{.Minimum = *Field.Minimum, .Maximum = *Field.Maximum};
}

// Rounded to about a thousandth of the span, so a drag writes 0.732 and not every digit of the pointer's place.
f64 SliderNumber(const Limits& Range, f32 Fraction) {
    const f64 Span = Range.Maximum - Range.Minimum;
    const f64 PerUnit = std::pow(10.0, 3.0 - std::ceil(std::log10(Span)));
    const f64 Number = Range.Minimum + (static_cast<f64>(Fraction) * Span);
    // Dividing by a whole number keeps 0.3 from becoming 0.30000000000000004.
    const f64 Rounded = PerUnit >= 1.0 ? std::round(Number * std::round(PerUnit)) / std::round(PerUnit)
                                       : std::round(Number * PerUnit) / PerUnit;
    return std::clamp(Rounded, Range.Minimum, Range.Maximum);
}

// The part of "Group.Field" before the dot; empty for a plain field.
std::string_view GroupOf(const core::FieldDescriptor& Field) {
    const std::string_view Name = Field.CppName;
    const usize Dot = Name.find('.');
    return Dot == std::string_view::npos ? std::string_view{} : Name.substr(0, Dot);
}

// Unit words of field names and their signs.
constexpr std::array<std::pair<std::string_view, std::string_view>, 18> UnitSigns{{
    {"M", "m"},
    {"Mm", "mm"},
    {"Sec", "s"},
    {"Ms", "ms"},
    {"Hz", "Hz"},
    {"Deg", "°"},
    {"Rad", "rad"},
    {"Mps", "m/s"},
    {"Mps2", "m/s²"},
    {"Kg", "kg"},
    {"Nm", "N·m"},
    {"Lux", "lux"},
    {"Lm", "lm"},
    {"Nits", "nits"},
    {"Ev", "EV"},
    {"Db", "dB"},
    {"Pixels", "px"},
    {"Percent", "%"},
}};

std::string_view FindUnitSign(std::string_view Word) {
    const auto Found = std::ranges::find(UnitSigns, Word, &std::pair<std::string_view, std::string_view>::first);
    return Found != UnitSigns.end() ? Found->second : std::string_view{};
}

// Takes the last word off Spaced, a name with spaces; empty when only one word is left.
std::string_view TakeLastWord(std::string_view& Spaced) {
    const usize Space = Spaced.rfind(' ');
    if (Space == std::string_view::npos) {
        return {};
    }
    const std::string_view Word = Spaced.substr(Space + 1u);
    Spaced = Spaced.substr(0, Space);
    return Word;
}

constexpr std::string_view AdvancedGroup = "Advanced";

// The closable row a field stands under. A plain advanced field joins the section's Advanced row, where a group named
// Advanced also is.
std::string_view RowGroupOf(const core::FieldDescriptor& Field) {
    const std::string_view Group = GroupOf(Field);
    return Group.empty() && core::HasFieldFlag(Field.Flags, core::FieldFlags::Advanced) ? AdvancedGroup : Group;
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
        // The narrow fields of a vector have no room for the unit.
        if (const NameAndUnit Split = SplitUnit(NameInGroup(Field)); !Split.Unit.empty()) {
            Item.Label = std::format("{} ({})", Split.Name, Split.Unit);
        }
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
                Item.Options.push_back(ShowOption(Field.EnumOptions, Option.Name));
            }
            if (Item.Value.contains("://")) {
                Item.Tip += (Item.Tip.empty() ? "" : "\n") + Item.Value;
            }
            return Item;
        case core::FieldKind::String:
        case core::FieldKind::StringId:
            Item.Value = Current.IsString() ? *Current.AsString() : "";
            return Item;
        case core::FieldKind::EntityRef:
            Item.Template = FieldRowFile("pick");
            Item.Checked = true;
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
        case core::FieldKind::Float64: {
            Item.Value = ShowJsonNumber(Current, Field.Kind == core::FieldKind::Float32);
            NameAndUnit Split = SplitUnit(NameInGroup(Field));
            Item.Label = std::move(Split.Name);
            Item.Unit = std::move(Split.Unit);
            if (const std::optional<Limits> Range = FindSliderLimits(Field); Range.has_value()) {
                Item.Template = FieldRowFile("range");
                const f64 Span = Range->Maximum - Range->Minimum;
                Item.Fraction =
                    static_cast<f32>(std::clamp((Current.AsF64().value_or(0.0) - Range->Minimum) / Span, 0.0, 1.0));
            }
            return Item;
        }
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
            return core::Json(Text);
        case core::FieldKind::Array:
        case core::FieldKind::Object: {
            core::Result<core::Json> Parsed = core::Json::Parse(Text);
            if (!Parsed) {
                return std::nullopt;
            }
            return *std::move(Parsed);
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
        case core::FieldKind::EntityRef:
        case core::FieldKind::Enum:
            return std::nullopt;
    }
    return std::nullopt;
}

// How deep a row that has rows under it stands, outermost 0; nothing for any other row.
std::optional<usize> DepthOf(FieldRowKind Kind) {
    switch (Kind) {
        case FieldRowKind::Header:
            return 0;
        case FieldRowKind::Group:
            return 1;
        case FieldRowKind::Subgroup:
            return 2;
        case FieldRowKind::KeysHeading:
            return 3;
        case FieldRowKind::Field:
        case FieldRowKind::Keys:
        case FieldRowKind::Button:
            return std::nullopt;
    }
    return std::nullopt;
}

}  // namespace

bool FieldRowSource::OpensRows() const noexcept {
    return Kind == FieldRowKind::Header || Kind == FieldRowKind::Group || Kind == FieldRowKind::Subgroup;
}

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

NameAndUnit SplitUnit(std::string_view CppName) {
    std::string Spaced = SpaceWords(CppName);
    std::string_view Name = Spaced;
    const std::string_view Sign = FindUnitSign(TakeLastWord(Name));
    if (Sign.empty()) {
        return {.Name = std::move(Spaced)};
    }
    std::string Unit(Sign);
    std::string_view BeforePer = Name;
    if (TakeLastWord(BeforePer) == "Per") {
        std::string_view BeforeUnit = BeforePer;
        const std::string_view Upper = FindUnitSign(TakeLastWord(BeforeUnit));
        Unit = std::format("{}/{}", Upper.empty() ? "1" : Upper, Sign);
        Name = Upper.empty() ? BeforePer : BeforeUnit;
    }
    return {.Name = std::string(Name), .Unit = std::move(Unit)};
}

std::string ShowNumber(f32 Value) {
    return ShortenNumber(std::format("{}", Value));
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
    std::vector<std::string_view> Groups;
    for (const core::FieldDescriptor& Field : Type.Fields) {
        if (IsShownField(Field) && !std::ranges::contains(Groups, RowGroupOf(Field))) {
            Groups.push_back(RowGroupOf(Field));
        }
    }
    if (Groups.size() == 1u) {
        AddGroupFields(Section, Type, Instance, Groups.front(), Sections);
        return;
    }
    std::ranges::stable_partition(Groups, [](std::string_view Group) {
        return Group != AdvancedGroup;
    });
    AddGroupFields(Section, Type, Instance, {}, Sections);
    for (const std::string_view Group : Groups) {
        if (Group.empty()) {
            continue;
        }
        if (AddGroup(std::format("{}/{}", Section.Section, Group), SpaceWords(Group), Sections)) {
            AddGroupFields(Section, Type, Instance, Group, Sections);
        }
    }
}

void FieldRows::AddGroupFields(
    const FieldSection& Section,
    const core::TypeDescriptor& Type,
    const void* Instance,
    std::string_view Group,
    const FieldSections& Sections
) {
    const auto IsUnderSubgroup = [Group](const core::FieldDescriptor& Field) {
        return Group != AdvancedGroup && core::HasFieldFlag(Field.Flags, core::FieldFlags::Advanced);
    };
    const auto AddThose = [&](bool UnderSubgroup) {
        for (const core::FieldDescriptor& Field : Type.Fields) {
            if (IsShownField(Field) && RowGroupOf(Field) == Group && IsUnderSubgroup(Field) == UnderSubgroup) {
                AddField(Section, Field, Instance);
            }
        }
    };
    AddThose(false);
    const bool HasSubgroup = std::ranges::any_of(Type.Fields, [&](const core::FieldDescriptor& Field) {
        return IsShownField(Field) && RowGroupOf(Field) == Group && IsUnderSubgroup(Field);
    });
    if (!HasSubgroup) {
        return;
    }
    const std::string Name = std::format("{}/{}/{}", Section.Section, Group, AdvancedGroup);
    const bool Open = AddGroup(Name, AdvancedGroup, Sections);
    Items.back().Template = FieldRowFile("subgroup");
    Sources.back().Kind = FieldRowKind::Subgroup;
    if (Open) {
        AddThose(true);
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

void FieldRowSource::ReadField(const core::FieldDescriptor& Shown, const void* Instance) {
    Field = &Shown;
    Current = Shown.ReadJson(Instance, core::FieldFilter::Saved);
    Unset = Shown.ValueWhenSet.has_value() && Current.IsNull();
    if (Unset) {
        Current = *Shown.ValueWhenSet;
    }
}

std::string TypedAngles::KeyOf(const FieldRowSource& Row) {
    std::string Key = std::format("{} {}", Row.Entity.value_or(core::Uuid{}).ToString(), Row.Owner);
    for (const std::string& Step : Row.Path) {
        Key += " " + Step;
    }
    return Key;
}

void TypedAngles::Remember(const FieldRowSource& Row, const core::Json& Typed) {
    if (Row.Field != nullptr && Row.Field->Kind == core::FieldKind::Quaternion) {
        Angles.insert_or_assign(KeyOf(Row), Typed);
    }
}

void TypedAngles::Show(FieldRowSource& Row) const {
    if (Row.Field == nullptr || Row.Field->Kind != core::FieldKind::Quaternion) {
        return;
    }
    const auto Found = Angles.find(KeyOf(Row));
    if (Found == Angles.end()) {
        return;
    }
    const core::Result<core::Quat> Typed = core::FieldCodec<core::Quat>::FromJson(Found->second);
    const core::Result<core::Quat> Held = core::FieldCodec<core::Quat>::FromJson(Row.Current);
    constexpr f32 SameRotationDot = 0.9999999f;
    if (Typed && Held && std::abs(glm::dot(*Typed, *Held)) > SameRotationDot) {
        Row.Current = Found->second;
    }
}

void FieldRows::AddField(const FieldSection& Section, const core::FieldDescriptor& Field, const void* Instance) {
    std::vector<std::string> Path = Section.Path;
    Path.push_back(Field.JsonKey);
    FieldRowSource Source{
        .Kind = FieldRowKind::Field,
        .OwnerKind = Section.OwnerKind,
        .Owner = Section.Owner,
        .Entity = Section.Entity,
        .Path = std::move(Path),
    };
    Source.ReadField(Field, Instance);
    if (Section.Angles != nullptr) {
        Section.Angles->Show(Source);
    }
    const bool Unset = Source.Unset;
    EditorFieldItem& Item = AddValue(std::move(Source));
    Item.IsOptional = Field.ValueWhenSet.has_value();
    Item.IsSet = !Unset;
    if (Unset) {
        Item.LabelStyle = "editor_muted";
    }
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
    return Field.PassesFilter(core::FieldFilter::InFile);
}

bool MatchesSearch(std::string_view Text, std::string_view Search) {
    const std::string Lower = core::ToLowerAscii(Text);
    return std::ranges::all_of(std::views::split(core::ToLowerAscii(Search), ' '), [&Lower](const auto& Word) {
        return Lower.contains(std::string_view(Word));
    });
}

void FieldRows::WriteKeys() {
    std::unordered_map<std::string, u32> Uses;
    for (const auto& [Item, Source] : std::views::zip(Items, Sources)) {
        Item.Key = std::format(
            "{}|{}|{}|{}",
            std::to_underlying(Source.Kind),
            Source.Entity.has_value() ? Source.Entity->ToString() : std::string(),
            Source.Owner,
            std::to_underlying(Source.Button)
        );
        const auto AddNames = [&Item](const std::vector<std::string>& Names) {
            for (const std::string& Name : Names) {
                Item.Key += '|';
                Item.Key += Name;
            }
        };
        AddNames(Source.Path);
        if (Source.Particle.has_value()) {
            AddNames({Source.Particle->Emitter, std::to_string(Source.Particle->Part)});
            AddNames(Source.Particle->Section);
        }
        // Rows that hold no value of their own, such as two headings of one owner, can still be alike.
        if (const u32 Before = Uses[Item.Key]++; Before > 0u) {
            Item.Key += std::format("|#{}", Before);
        }
    }
}

void FieldRows::OfferReset(usize First, const core::Json& StartValues) {
    for (usize Index = First; Index < Items.size(); ++Index) {
        FieldRowSource& Source = Sources[Index];
        if (Source.Kind != FieldRowKind::Field || Source.Path.size() != 1u) {
            continue;
        }
        const core::Json* const Start = StartValues.Find(Source.Path.front());
        core::Json StartValue = Start != nullptr ? *Start : core::Json();
        if (StartValue != (Source.Unset ? core::Json() : Source.Current)) {
            Source.StartValue = std::move(StartValue);
            Items[Index].CanReset = true;
        }
    }
}

void FieldRows::KeepMatching(std::string_view Search) {
    if (Search.empty()) {
        return;
    }
    // Per depth (DepthOf), the row above the current one that is not kept yet, and whether its name matches. The first
    // row kept under such rows adds them.
    std::array<std::optional<usize>, 4> Pending;
    std::array<bool, 4> Whole{};
    FieldRows Kept;
    const auto Keep = [&](usize Row) {
        Kept.Items.push_back(Items[Row]);
        Kept.Sources.push_back(Sources[Row]);
    };
    for (usize Index = 0; Index < Items.size(); ++Index) {
        // A field is also found by its full name, "Group.Field", and a header by its component's name.
        const FieldRowSource& Source = Sources[Index];
        std::string_view ExactName;
        if (Source.Field != nullptr) {
            ExactName = Source.Field->CppName;
        } else if (Source.Kind == FieldRowKind::Header) {
            ExactName = std::string_view(Source.Owner).substr(Source.Owner.rfind('/') + 1u);
        }
        const bool Matches = MatchesSearch(Items[Index].Label, Search) || MatchesSearch(ExactName, Search) ||
            MatchesSearch(SpaceWords(ExactName), Search) || MatchesSearch(Items[Index].Note, Search) ||
            (Source.Kind == FieldRowKind::Keys &&
             (MatchesSearch(Items[Index].X, Search) || MatchesSearch(Items[Index].Y, Search))) ||
            (Source.Kind == FieldRowKind::Button && !Kept.Sources.empty() &&
             Kept.Sources.back().OwnerKind == Source.OwnerKind && Kept.Sources.back().Owner == Source.Owner);
        const std::optional<usize> Depth = DepthOf(Source.Kind);
        if (Depth.has_value()) {
            std::ranges::fill(std::span(Pending).subspan(*Depth), std::nullopt);
            std::ranges::fill(std::span(Whole).subspan(*Depth), false);
            Pending[*Depth] = Index;
            Whole[*Depth] = Matches && Source.OpensRows();
        }
        if (!Matches && !std::ranges::contains(Whole, true)) {
            continue;
        }
        for (std::optional<usize>& Row : Pending) {
            if (Row.has_value()) {
                Keep(*Row);
                Row.reset();
            }
        }
        if (!Depth.has_value()) {
            Keep(Index);
        }
    }
    *this = std::move(Kept);
}

const FieldRowSource* FieldRows::Find(const ui::UiRequestedAction& Action) const {
    return Action.Item.has_value() && *Action.Item < Sources.size() ? &Sources[*Action.Item] : nullptr;
}

namespace {

[[nodiscard]] std::optional<usize> FindListIndex(const core::Json& Place, const std::string& Key) {
    usize Index = 0;
    const bool InList = Place.IsArray() &&
        std::from_chars(Key.data(), Key.data() + Key.size(), Index).ec == std::errc{} && Index < Place.Size();
    return InList ? std::optional(Index) : std::nullopt;
}

}  // namespace

core::Json ReadAtPath(const core::Json& Values, const std::vector<std::string>& Path) {
    const core::Json* Place = &Values;
    for (const std::string& Key : Path) {
        const std::optional<usize> Index = FindListIndex(*Place, Key);
        Place = Index.has_value() ? &(*Place)[*Index] : &(*Place)[Key];
    }
    return *Place;
}

core::Json MakeTuningPatch(const core::Json& Live, const std::vector<std::string>& Path, core::Json Value) {
    core::Json Patch{{Path.front(), Live[Path.front()]}};
    core::Json* Place = &Patch;
    for (const std::string& Key : Path) {
        const std::optional<usize> Index = FindListIndex(*Place, Key);
        Place = Index.has_value() ? &(*Place)[*Index] : &(*Place)[Key];
    }
    *Place = std::move(Value);
    return Patch;
}

bool IsAxisAction(core::StringId Action) noexcept {
    return std::ranges::contains(AxisActions, Action);
}

bool IsNumberDrag(core::StringId Action) noexcept {
    return Action == "editor.field_drag"_id || std::ranges::contains(AxisDrags, Action);
}

std::optional<core::Json> ReadNumberDrag(
    const core::FieldDescriptor& Field,
    const core::Json& Start,
    const ui::UiRequestedAction& Action
) {
    const bool Angle = IsAngle(Field);
    // The row's slider is 200 pixels long, so a pixel is half a degree, or a hundredth of the number.
    const f64 Moved = static_cast<f64>(Action.Value.Slider.value_or(0.5f)) - 0.5;
    const auto Drag = [Angle, Moved](const core::Json& From) {
        const f64 Number = From.AsF64().value_or(0.0);
        const f64 PerDrag = Angle ? 100.0 : 2.0 * std::max(std::abs(Number), 1.0);
        return Moved == 0.0 ? Number : std::round((Number + (Moved * PerDrag)) * 100.0) / 100.0;
    };
    if (IsNumberKind(Field.Kind) && Action.Action == "editor.field_drag"_id) {
        const Limits Range = FindTypedLimits(Field);
        return NumberValue(Field, std::clamp(Drag(Start), Range.Minimum, Range.Maximum));
    }
    const auto Part = static_cast<usize>(std::ranges::find(AxisDrags, Action.Action) - AxisDrags.begin());
    if (!Start.IsArray() || Part >= Start.Size() || VectorSize(Field.Kind) == 0u) {
        return std::nullopt;
    }
    core::Json Changed = Start;
    Changed[Part] = core::Json(Drag(Start[Part]));
    return Changed;
}

core::Json KeepOtherNumbers(const core::Json& Before, core::Json After) {
    for (usize Index = 0; Index < After.Size() && Index < Before.Size(); ++Index) {
        if (After[Index] == Before[Index]) {
            After[Index] = core::Json();
        }
    }
    return After;
}

ValueNotice CheckTypedValue(const FieldRowSource& Row, const ui::UiRequestedAction& Action) {
    const bool Axis = IsAxisAction(Action.Action);
    if (Row.Kind == FieldRowKind::Keys && Axis && Action.Value.TextEdit != core::UiTextEdit::Typed) {
        std::string Unknown = ListUnknownKeys(Action.Text);
        return Unknown.empty() ? ValueNotice{}
                               : ValueNotice{.Key = "editor.value.unknown_keys", .Names = std::move(Unknown)};
    }
    if (Row.Kind != FieldRowKind::Field || Row.Field == nullptr || Row.Unset ||
        Action.Value.TextEdit == core::UiTextEdit::Typed || (!Axis && Action.Action != "editor.field_text"_id)) {
        return {};
    }
    const core::FieldDescriptor& Field = *Row.Field;
    if (!Axis && !IsNumberKind(Field.Kind)) {
        const bool Listed = Field.Kind == core::FieldKind::Array || Field.Kind == core::FieldKind::Object;
        return Listed && !core::Json::Parse(Action.Text) ? ValueNotice{.Key = "editor.value.not_json"} : ValueNotice{};
    }
    const std::optional<f64> Number = ParseNumber(Action.Text);
    if (!Number.has_value()) {
        return {.Key = "editor.value.not_a_number"};
    }
    if (Axis) {
        return {};
    }
    if (!NumberValue(Field, *Number).has_value()) {
        const Limits Range = FindTypedLimits(Field);
        return *Number < Range.Minimum ? ValueNotice{.Key = "editor.value.at_least", .Low = Range.Minimum}
                                       : ValueNotice{.Key = "editor.value.at_most", .High = Range.Maximum};
    }
    if (IsWholeKind(Field.Kind) && std::round(*Number) != *Number) {
        return {.Key = "editor.value.rounded"};
    }
    return {};
}

namespace {

// Up and Down in a number's field change it by one step.
ui::UiRequestedAction ReadStepKeys(const core::FieldDescriptor& Field, ui::UiRequestedAction Action) {
    const std::optional<f64> Number = ParseNumber(Action.Text);
    const bool Up = Action.Value.TextEdit == core::UiTextEdit::Above;
    if (!Number.has_value() || (!Up && Action.Value.TextEdit != core::UiTextEdit::Below)) {
        return Action;
    }
    const f64 Step = IsWholeKind(Field.Kind) || IsAngle(Field) ? 1.0 : 0.1;
    Action.Text = std::format("{}", std::round((*Number + (Up ? Step : -Step)) * 1.0e4) / 1.0e4);
    Action.Value.TextEdit = core::UiTextEdit::Submitted;
    return Action;
}

}  // namespace

std::optional<core::Json> ReadFieldEdit(const FieldRowSource& Row, const ui::UiRequestedAction& Asked) {
    const bool OfNumber = Row.Field != nullptr && (IsNumberKind(Row.Field->Kind) || VectorSize(Row.Field->Kind) > 0u);
    const ui::UiRequestedAction Action = OfNumber ? ReadStepKeys(*Row.Field, Asked) : Asked;
    if (Row.Kind == FieldRowKind::Keys) {
        const bool Gamepad = Action.Action == "editor.field_y"_id;
        if (!Action.Value.EndsTextEdit() || (!Gamepad && Action.Action != "editor.field_x"_id)) {
            return std::nullopt;
        }
        const platform::InputDeviceKind Device =
            Gamepad ? platform::InputDeviceKind::Gamepad : platform::InputDeviceKind::KeyboardMouse;
        const std::string Known = KeepKnownKeys(Action.Text);
        return Known.empty() && !Action.Text.empty() ? Row.Current : ReplaceDeviceKeys(Row.Current, Device, Known);
    }
    if (Row.Kind != FieldRowKind::Field || Row.Field == nullptr) {
        return std::nullopt;
    }
    const core::FieldDescriptor& Field = *Row.Field;
    if (Action.Action == "editor.field_set"_id) {
        return Action.Value.Checked.value_or(false) ? Row.Current : core::Json();
    }
    if (Row.Unset) {
        return std::nullopt;
    }
    if (Action.Action == "editor.field_text"_id) {
        if (IsNumberKind(Field.Kind) &&
            Action.Text == ShowJsonNumber(Row.Current, Field.Kind == core::FieldKind::Float32)) {
            return std::nullopt;
        }
        return Action.Value.EndsTextEdit() ? ReadTextEdit(Field, Action.Text) : std::nullopt;
    }
    if (Action.Action == "editor.field_bool"_id) {
        return core::Json(Action.Value.Checked.value_or(false));
    }
    if (Action.Action == "editor.field_slider"_id) {
        const std::optional<Limits> Range = FindSliderLimits(Field);
        return Range.has_value() && Action.Value.Slider.has_value()
            ? NumberValue(Field, SliderNumber(*Range, *Action.Value.Slider))
            : std::nullopt;
    }
    if (Action.Action == "editor.field_enum"_id) {
        const std::optional<u32> Option = Action.Value.Option;
        return Option.has_value() && *Option < Field.EnumOptions.size()
            ? std::optional(core::Json(Field.EnumOptions[*Option].Name))
            : std::nullopt;
    }
    const auto Axis = std::ranges::find(AxisActions, Action.Action);
    if (Axis == AxisActions.end() || !Action.Value.EndsTextEdit()) {
        return std::nullopt;
    }
    const auto Part = static_cast<usize>(Axis - AxisActions.begin());
    const std::optional<f64> Number = ParseNumber(Action.Text);
    if (!Number.has_value() || !Row.Current.IsArray() || Part >= Row.Current.Size() ||
        Action.Text == ShowJsonNumber(Row.Current[Part], Field.Kind != core::FieldKind::WorldPosition64)) {
        return std::nullopt;
    }
    core::Json Changed = Row.Current;
    Changed[Part] = core::Json(*Number);
    return Changed;
}

}  // namespace plana::editor
