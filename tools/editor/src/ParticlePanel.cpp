#include "ParticlePanel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <ranges>
#include <utility>

#include "EditorShell.h"
#include "EntityRows.h"

namespace plana::editor {

namespace {

using core::Json;

// A wider range than this cannot be set finely with a slider that spans it.
constexpr f64 WidestSliderRange = 1000.0;
constexpr f32 IdleDragFraction = 0.5f;
constexpr std::string_view LifeKeys = "over_life";
constexpr std::string_view ColorKeys = "gradient";
constexpr std::string_view RandomEnds = "random";

[[nodiscard]] bool IsColor(const core::FieldDescriptor& Field) {
    return core::HasFieldFlag(Field.Flags, core::FieldFlags::LinearColor);
}

[[nodiscard]] bool IsNumber(const core::FieldDescriptor& Field) {
    return Field.Kind == core::FieldKind::Float32 || Field.Kind == core::FieldKind::Int32;
}

// A number whose slider scales it from where the drag starts, because no slider can span its range.
[[nodiscard]] bool DragScales(const core::FieldDescriptor& Field) {
    return IsNumber(Field) &&
        !(Field.Minimum.has_value() && Field.Maximum.has_value() &&
          *Field.Maximum - *Field.Minimum <= WidestSliderRange);
}

// Half the slider's way multiplies by four, or adds one to a zero.
[[nodiscard]] Json ScaleNumber(const core::FieldDescriptor& Field, const Json& Start, f32 Moved) {
    if (Moved == 0.0f) {
        return Start;
    }
    const f64 From = Start.AsF64().value_or(0.0);
    f64 To = From == 0.0 ? static_cast<f64>(Moved) * 2.0 : From * std::pow(16.0, static_cast<f64>(Moved));
    To = KeepThreeDigits(To);
    if (Field.Minimum.has_value()) {
        To = std::max(To, *Field.Minimum);
    }
    if (Field.Maximum.has_value()) {
        To = std::min(To, *Field.Maximum);
    }
    if (Field.Kind == core::FieldKind::Int32) {
        return static_cast<i64>(std::llround(To));
    }
    return To;
}

[[nodiscard]] core::FieldKind ReadKind(const Json& Property) {
    const std::string Type = Property.StringOr("type");
    if (Type == "boolean") {
        return core::FieldKind::Bool;
    }
    if (Type == "integer") {
        return core::FieldKind::Int32;
    }
    if (Type == "number") {
        return core::FieldKind::Float32;
    }
    if (Type == "array") {
        switch (Property["maxItems"].AsU32().value_or(0u)) {
            case 2:
                return core::FieldKind::Vector2;
            case 3:
                return core::FieldKind::Vector3;
            case 4:
                return core::FieldKind::Vector4;
            default:
                return core::FieldKind::Array;
        }
    }
    return Property.Contains("enum") ? core::FieldKind::Enum : core::FieldKind::String;
}

[[nodiscard]] std::string_view KeysName(const core::FieldDescriptor& Field) {
    return IsColor(Field) ? ColorKeys : LifeKeys;
}

// The value as a list of [life, value] keys; a single value is one key at birth.
[[nodiscard]] Json ReadKeys(const core::FieldDescriptor& Field, const Json& Written) {
    const Json* const Keys = Written.Find(KeysName(Field));
    return Keys != nullptr ? *Keys : Json::MakeArray({Json::MakeArray({0.0, Written})});
}

[[nodiscard]] Json WriteKeys(const core::FieldDescriptor& Field, const Json& Keys) {
    if (Keys.Size() == 1u) {
        return Keys[0u][1u];
    }
    Json Written = Json::MakeObject();
    Written[KeysName(Field)] = Keys;
    return Written;
}

// The value as its two ends; a single value is both.
[[nodiscard]] Json ReadEnds(const Json& Written) {
    const Json* const Ends = Written.Find(RandomEnds);
    return Ends != nullptr ? *Ends : Json::MakeArray({Written, Written});
}

[[nodiscard]] Json WriteEnds(const Json& Ends) {
    if (Ends[0u] == Ends[1u]) {
        return Ends[0u];
    }
    Json Written = Json::MakeObject();
    Written[RandomEnds] = Ends;
    return Written;
}

[[nodiscard]] Json MakePatch(const ParticleValuePlace& Place, std::string_view Key, Json Value) {
    const auto Wrap = [](std::string_view Name, Json Inner) {
        Json Outer = Json::MakeObject();
        Outer[Name] = std::move(Inner);
        return Outer;
    };
    Json Patch = Wrap(Key, std::move(Value));
    for (const std::string& Name : Place.Section | std::views::reverse) {
        Patch = Wrap(Name, std::move(Patch));
    }
    return Wrap("emitters", Wrap(Place.Emitter, std::move(Patch)));
}

[[nodiscard]] const core::FieldDescriptor& DescribeEnds() {
    static const core::FieldDescriptor Descriptor{.Kind = core::FieldKind::Vector2};
    return Descriptor;
}

[[nodiscard]] bool IsTexture(const core::FieldDescriptor& Field) {
    return Field.JsonKey == "texture" || Field.JsonKey == "alpha_mask" || Field.JsonKey == "emission_texture";
}

// Reads Action as an edit of Current, a value of the kind Field has.
[[nodiscard]] std::optional<Json> ReadAs(
    const core::FieldDescriptor& Field,
    const Json& Current,
    const ui::UiRequestedAction& Action
) {
    return ReadFieldEdit(FieldRowSource{.Kind = FieldRowKind::Field, .Field = &Field, .Current = Current}, Action);
}

}  // namespace

ParticlePanel::Section ParticlePanel::ReadSection(const Json& Schema) {
    Section Read;
    for (const Json& Renderer : Schema["renderers"].Elements()) {
        Read.Renderers.push_back(Renderer.IsString() ? *Renderer.AsString() : std::string());
    }
    for (const auto& [Key, Property] : Schema["properties"].Members()) {
        const std::span<const Json> Shapes = Property["anyOf"].Elements();
        const Json& Alone = Shapes.empty() ? Property : Shapes.front();
        Value Entry{
            .Field =
                core::FieldDescriptor{
                    .JsonKey = Key,
                    .CppName = Key,
                    .Description = Property.StringOr("description"),
                    .Kind = ReadKind(Alone),
                    .Flags =
                        Property.Contains("x_linear_color") ? core::FieldFlags::LinearColor : core::FieldFlags::None,
                    .Minimum = Property["minimum"].AsF64(),
                    .Maximum = Property["maximum"].AsF64(),
                },
            .Default = Property["default"],
        };
        for (const Json& Shape : Shapes) {
            if (Shape["properties"].Contains(RandomEnds)) {
                Entry.Shape = ParticleValueShape::Range;
            } else if (Shape["properties"].Contains(LifeKeys) || Shape["properties"].Contains(ColorKeys)) {
                Entry.Shape = ParticleValueShape::Keys;
            }
        }
        for (const Json& Option : Alone["enum"].Elements()) {
            Entry.Field.EnumOptions.push_back(core::EnumEntry{.Name = Option.IsString() ? *Option.AsString() : ""});
        }
        if (IsTexture(Entry.Field)) {
            Entry.Field.Kind = core::FieldKind::Enum;
        }
        Read.Values.push_back(std::move(Entry));
    }
    return Read;
}

void ParticlePanel::OfferTextures(const std::vector<std::string>& Textures) {
    std::vector<core::EnumEntry> Options{core::EnumEntry{}};
    Options.reserve(Textures.size() + 1u);
    for (const std::string& Texture : Textures) {
        Options.push_back(core::EnumEntry{.Name = Texture});
    }
    for (auto& [Name, Shown] : Sections) {
        for (Value& Entry : Shown.Values) {
            if (IsTexture(Entry.Field)) {
                Entry.Field.EnumOptions = Options;
            }
        }
    }
}

void ParticlePanel::Open(const Json& Schema, const std::vector<std::string>& Textures) {
    Sections.clear();
    Drag.reset();
    for (const std::string_view Alone : {"emitter", "spawn"}) {
        Sections.emplace(Alone, ReadSection(Schema[Alone]));
    }
    for (const std::string_view List : {"init", "update", "render", "render_options"}) {
        for (const auto& [Name, Described] : Schema[List].Members()) {
            Section Read = ReadSection(Described);
            if (List == "render") {
                Value Type{
                    .Field = core::FieldDescriptor{
                        .JsonKey = "type",
                        .CppName = "type",
                        .Description = "What each particle is drawn as",
                        .Kind = core::FieldKind::Enum,
                    },
                };
                for (const auto& [Renderer, Unused] : Schema[List].Members()) {
                    Type.Field.EnumOptions.push_back(core::EnumEntry{.Name = Renderer});
                }
                Read.Values.insert(Read.Values.begin(), std::move(Type));
            }
            Sections.emplace(std::format("{}/{}", List, Name), std::move(Read));
        }
    }
    OfferTextures(Textures);
}

void ParticlePanel::Close() {
    Sections.clear();
    Drag.reset();
}

// An endless slider's handle leaves the middle only while it is dragged.
f32 ParticlePanel::FindDragFraction(const FieldRowSource& Row) const {
    return Drag.has_value() && Drag->Row.IsSameField(Row) ? Drag->Fraction : IdleDragFraction;
}

void ParticlePanel::AddSectionRows(
    const std::string& Name,
    const ParticleValuePlace& Place,
    const Json& Values,
    FieldRows& Rows
) const {
    const auto Found = Sections.find(Name);
    if (Found == Sections.end()) {
        return;
    }
    for (const Value& Entry : Found->second.Values) {
        const core::FieldDescriptor& Field = Entry.Field;
        const Json* const Set = Values.Find(Field.JsonKey);
        const Json& Written = Set != nullptr ? *Set : Entry.Default;
        FieldRowSource Source{
            .OwnerKind = FieldOwnerKind::Particle,
            .Field = &Field,
            .Current = Written,
            .Particle = Place,
        };
        Source.Particle->Shape = Entry.Shape;
        switch (Entry.Shape) {
            case ParticleValueShape::Single: {
                const f32 Dragged = FindDragFraction(Source);
                EditorFieldItem& Item = Rows.AddValue(std::move(Source));
                if (DragScales(Field)) {
                    Item.Template = FieldRowFile("range");
                    Item.Endless = true;
                    Item.Fraction = Dragged;
                } else if (
                    Field.Kind == core::FieldKind::Enum &&
                    !std::ranges::contains(Field.EnumOptions, Item.Value, &core::EnumEntry::Name)
                ) {
                    Item.Selected = static_cast<u32>(Item.Options.size());
                    Item.Options.emplace_back(FileName(Item.Value));
                }
                break;
            }
            case ParticleValueShape::Range: {
                const Json Ends = ReadEnds(Written);
                if (!IsColor(Field)) {
                    EditorFieldItem Shown =
                        FieldRows{}.AddValue(FieldRowSource{.Field = &DescribeEnds(), .Current = Ends});
                    Shown.Template = FieldRowFile("spread");
                    Shown.Label = Field.JsonKey;
                    Shown.Tip = std::format("{} (random between the two)", Field.Description);
                    Shown.Fraction = FindDragFraction(Source);
                    Rows.Items.push_back(std::move(Shown));
                    Rows.Sources.push_back(std::move(Source));
                    break;
                }
                for (usize End = 0; End < 2u; ++End) {
                    FieldRowSource Part = Source;
                    Part.Particle->Part = End;
                    EditorFieldItem Shown = FieldRows{}.AddValue(FieldRowSource{.Field = &Field, .Current = Ends[End]});
                    Shown.Label = std::format("{} {}", Field.JsonKey, End == 0u ? "from" : "to");
                    Rows.Items.push_back(std::move(Shown));
                    Rows.Sources.push_back(std::move(Part));
                }
                break;
            }
            case ParticleValueShape::Keys:
                Rows.Items.push_back(
                    EditorFieldItem{
                        .Template = FieldRowFile("life_keys"),
                        .Label = Field.JsonKey,
                        .Tip = std::format("{} (over the particle's life; click to edit)", Field.Description),
                    }
                );
                Rows.Sources.push_back(std::move(Source));
                break;
        }
    }
}

void ParticlePanel::AddModuleRows(
    std::string_view List,
    const std::string& Emitter,
    const Json& Values,
    const FieldSections& Shown,
    FieldRows& Rows
) const {
    const bool Options = List == "render_options";
    for (const auto& [Name, Module] : Values.Members()) {
        const std::string Key = std::format("{}/{}", List, Name);
        if (!Sections.contains(Key)) {
            continue;
        }
        const ParticleValuePlace Place{.Emitter = Emitter, .Section = {Options ? "render" : std::string(List), Name}};
        const bool Open = Rows.AddGroup(std::format("{}/{}", Emitter, Key), Name, Shown);
        Rows.Items.back().Checked = true;
        Rows.Sources.back().OwnerKind = FieldOwnerKind::Particle;
        Rows.Sources.back().Particle = Place;
        if (Open) {
            AddSectionRows(Key, Place, Module, Rows);
        }
    }
}

void ParticlePanel::AddRows(
    const Json& Effect,
    std::string_view Only,
    const FieldSections& Shown,
    FieldRows& Rows
) const {
    for (const Json& Ordered : Effect["emitter_order"].Elements()) {
        const std::string Name = Ordered.IsString() ? *Ordered.AsString() : std::string();
        if (!Only.empty() && Only != Name) {
            continue;
        }
        const Json& Emitter = Effect["emitters"][Name];
        const bool Open = Rows.AddHeader(std::format("Emitter/{}", Name), Name, Shown);
        Rows.Items.back().Checked = Effect["emitter_order"].Size() > 1u;
        Rows.Sources.back().OwnerKind = FieldOwnerKind::Particle;
        Rows.Sources.back().Particle = ParticleValuePlace{.Emitter = Name};
        if (!Open) {
            continue;
        }
        AddSectionRows("emitter", ParticleValuePlace{.Emitter = Name}, Emitter, Rows);
        if (Rows.AddGroup(std::format("{}/spawn", Name), "Spawn", Shown)) {
            AddSectionRows("spawn", ParticleValuePlace{.Emitter = Name, .Section = {"spawn"}}, Emitter["spawn"], Rows);
        }
        AddModuleRows("init", Name, Emitter["init"], Shown, Rows);
        AddModuleRows("update", Name, Emitter["update"], Shown, Rows);
        const std::string Renderer = Emitter["render"].StringOr("type");
        if (Rows.AddGroup(std::format("{}/render", Name), std::format("Render: {}", Renderer), Shown)) {
            AddSectionRows(
                std::format("render/{}", Renderer),
                ParticleValuePlace{.Emitter = Name, .Section = {"render"}},
                Emitter["render"],
                Rows
            );
        }
        AddModuleRows("render_options", Name, Emitter["render"], Shown, Rows);
        Rows.AddButton(
            FieldOwnerKind::Particle,
            Name,
            FieldButton::Add,
            Shell.Translate("editor.effect.add_module", {{"name", Name}})
        );
    }
}

Json ParticlePanel::ReadShown(const FieldRowSource& Row) {
    if (!Row.Particle.has_value()) {
        return Row.Current;
    }
    switch (Row.Particle->Shape) {
        case ParticleValueShape::Single:
            return Row.Current;
        case ParticleValueShape::Range: {
            Json Ends = ReadEnds(Row.Current);
            return Row.IsColor() ? Json(Ends[Row.Particle->Part]) : Ends;
        }
        case ParticleValueShape::Keys:
            return ReadKeys(*Row.Field, Row.Current);
    }
    return {};
}

Json ParticlePanel::MakeEdit(const FieldRowSource& Row, Json Shown) {
    if (!Row.Particle.has_value()) {
        return Shown;
    }
    const ParticleValuePlace& Place = *Row.Particle;
    switch (Place.Shape) {
        case ParticleValueShape::Single:
            // No texture: the value goes away.
            if (Shown.IsString() && Shown.AsString()->empty()) {
                Shown = Json();
            }
            break;
        case ParticleValueShape::Range:
            if (Row.IsColor()) {
                Json Ends = ReadEnds(Row.Current);
                Ends[Place.Part] = std::move(Shown);
                Shown = std::move(Ends);
            }
            Shown = WriteEnds(Shown);
            break;
        case ParticleValueShape::Keys:
            Shown = WriteKeys(*Row.Field, Shown);
            break;
    }
    return MakePatch(Place, Row.Field->JsonKey, std::move(Shown));
}

std::optional<Json> ParticlePanel::ReadEdit(const FieldRowSource& Row, const ui::UiRequestedAction& Action) {
    if (!Row.Particle.has_value()) {
        return ReadFieldEdit(Row, Action);
    }
    const core::FieldDescriptor& Field = *Row.Field;
    const ParticleValueShape Shape = Row.Particle->Shape;
    const Json Shown = ReadShown(Row);
    if (Action.Value.Slider.has_value() && (Shape == ParticleValueShape::Range || DragScales(Field))) {
        if (!Drag.has_value()) {
            Drag = ScaleDrag{.Row = Row, .StartFraction = *Action.Value.Slider, .Start = Shown};
        }
        Drag->Fraction = *Action.Value.Slider;
        const auto Scale = [&](const Json& Start) {
            return ScaleNumber(Field, Start, *Action.Value.Slider - Drag->StartFraction);
        };
        if (Shape != ParticleValueShape::Range) {
            return Scale(Drag->Start);
        }
        // An end at 0 stays there while the other one grows, so the ends never pass each other.
        const Json& Low = Drag->Start[0u];
        const Json& High = Drag->Start[1u];
        const bool LowStays = Low.AsF64() == 0.0 && High.AsF64() != 0.0;
        const bool HighStays = High.AsF64() == 0.0 && Low.AsF64() != 0.0;
        return Json::MakeArray({LowStays ? Low : Scale(Low), HighStays ? High : Scale(High)});
    }
    if (Shape != ParticleValueShape::Range || Row.IsColor()) {
        return ReadAs(Field, Shown, Action);
    }
    std::optional<Json> Ends = ReadAs(DescribeEnds(), Shown, Action);
    // The end that was not typed follows when the other passes it.
    if (Ends.has_value() && (*Ends)[0u].AsF64().value_or(0.0) > (*Ends)[1u].AsF64().value_or(0.0)) {
        const usize Typed = (*Ends)[0u] == Shown[0u] ? 1u : 0u;
        (*Ends)[1u - Typed] = Json((*Ends)[Typed]);
    }
    return Ends;
}

Json ParticlePanel::MakeRemoval(const ParticleValuePlace& Place) {
    if (Place.Section.empty()) {
        Json Emitters = Json::MakeObject();
        Emitters[Place.Emitter] = Json();
        Json Patch = Json::MakeObject();
        Patch["emitters"] = std::move(Emitters);
        return Patch;
    }
    ParticleValuePlace Parent = Place;
    Parent.Section.pop_back();
    return MakePatch(Parent, Place.Section.back(), Json());
}

std::vector<ParticlePanel::Addition> ParticlePanel::ListAdditions(const Json& Effect, std::string_view Emitter) const {
    const Json& Values = Effect["emitters"][Emitter];
    const std::string Renderer = Values["render"].StringOr("type");
    std::vector<Addition> Additions;
    for (const auto& [Name, Entry] : Sections) {
        const usize Slash = Name.find('/');
        const std::string_view List = std::string_view(Name).substr(0, Slash);
        if (Slash == std::string::npos || List == "render" || !std::ranges::contains(Entry.Renderers, Renderer)) {
            continue;
        }
        const std::string Module = Name.substr(Slash + 1u);
        const std::string Parent = List == "render_options" ? "render" : std::string(List);
        if (Values[Parent].Contains(Module)) {
            continue;
        }
        std::string Detail = Shell.Translate(
            List == "init"         ? "editor.effect.at_birth"
                : List == "update" ? "editor.effect.over_life"
                                   : "editor.effect.render"
        );
        for (const Value& Held : Entry.Values) {
            Detail += std::format("{}{}", &Held == &Entry.Values.front() ? ": " : ", ", Held.Field.JsonKey);
        }
        Additions.push_back(
            Addition{
                .Label = Module,
                .Detail = std::move(Detail),
                .Patch = MakePatch(
                    ParticleValuePlace{.Emitter = std::string(Emitter), .Section = {Parent}},
                    Module,
                    Json::MakeObject()
                ),
            }
        );
    }
    std::ranges::sort(Additions, {}, &Addition::Label);
    return Additions;
}

ParticlePanel::Addition ParticlePanel::MakeNewEmitter(const Json& Effect, std::string_view CopyOf) {
    const std::string_view Base =
        CopyOf.empty() ? "emitter" : CopyOf.substr(0, CopyOf.find_last_not_of("_0123456789") + 1u);
    std::string Name(Base);
    for (u32 Number = 2; Effect["emitters"].Contains(Name); ++Number) {
        Name = std::format("{}_{}", Base, Number);
    }
    Json Emitters = Json::MakeObject();
    Emitters[Name] = Json::MakeObject();
    if (!CopyOf.empty()) {
        Emitters[Name]["copy_of"] = CopyOf;
    }
    Json Patch = Json::MakeObject();
    Patch["emitters"] = std::move(Emitters);
    return Addition{.Detail = Name, .Patch = std::move(Patch)};
}

}  // namespace plana::editor
