#include "ParticlePanel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <ranges>
#include <utility>

#include "EditorShell.h"
#include "plana/core/Math.h"

namespace plana::editor {

namespace {

using core::Json;

constexpr usize MaxKeys = 8;
// A wider range than this cannot be set finely with a slider that spans it.
constexpr f64 WidestSliderRange = 1000.0;
constexpr f32 IdleDragFraction = 0.5f;
constexpr std::string_view LifeKeys = "over_life";
constexpr std::string_view ColorKeys = "gradient";
constexpr std::string_view RandomEnds = "random";

[[nodiscard]] bool IsColor(const core::FieldDescriptor& Field) {
    return Field.Kind == core::FieldKind::Vector4;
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

[[nodiscard]] f64 KeepThreeDigits(f64 Value) {
    if (Value == 0.0 || !std::isfinite(Value)) {
        return 0.0;
    }
    const f64 Unit = std::pow(10.0, std::floor(std::log10(std::abs(Value))) - 2.0);
    // Dividing by a whole number keeps 0.3 from becoming 0.30000000000000004.
    return Unit < 1.0 ? std::round(Value / Unit) / std::round(1.0 / Unit) : std::round(Value / Unit) * Unit;
}

// Half the slider's way multiplies by four, or adds one to a zero.
[[nodiscard]] Json ScaleNumber(const core::FieldDescriptor& Field, const Json& Start, f32 Moved) {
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

[[nodiscard]] f32 ToDisplay(f64 Linear) {
    const f64 Shown = std::clamp(Linear, 0.0, 1.0);
    return static_cast<f32>(Shown <= 0.0031308 ? Shown * 12.92 : (1.055 * std::pow(Shown, 1.0 / 2.4)) - 0.055);
}

void ShowSwatch(const Json& Color, EditorFieldItem& Item, usize Row, EditorShell& Shell) {
    Item.Swatch = std::format("swatch:{}", Row);
    const auto Channel = [&Color](usize Index) {
        return ToDisplay(Color[Index].AsF64().value_or(0.0));
    };
    Shell.SetTexture(
        core::StringId::FromText(Item.Swatch),
        ui::UiImageInfo{.Color = core::Vec4{Channel(0), Channel(1), Channel(2), 1.0f}}
    );
}

[[nodiscard]] const core::FieldDescriptor& DescribeKeyRow() {
    static const core::FieldDescriptor Descriptor{.Kind = core::FieldKind::Vector2};
    return Descriptor;
}

[[nodiscard]] const core::FieldDescriptor& DescribeLife() {
    static const core::FieldDescriptor Descriptor{.Kind = core::FieldKind::Float32, .Minimum = 0.0, .Maximum = 1.0};
    return Descriptor;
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

ParticlePanel::Section ParticlePanel::ReadSection(const Json& Schema, const std::vector<std::string>& Textures) {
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
        if (Key == "texture" || Key == "alpha_mask") {
            Entry.Field.Kind = core::FieldKind::Enum;
            for (const std::string& Texture : Textures) {
                Entry.Field.EnumOptions.push_back(core::EnumEntry{.Name = Texture});
            }
        }
        Read.Values.push_back(std::move(Entry));
    }
    return Read;
}

void ParticlePanel::Open(const Json& Schema, std::vector<std::string> Textures) {
    Textures.insert(Textures.begin(), std::string());
    Sections.clear();
    Drag.reset();
    for (const std::string_view Alone : {"emitter", "spawn"}) {
        Sections.emplace(Alone, ReadSection(Schema[Alone], Textures));
    }
    for (const std::string_view List : {"init", "update", "render", "render_options"}) {
        for (const auto& [Name, Described] : Schema[List].Members()) {
            Section Read = ReadSection(Described, Textures);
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
}

void ParticlePanel::Close() {
    Sections.clear();
    Drag.reset();
}

void ParticlePanel::AddSectionRows(
    const std::string& Name,
    const ParticleValuePlace& Place,
    const Json& Values,
    FieldRows& Rows,
    EditorShell& Shell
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
                EditorFieldItem& Item = Rows.AddValue(std::move(Source));
                if (IsColor(Field)) {
                    Item.Template = FieldRowFile("color");
                    ShowSwatch(Written, Item, Rows.Items.size(), Shell);
                } else if (DragScales(Field)) {
                    Item.Template = FieldRowFile("range");
                    Item.Fraction = IdleDragFraction;
                } else if (Field.Kind == core::FieldKind::Enum && !std::ranges::contains(Item.Options, Item.Value)) {
                    Item.Selected = static_cast<u32>(Item.Options.size());
                    Item.Options.push_back(Item.Value);
                }
                break;
            }
            case ParticleValueShape::Range: {
                const Json Ends = ReadEnds(Written);
                if (!IsColor(Field)) {
                    EditorFieldItem Shown =
                        FieldRows{}.AddValue(FieldRowSource{.Field = &DescribeKeyRow(), .Current = Ends});
                    Shown.Template = FieldRowFile("spread");
                    Shown.Label = Field.JsonKey;
                    Shown.Tip = std::format("{} (random between the two)", Field.Description);
                    Shown.Fraction = IdleDragFraction;
                    Rows.Items.push_back(std::move(Shown));
                    Rows.Sources.push_back(std::move(Source));
                    break;
                }
                for (usize End = 0; End < 2u; ++End) {
                    FieldRowSource Part = Source;
                    Part.Particle->Part = End;
                    EditorFieldItem Shown = FieldRows{}.AddValue(FieldRowSource{.Field = &Field, .Current = Ends[End]});
                    Shown.Template = FieldRowFile("color");
                    Shown.Label = std::format("{} {}", Field.JsonKey, End == 0u ? "from" : "to");
                    ShowSwatch(Ends[End], Shown, Rows.Items.size(), Shell);
                    Rows.Items.push_back(std::move(Shown));
                    Rows.Sources.push_back(std::move(Part));
                }
                break;
            }
            case ParticleValueShape::Keys: {
                const Json Keys = ReadKeys(Field, Written);
                for (usize Key = 0; Key < Keys.Size(); ++Key) {
                    FieldRowSource Part = Source;
                    Part.Particle->Part = Key;
                    const bool Color = IsColor(Field);
                    EditorFieldItem Shown = FieldRows{}.AddValue(
                        FieldRowSource{
                            .Field = Color ? &Field : &DescribeKeyRow(),
                            .Current = Color ? Keys[Key][1u] : Keys[Key],
                        }
                    );
                    Shown.Template = FieldRowFile(Color ? "color_key" : "number_key");
                    Shown.Label = Key == 0u ? Field.JsonKey : std::string();
                    Shown.Tip = std::format("{} (at this share of the life, 0 to 1)", Field.Description);
                    Shown.Checked = Keys.Size() > 1u;
                    Shown.Fraction = IdleDragFraction;
                    if (Color) {
                        Shown.Value = FieldRows{}
                                          .AddValue(FieldRowSource{.Field = &DescribeLife(), .Current = Keys[Key][0u]})
                                          .Value;
                        ShowSwatch(Keys[Key][1u], Shown, Rows.Items.size(), Shell);
                    }
                    Rows.Items.push_back(std::move(Shown));
                    Rows.Sources.push_back(std::move(Part));
                }
                if (Keys.Size() < MaxKeys) {
                    Rows.AddButton(
                        FieldOwnerKind::Particle,
                        Place.Emitter,
                        FieldButton::Add,
                        std::format("Add a key to {}", Field.JsonKey)
                    );
                    Source.Kind = FieldRowKind::Button;
                    Source.Button = FieldButton::Add;
                    Rows.Sources.back() = std::move(Source);
                }
                break;
            }
        }
    }
}

void ParticlePanel::AddModuleRows(
    std::string_view List,
    const std::string& Emitter,
    const Json& Values,
    const FieldSections& Shown,
    FieldRows& Rows,
    EditorShell& Shell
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
            AddSectionRows(Key, Place, Module, Rows, Shell);
        }
    }
}

void ParticlePanel::AddRows(
    const Json& Effect,
    std::string_view Only,
    const FieldSections& Shown,
    FieldRows& Rows,
    EditorShell& Shell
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
        AddSectionRows("emitter", ParticleValuePlace{.Emitter = Name}, Emitter, Rows, Shell);
        if (Rows.AddGroup(std::format("{}/spawn", Name), "Spawn", Shown)) {
            AddSectionRows(
                "spawn",
                ParticleValuePlace{.Emitter = Name, .Section = {"spawn"}},
                Emitter["spawn"],
                Rows,
                Shell
            );
        }
        AddModuleRows("init", Name, Emitter["init"], Shown, Rows, Shell);
        AddModuleRows("update", Name, Emitter["update"], Shown, Rows, Shell);
        const std::string Renderer = Emitter["render"].StringOr("type");
        if (Rows.AddGroup(std::format("{}/render", Name), std::format("Render: {}", Renderer), Shown)) {
            AddSectionRows(
                std::format("render/{}", Renderer),
                ParticleValuePlace{.Emitter = Name, .Section = {"render"}},
                Emitter["render"],
                Rows,
                Shell
            );
        }
        AddModuleRows("render_options", Name, Emitter["render"], Shown, Rows, Shell);
        Rows.AddButton(FieldOwnerKind::Particle, Name, FieldButton::Add, std::format("Add to {}...", Name));
    }
}

std::optional<Json> ParticlePanel::ReadEdit(const FieldRowSource& Row, const ui::UiRequestedAction& Action) {
    if (!Row.Particle.has_value() || Row.Field == nullptr) {
        return std::nullopt;
    }
    const core::FieldDescriptor& Field = *Row.Field;
    const ParticleValuePlace& Place = *Row.Particle;
    const Json& Written = Row.Current;
    const auto Patch = [&](Json Changed) -> std::optional<Json> {
        if (Changed == Written) {
            return std::nullopt;
        }
        const bool NoTexture = Changed.IsString() && Changed.AsString()->empty();
        return MakePatch(Place, Field.JsonKey, NoTexture ? Json() : std::move(Changed));
    };
    const bool Sliding = Action.Action == "editor.field_slider"_id;
    if (Sliding && !Drag.has_value()) {
        Drag = ScaleDrag{.StartFraction = Action.Input, .Start = Written};
    }
    const auto Scale = [&](const Json& Start) {
        return ScaleNumber(Field, Start, Action.Input - Drag->StartFraction);
    };
    switch (Place.Shape) {
        case ParticleValueShape::Single: {
            if (Sliding && DragScales(Field)) {
                return Patch(Scale(Drag->Start));
            }
            std::optional<Json> Changed = ReadFieldEdit(Row, Action);
            return Changed.has_value() ? Patch(*std::move(Changed)) : std::nullopt;
        }
        case ParticleValueShape::Range: {
            Json Ends = ReadEnds(Sliding ? Drag->Start : Written);
            if (Sliding) {
                return Patch(WriteEnds(Json::MakeArray({Scale(Ends[0u]), Scale(Ends[1u])})));
            }
            if (IsColor(Field)) {
                const std::optional<Json> Color = ReadAs(Field, Ends[Place.Part], Action);
                if (!Color.has_value()) {
                    return std::nullopt;
                }
                Ends[Place.Part] = *Color;
                return Patch(WriteEnds(Ends));
            }
            const std::optional<Json> Changed = ReadAs(DescribeKeyRow(), Ends, Action);
            if (!Changed.has_value()) {
                return std::nullopt;
            }
            // The end that was not typed follows when the other passes it.
            const usize Typed = (*Changed)[0u] == Ends[0u] ? 1u : 0u;
            Ends = *Changed;
            if (Ends[0u].AsF64().value_or(0.0) > Ends[1u].AsF64().value_or(0.0)) {
                Ends[1u - Typed] = Ends[Typed];
            }
            return Patch(WriteEnds(Ends));
        }
        case ParticleValueShape::Keys: {
            Json Keys = ReadKeys(Field, Sliding ? Drag->Start : Written);
            if (Place.Part >= Keys.Size()) {
                return std::nullopt;
            }
            Json& Key = Keys[Place.Part];
            std::optional<Json> Changed;
            if (Sliding) {
                Changed = Json::MakeArray({Key[0u], Scale(Key[1u])});
            } else if (!IsColor(Field)) {
                Changed = ReadAs(DescribeKeyRow(), Key, Action);
            } else if (Action.Action == "editor.field_text"_id) {
                if (const std::optional<Json> Life = ReadAs(DescribeLife(), Key[0u], Action)) {
                    Changed = Json::MakeArray({*Life, Key[1u]});
                }
            } else if (const std::optional<Json> Color = ReadAs(Field, Key[1u], Action)) {
                Changed = Json::MakeArray({Key[0u], *Color});
            }
            if (!Changed.has_value()) {
                return std::nullopt;
            }
            Key = *std::move(Changed);
            std::ranges::stable_sort(Keys.Elements(), {}, [](const Json& Element) {
                return Element[0u].AsF64().value_or(0.0);
            });
            return Patch(WriteKeys(Field, Keys));
        }
    }
    return std::nullopt;
}

Json ParticlePanel::MakeRemoval(const FieldRowSource& Row, const ParticleValuePlace& Place) {
    if (Row.Field != nullptr) {
        Json Keys = ReadKeys(*Row.Field, Row.Current);
        (void)Keys.EraseElement(Place.Part);
        return MakePatch(Place, Row.Field->JsonKey, WriteKeys(*Row.Field, Keys));
    }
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

Json ParticlePanel::MakeKeyAdded(const FieldRowSource& Row, const ParticleValuePlace& Place) {
    const Json Keys = ReadKeys(*Row.Field, Row.Current);
    const auto LifeOf = [&Keys](usize Key) {
        return Keys[Key][0u].AsF64().value_or(0.0);
    };
    // After the last key when it is not at the end of the life, else in the middle of the widest gap.
    const usize Last = Keys.Size() - 1u;
    usize After = Last;
    Json Added = Json::MakeArray({1.0, Keys[Last][1u]});
    if (LifeOf(Last) >= 1.0) {
        for (usize Key = 0; Key < Last; ++Key) {
            if (After == Last || LifeOf(Key + 1u) - LifeOf(Key) > LifeOf(After + 1u) - LifeOf(After)) {
                After = Key;
            }
        }
        if (After == Last) {
            Added = Json::MakeArray({0.0, Keys[Last][1u]});
        } else {
            const auto Middle = [](const Json& From, const Json& To) {
                return Json(KeepThreeDigits((From.AsF64().value_or(0.0) + To.AsF64().value_or(0.0)) * 0.5));
            };
            const Json& From = Keys[After][1u];
            const Json& To = Keys[After + 1u][1u];
            Json Between = IsColor(*Row.Field) ? Json::MakeArray() : Middle(From, To);
            for (usize Channel = 0; Channel < From.Size() && From.IsArray(); ++Channel) {
                Between.PushBack(Middle(From[Channel], To[Channel]));
            }
            Added = Json::MakeArray({Middle(Keys[After][0u], Keys[After + 1u][0u]), std::move(Between)});
        }
    }
    Json More = Json::MakeArray();
    const bool First = Added[0u].AsF64().value_or(0.0) < LifeOf(0);
    if (First) {
        More.PushBack(Added);
    }
    for (usize Key = 0; Key < Keys.Size(); ++Key) {
        More.PushBack(Keys[Key]);
        if (Key == After && !First) {
            More.PushBack(Added);
        }
    }
    return MakePatch(Place, Row.Field->JsonKey, WriteKeys(*Row.Field, More));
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
        std::string Detail = List == "init" ? "at birth" : List == "update" ? "over the life" : "render";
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

ParticlePanel::Addition ParticlePanel::MakeNewEmitter(const Json& Effect) {
    std::string Name = "emitter";
    for (u32 Number = 2; Effect["emitters"].Contains(Name); ++Number) {
        Name = std::format("emitter_{}", Number);
    }
    Json Emitters = Json::MakeObject();
    Emitters[Name] = Json::MakeObject();
    Json Patch = Json::MakeObject();
    Patch["emitters"] = std::move(Emitters);
    return Addition{.Label = "New emitter", .Detail = Name, .Patch = std::move(Patch)};
}

}  // namespace plana::editor
