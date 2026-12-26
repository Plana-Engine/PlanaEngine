#include "ValueEditor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <string>
#include <utility>

#include "EditorShell.h"
#include "ParticlePanel.h"
#include "ShapePainter.h"
#include "plana/core/StringId.h"
#include "plana/core/UiDrawList.h"

namespace plana::editor {

const core::TypeDescriptor& EditorValueResource::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EditorValueResource>("What the value editor shows")
                                                       .Field("Shown", &EditorValueResource::Shown)
                                                       .Field("Title", &EditorValueResource::Title)
                                                       .Field("HasKeys", &EditorValueResource::HasKeys)
                                                       .Field("HasColor", &EditorValueResource::HasColor)
                                                       .Field("HasNumber", &EditorValueResource::HasNumber)
                                                       .Field("HasAlpha", &EditorValueResource::HasAlpha)
                                                       .Field("CanRemoveKey", &EditorValueResource::CanRemoveKey)
                                                       .Field("LifeFixed", &EditorValueResource::LifeFixed)
                                                       .Field("KeysHeight", &EditorValueResource::KeysHeight)
                                                       .Field("Top", &EditorValueResource::Top)
                                                       .Field("Life", &EditorValueResource::Life)
                                                       .Field("Number", &EditorValueResource::Number)
                                                       .Field("Hex", &EditorValueResource::Hex)
                                                       .Field("Brightness", &EditorValueResource::Brightness)
                                                       .Build();
    return Descriptor;
}

ShellPanel ValueEditor::DescribePanel() {
    return {
        .Screen = "engine://editor/ui/panels/value_editor.ui.json",
        .Parent = "details",
        .RegisterResource = &RegisterPanelResource<EditorValueResource>,
    };
}

namespace {

using core::Json;

constexpr usize MaxKeys = 8;
constexpr f32 SmallestLifeGap = 0.001f;
constexpr f32 DragStartPixels = 3.0f;
constexpr f32 GrabPixels = 9.0f;
// Keeps the first and last key's handles inside the graph.
constexpr f32 EdgePixels = 8.0f;
constexpr f32 HandlePixels = 4.0f;
constexpr f32 LinePixels = 2.0f;
constexpr f32 CheckerPixels = 6.0f;
constexpr u32 LineColor = 0xFFE8B060u;
constexpr u32 GuideColor = 0x30FFFFFFu;
constexpr u32 HandleColor = 0xFFD0D0D0u;
constexpr u32 SelectedColor = 0xFF40C8FFu;
constexpr u32 DarkColor = 0xFF101010u;
constexpr u32 WhiteColor = 0xFFFFFFFFu;
constexpr core::Vec2 GraphSize{300.0f, 120.0f};
constexpr core::Vec2 PreviewSize{160.0f, 18.0f};

// A pointer cannot aim finer, and it keeps saved numbers short.
[[nodiscard]] f64 RoundTo(f32 Number, f64 PerUnit) noexcept {
    return std::round(static_cast<f64>(Number) * PerUnit) / PerUnit;
}

[[nodiscard]] f64 RoundLife(f32 Life) noexcept {
    return RoundTo(Life, 1000.0);
}

[[nodiscard]] core::Vec4 ReadColor(const Json& Color) {
    core::Vec4 Read{0.0f, 0.0f, 0.0f, 1.0f};
    for (usize Channel = 0; Channel < std::min<usize>(Color.Size(), 4u); ++Channel) {
        Read[static_cast<core::Vec4::length_type>(Channel)] = Color[Channel].AsF32().value_or(0.0f);
    }
    return Read;
}

[[nodiscard]] Json WriteColor(const core::Vec4& Color, bool WithAlpha) {
    constexpr f64 PerUnit = 10000.0;
    Json Written = Json::MakeArray({RoundTo(Color.r, PerUnit), RoundTo(Color.g, PerUnit), RoundTo(Color.b, PerUnit)});
    if (WithAlpha) {
        Written.PushBack(RoundTo(Color.a, PerUnit));
    }
    return Written;
}

// The value between the keys, as the engine blends it.
[[nodiscard]] core::Vec4 ValueAt(const std::vector<LifeKey>& Keys, f32 Life) {
    const auto Next = std::ranges::find_if(Keys, [Life](const LifeKey& Key) {
        return Key.Life >= Life;
    });
    if (Next == Keys.begin() || Next == Keys.end()) {
        return Keys.empty() ? core::Vec4{0.0f} : (Next == Keys.end() ? Keys.back() : Keys.front()).Value;
    }
    const LifeKey& Previous = *std::prev(Next);
    return glm::mix(Previous.Value, Next->Value, (Life - Previous.Life) / (Next->Life - Previous.Life));
}

// The graph's end for its largest value: a round number with some room to drag above it.
[[nodiscard]] f32 RoundUp(f32 Largest) noexcept {
    const f32 Wanted = Largest * 1.1f;
    const f32 Unit = std::pow(10.0f, std::floor(std::log10(Wanted)));
    for (const f32 Step : {1.0f, 1.5f, 2.0f, 3.0f, 5.0f, 7.5f}) {
        if (Wanted <= Unit * Step) {
            return Unit * Step;
        }
    }
    return Unit * 10.0f;
}

[[nodiscard]] core::Vec2 SizeOf(const EditorShell& Shell, std::string_view Node, core::Vec2 Fallback) {
    const std::optional<ui::UiNodeRect> Rect = Shell.FindNode(Node);
    return Rect.has_value() && Rect->SizePixels.x > 1.0f && Rect->SizePixels.y > 1.0f ? Rect->SizePixels : Fallback;
}

// The pointer's place in Rect without its edges, 0 to 1 inside.
[[nodiscard]] core::Vec2 ShareOf(const ui::UiNodeRect& Rect, core::Vec2 Pointer, core::Vec2 Edge) noexcept {
    return (Pointer - Rect.MinPixels - Edge) / glm::max(Rect.SizePixels - (Edge * 2.0f), core::Vec2{1.0f});
}

[[nodiscard]] core::Vec2 PointAt(core::Vec2 Size, core::Vec2 Edge, core::Vec2 Share) noexcept {
    return Edge + ((Size - (Edge * 2.0f)) * Share);
}

void AddChecker(ShapePainter& Painter, core::Vec2 Min, core::Vec2 Max) {
    const glm::uvec2 Count{glm::ceil((Max - Min) / CheckerPixels)};
    for (u32 Row = 0; Row < Count.y; ++Row) {
        for (u32 Column = 0; Column < Count.x; ++Column) {
            const core::Vec4 Shade{core::Vec3{(Row + Column) % 2u == 0u ? 0.45f : 0.75f}, 1.0f};
            const core::Vec2 Corner = Min + (core::Vec2{Column, Row} * CheckerPixels);
            Painter.AddGrid(Corner, glm::min(Corner + CheckerPixels, Max), 1, 1, [Shade](f32, f32) {
                return Shade;
            });
        }
    }
}

void AddGradient(ShapePainter& Painter, core::Vec2 Min, core::Vec2 Max, const std::vector<LifeKey>& Keys) {
    AddChecker(Painter, Min, Max);
    Painter.AddGrid(Min, Max, 64, 1, [&Keys](f32 Life, f32) {
        return ShowLinear(ValueAt(Keys, Life));
    });
}

void AddCurve(ShapePainter& Painter, const std::vector<core::Vec2>& Points, core::Vec2 Size) {
    core::Vec2 From{0.0f, Points.front().y};
    for (const core::Vec2 Point : Points) {
        Painter.AddLine(From, Point, LinePixels, LineColor);
        From = Point;
    }
    Painter.AddLine(From, {Size.x, From.y}, LinePixels, LineColor);
}

void AddRing(ShapePainter& Painter, core::Vec2 Center, u32 Inside) {
    Painter.AddSquare(Center, HandlePixels + 2.0f, DarkColor);
    Painter.AddSquare(Center, HandlePixels + 1.0f, WhiteColor);
    Painter.AddSquare(Center, HandlePixels - 0.5f, Inside);
}

// A color with its alpha over the color alone, so that a transparent one still shows what it is.
void AddColor(ShapePainter& Painter, core::Vec2 Min, core::Vec2 Max, const core::Vec4& Linear) {
    const core::Vec4 Shown = ShowLinear(Linear);
    const f32 Middle = (Min.y + Max.y) * 0.5f;
    AddChecker(Painter, Min, {Max.x, Middle});
    Painter.AddGrid(Min, {Max.x, Middle}, 1, 1, [Shown](f32, f32) {
        return Shown;
    });
    Painter.AddGrid({Min.x, Middle}, Max, 1, 1, [Shown](f32, f32) {
        return core::Vec4(core::Vec3(Shown), 1.0f);
    });
}

[[nodiscard]] ui::UiDrawing Draw(core::Vec2 Size, const std::function<void(ShapePainter&)>& Paint) {
    ui::UiDrawing Drawing{.SizePixels = Size, .Vertices = {}, .Indices = {}};
    ShapePainter Painter(Drawing.Vertices, Drawing.Indices);
    Paint(Painter);
    return Drawing;
}

}  // namespace

std::vector<LifeKey> ReadLifeKeys(const Json& Keys) {
    std::vector<LifeKey> Read;
    for (const Json& Key : Keys.Elements()) {
        const core::Vec4 Value =
            Key[1u].IsArray() ? ReadColor(Key[1u]) : core::Vec4{Key[1u].AsF32().value_or(0.0f), 0.0f, 0.0f, 0.0f};
        Read.push_back({.Life = Key[0u].AsF32().value_or(0.0f), .Value = Value});
    }
    return Read;
}

void ValueEditor::Toggle(const FieldRowSource& Opened) {
    const bool Same = Row.has_value() && Row->IsSameField(Opened);
    Close();
    if (!Same) {
        Row = Opened;
    }
}

void ValueEditor::Close() {
    ValueEditor Closed;
    Closed.ChosenColors = std::move(ChosenColors);
    *this = std::move(Closed);
}

bool ValueEditor::HasColor() const {
    return Row.has_value() && Row->IsColor();
}

bool ValueEditor::HasAlpha() const {
    return Keys.empty() ? Value.Size() == 4u : Value[Selected][1u].Size() == 4u;
}

core::Vec4 ValueEditor::GetColor() const {
    return Keys.empty() ? ReadColor(Value) : Keys[Selected].Value;
}

ValueEditor::ShownRange ValueEditor::FindRange() const {
    return HeldRange.value_or(RangeOf(Keys));
}

ValueEditor::ShownRange ValueEditor::RangeOf(std::span<const LifeKey> Keys) {
    const auto [Lowest, Highest] = std::ranges::minmax(Keys, {}, [](const LifeKey& Key) {
        return Key.Value.x;
    });
    ShownRange Range{.Bottom = 0.0f, .Top = Highest.Value.x > 0.0f ? RoundUp(Highest.Value.x) : 0.0f};
    if (Lowest.Value.x < 0.0f) {
        Range.Bottom = -RoundUp(-Lowest.Value.x);
    } else if (Range.Top == 0.0f) {
        Range.Top = 1.0f;
    }
    return Range;
}

void ValueEditor::SetValue(const Json& Shown) {
    Value = Shown;
    const usize KeyCount = Keys.size();
    Keys = Row.has_value() && Row->HasLifeKeys() ? ReadLifeKeys(Shown) : std::vector<LifeKey>{};
    if (Keys.size() != KeyCount) {
        // Undo or the AI took a key away or added one, so the color from before may be another key's.
        Before.reset();
    }
    Selected = Keys.empty() ? 0u : std::min(Selected, Keys.size() - 1u);
    if (HasColor()) {
        const auto Known = ChosenColors.find(NameColor());
        Picked = PickLinear(GetColor(), Known != ChosenColors.end() ? Known->second : Picked);
        Before = Before.value_or(GetColor());
    }
}

std::string ValueEditor::NameColor() const {
    return Row.has_value() ? std::format("{} {}", TypedAngles::KeyOf(*Row), Selected) : std::string();
}

void ValueEditor::SelectKey(usize Index) {
    Selected = Index;
    Before.reset();
}

std::optional<Json> ValueEditor::ChangeColor(const PickedColor& Color) {
    Picked = Color;
    Picked.Brightness = std::max(Picked.Brightness, 1.0f);
    if (const std::optional<f64> Limit = Row.has_value() ? Row->Field->Maximum : std::nullopt; Limit.has_value()) {
        Picked.Brightness = std::min(Picked.Brightness, static_cast<f32>(*Limit));
    }
    ChosenColors.insert_or_assign(NameColor(), Picked);
    return WriteLinear(Picked.ToLinear());
}

Json ValueEditor::WriteLinear(const core::Vec4& Linear) const {
    Json Written = WriteColor(Linear, HasAlpha());
    return Keys.empty() ? std::move(Written) : MoveKey(Value[Selected][0u].AsF64().value_or(0.0), std::move(Written));
}

Json ValueEditor::MoveKey(f64 Life, Json KeyValue) const {
    // The keys keep their order; one alone is a value without a time.
    const f32 Low = Selected == 0u ? 0.0f : Keys[Selected - 1u].Life + SmallestLifeGap;
    const f32 High = Keys.size() == 1u ? 0.0f
        : Selected + 1u == Keys.size() ? 1.0f
                                       : Keys[Selected + 1u].Life - SmallestLifeGap;
    Json Moved = Value;
    Moved[Selected] = Json::MakeArray({std::max(RoundLife(Low), std::min(RoundLife(High), Life)), std::move(KeyValue)});
    return Moved;
}

ValueEditor::Part ValueEditor::FindHeldPart(const EditorShell& Shell) {
    constexpr std::array<std::pair<std::string_view, Part>, 4> Parts = {{
        {"value_square", Part::Square},
        {"value_hue", Part::Hue},
        {"value_alpha", Part::Alpha},
        {"value_keys", Part::Key},
    }};
    const auto Held = std::ranges::find_if(Parts, [&Shell](const auto& Node) {
        return Shell.IsHeld(Node.first);
    });
    return Held != Parts.end() ? Held->second : Part::None;
}

core::Vec2 ValueEditor::FindHandle(const ui::UiNodeRect& Graph, const LifeKey& Key) const {
    const ShownRange Range = FindRange();
    const f32 Height = HasColor() ? 0.0f : (Key.Value.x - Range.Bottom) / (Range.Top - Range.Bottom);
    return Graph.MinPixels + PointAt(Graph.SizePixels, core::Vec2{EdgePixels}, {Key.Life, 1.0f - Height});
}

std::optional<Json> ValueEditor::PressKeys(const EditorShell& Shell, core::Vec2 Pointer) {
    const std::optional<ui::UiNodeRect> Rect = Shell.FindNode("value_keys");
    if (!Rect.has_value() || Keys.empty()) {
        return std::nullopt;
    }
    const bool Color = HasColor();
    HeldRange = FindRange();
    PressPixels = Pointer;
    std::optional<usize> Nearest;
    f32 NearestPixels = GrabPixels;
    for (usize Index = 0; Index < Keys.size(); ++Index) {
        const core::Vec2 Off = Pointer - FindHandle(*Rect, Keys[Index]);
        if (const f32 Pixels = Color ? std::abs(Off.x) : glm::length(Off); Pixels <= NearestPixels) {
            Nearest = Index;
            NearestPixels = Pixels;
            GrabOffset = Off;
        }
    }
    const f32 Life = std::clamp(ShareOf(*Rect, Pointer, core::Vec2{EdgePixels}).x, 0.0f, 1.0f);
    if (!Nearest.has_value()) {
        // Beside a key there is no room for another one.
        const auto Beside = std::ranges::find_if(Keys, [Life](const LifeKey& Key) {
            return std::abs(Key.Life - Life) < 2.0f * SmallestLifeGap;
        });
        if (Beside != Keys.end()) {
            Nearest = static_cast<usize>(Beside - Keys.begin());
            GrabOffset = Pointer - FindHandle(*Rect, *Beside);
        }
    }
    if (Nearest.has_value()) {
        if (*Nearest != Selected) {
            SelectKey(*Nearest);
        }
        return std::nullopt;
    }
    GrabOffset = core::Vec2{0.0f, 0.0f};
    if (Keys.size() >= MaxKeys) {
        Dragged = Part::None;
        Notice = {.Key = "editor.value.max_keys", .High = static_cast<f64>(MaxKeys)};
        return std::nullopt;
    }
    PressPixels.reset();
    const LifeKey Added{.Life = Life, .Value = ValueAt(Keys, Life)};
    const auto After = std::ranges::find_if(Keys, [Life](const LifeKey& Key) {
        return Key.Life > Life;
    });
    const auto Index = static_cast<usize>(After - Keys.begin());
    Json More = Json::MakeArray();
    for (usize Key = 0; Key <= Keys.size(); ++Key) {
        if (Key == Index) {
            More.PushBack(
                Json::MakeArray({RoundLife(Life), Color ? WriteColor(Added.Value, true) : Json(Added.Value.x)})
            );
        }
        if (Key < Keys.size()) {
            More.PushBack(Value[Key]);
        }
    }
    SelectKey(Index);
    SetValue(More);
    return DragKey(Shell, Pointer);
}

std::optional<Json> ValueEditor::DragKey(const EditorShell& Shell, core::Vec2 Pointer) const {
    const std::optional<ui::UiNodeRect> Rect = Shell.FindNode("value_keys");
    if (!Rect.has_value() || Keys.empty() || !Row.has_value()) {
        return std::nullopt;
    }
    core::Vec2 Share = ShareOf(*Rect, Pointer - GrabOffset, core::Vec2{EdgePixels});
    if (HasColor()) {
        return MoveKey(RoundLife(Share.x), Value[Selected][1u]);
    }
    const ShownRange Range = FindRange();
    if (Range.Bottom == 0.0f) {
        Share.y = std::min(Share.y, 1.0f);
    }
    f64 Number = KeepThreeDigits(static_cast<f64>(glm::mix(Range.Top, Range.Bottom, Share.y)));
    Number = std::max(Number, Row->Field->Minimum.value_or(Number));
    Number = std::min(Number, Row->Field->Maximum.value_or(Number));
    return MoveKey(RoundLife(Share.x), Number);
}

std::optional<Json> ValueEditor::FollowPointer(const EditorShell& Shell) {
    const std::optional<core::Vec2> Pointer = Shell.TryGetPointer();
    const Part Held = Row.has_value() ? FindHeldPart(Shell) : Part::None;
    if (Held == Part::None || !Pointer.has_value()) {
        Dragged = std::nullopt;
        HeldRange.reset();
        return std::nullopt;
    }
    if (!Dragged.has_value()) {
        Dragged = Held;
        if (Held == Part::Key) {
            return PressKeys(Shell, *Pointer);
        }
    }
    const auto ShareIn = [&](std::string_view Node) {
        const std::optional<ui::UiNodeRect> Rect = Shell.FindNode(Node);
        return Rect.has_value() ? glm::clamp(ShareOf(*Rect, *Pointer, {0.0f, 0.0f}), 0.0f, 1.0f) : core::Vec2{0.0f};
    };
    PickedColor Color = Picked;
    switch (*Dragged) {
        case Part::None:
            return std::nullopt;
        case Part::Key:
            // A press only picks the key.
            if (PressPixels.has_value() && glm::distance(*PressPixels, *Pointer) < DragStartPixels) {
                return std::nullopt;
            }
            PressPixels.reset();
            return DragKey(Shell, *Pointer);
        case Part::Square: {
            const core::Vec2 Share = ShareIn("value_square");
            Color.Saturation = Share.x;
            Color.Value = 1.0f - Share.y;
            break;
        }
        case Part::Hue:
            Color.Hue = ShareIn("value_hue").y;
            break;
        case Part::Alpha:
            Color.Alpha = 1.0f - ShareIn("value_alpha").y;
            break;
    }
    return ChangeColor(Color);
}

std::optional<Json> ValueEditor::ReadEdit(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.value_close"_id) {
        Close();
        return std::nullopt;
    }
    if (Action.Action == "editor.value_remove_key"_id && Keys.size() > 1u) {
        Json Fewer = Value;
        Fewer.EraseElement(Selected);
        SelectKey(Selected > 0u ? Selected - 1u : 0u);
        return Fewer;
    }
    if (Action.Action == "editor.value_restore"_id && Before.has_value()) {
        Picked = PickLinear(*Before, Picked);
        return WriteLinear(*Before);
    }
    // Input 0 is a keystroke; Enter (1) and leaving the field (2) both apply the text.
    if (Action.Input == 0.0f) {
        return std::nullopt;
    }
    if (Action.Action == "editor.value_hex"_id) {
        const std::optional<PickedColor> Named = ReadHexText(Action.Text, Picked);
        if (!Named.has_value()) {
            Notice = {.Key = "editor.value.not_a_color"};
        }
        // Leaving the field as it was must not round the color to the text's digits.
        const bool Changed = Named.has_value() && ToHexText(*Named, true) != ToHexText(Picked, true);
        return Changed ? ChangeColor(*Named) : std::nullopt;
    }
    const std::optional<f64> Number = ParseNumber(Action.Text);
    if (!Number.has_value()) {
        Notice = {.Key = "editor.value.not_a_number"};
        return std::nullopt;
    }
    if (Action.Action == "editor.value_brightness"_id) {
        if (*Number == RoundTo(Picked.Brightness, 1000.0)) {
            return std::nullopt;
        }
        PickedColor Color = Picked;
        Color.Brightness = static_cast<f32>(*Number);
        std::optional<Json> Changed = ChangeColor(Color);
        if (Picked.Brightness != Color.Brightness) {
            const f64 Kept = Picked.Brightness;
            Notice = *Number > Kept ? ValueNotice{.Key = "editor.value.at_most", .High = Kept}
                                    : ValueNotice{.Key = "editor.value.at_least", .Low = Kept};
        }
        return Changed;
    }
    if (Keys.empty()) {
        return std::nullopt;
    }
    if (Action.Action == "editor.value_life"_id) {
        Json Moved = MoveKey(*Number, Value[Selected][1u]);
        if (const f64 Life = Moved[Selected][0u].AsF64().value_or(0.0); Life != *Number) {
            Notice = {
                .Key = *Number > Life ? "editor.value.at_most" : "editor.value.at_least",
                .Low = Life,
                .High = Life
            };
        }
        return Moved;
    }
    if (Action.Action == "editor.value_number"_id) {
        return MoveKey(Value[Selected][0u].AsF64().value_or(0.0), *Number);
    }
    return std::nullopt;
}

void ValueEditor::Show(EditorShell& Shell) const {
    auto& State = Shell.GetResource<EditorValueResource>();
    State.Shown = Row.has_value();
    if (!Row.has_value()) {
        return;
    }
    State.Title = Row->Field->CppName;
    State.HasKeys = !Keys.empty();
    State.HasColor = HasColor();
    State.HasNumber = !Keys.empty() && !HasColor();
    State.HasAlpha = HasColor() && HasAlpha();
    State.CanRemoveKey = Keys.size() > 1u;
    State.LifeFixed = Keys.size() == 1u;
    if (!Keys.empty()) {
        const LifeKey& Key = Keys[Selected];
        State.Life = ShowNumber(Key.Life);
        State.Number = ShowNumber(Key.Value.x);
        State.KeysHeight = HasColor() ? "48px" : "120px";
        const ShownRange Range = FindRange();
        State.Top = HasColor() ? std::string() : ShowNumber(Range.Top);
        const core::Vec2 Size = SizeOf(Shell, "value_keys", GraphSize);
        Shell.SetDrawing(
            "value_keys"_id,
            Draw(Size, [&](ShapePainter& Painter) {
                const core::Vec2 Edge{EdgePixels};
                std::vector<core::Vec2> Points;
                for (const LifeKey& Each : Keys) {
                    const f32 Height = HasColor() ? 0.0f : (Each.Value.x - Range.Bottom) / (Range.Top - Range.Bottom);
                    Points.push_back(PointAt(Size, Edge, {Each.Life, 1.0f - Height}));
                }
                if (HasColor()) {
                    AddGradient(Painter, Edge, {Size.x - EdgePixels, Size.y - (EdgePixels * 2.0f)}, Keys);
                } else {
                    for (u32 Quarter = 0; Quarter <= 4u; ++Quarter) {
                        const f32 Share = static_cast<f32>(Quarter) / 4.0f;
                        Painter.AddLine(
                            PointAt(Size, Edge, {Share, 0.0f}),
                            PointAt(Size, Edge, {Share, 1.0f}),
                            1.0f,
                            GuideColor
                        );
                        Painter.AddLine(
                            PointAt(Size, Edge, {0.0f, Share}),
                            PointAt(Size, Edge, {1.0f, Share}),
                            1.0f,
                            GuideColor
                        );
                    }
                    AddCurve(Painter, Points, Size);
                }
                for (usize Index = 0; Index < Points.size(); ++Index) {
                    Painter.AddSquare(Points[Index], HandlePixels + 1.5f, DarkColor);
                    Painter.AddSquare(Points[Index], HandlePixels, Index == Selected ? SelectedColor : HandleColor);
                }
            })
        );
    }
    if (!HasColor()) {
        return;
    }
    State.Hex = ToHexText(Picked, HasAlpha());
    State.Brightness = std::format("{}", RoundTo(Picked.Brightness, 1000.0));
    const core::Vec2 Square = SizeOf(Shell, "value_square", GraphSize);
    Shell.SetDrawing("value_square"_id, Draw(Square, [&](ShapePainter& Painter) {
                         Painter.AddGrid({0.0f, 0.0f}, Square, 24, 24, [this](f32 Across, f32 Down) {
                             const PickedColor Shown{.Hue = Picked.Hue, .Saturation = Across, .Value = 1.0f - Down};
                             return core::Vec4(Shown.ToScreen(), 1.0f);
                         });
                         const core::Vec2 At = Square * core::Vec2{Picked.Saturation, 1.0f - Picked.Value};
                         AddRing(Painter, At, core::PackUiColor(core::Vec4(Picked.ToScreen(), 1.0f)));
                     }));
    const auto AddMark = [](ShapePainter& Painter, core::Vec2 Size, f32 Share) {
        const f32 Height = Size.y * Share;
        Painter.AddLine({0.0f, Height}, {Size.x, Height}, 4.0f, DarkColor);
        Painter.AddLine({0.0f, Height}, {Size.x, Height}, 2.0f, WhiteColor);
    };
    const core::Vec2 Strip = SizeOf(Shell, "value_hue", {18.0f, GraphSize.y});
    Shell.SetDrawing("value_hue"_id, Draw(Strip, [&](ShapePainter& Painter) {
                         Painter.AddGrid({0.0f, 0.0f}, Strip, 1, 6, [](f32, f32 Down) {
                             return core::Vec4(PickedColor{.Hue = Down, .Saturation = 1.0f}.ToScreen(), 1.0f);
                         });
                         AddMark(Painter, Strip, Picked.Hue);
                     }));
    Shell.SetDrawing("value_alpha"_id, Draw(Strip, [&](ShapePainter& Painter) {
                         AddChecker(Painter, {0.0f, 0.0f}, Strip);
                         Painter.AddGrid({0.0f, 0.0f}, Strip, 1, 1, [this](f32, f32 Down) {
                             return core::Vec4(Picked.ToScreen(), 1.0f - Down);
                         });
                         AddMark(Painter, Strip, 1.0f - Picked.Alpha);
                     }));
    const core::Vec2 Swatch = SizeOf(Shell, "value_before", {48.0f, 20.0f});
    Shell.SetDrawing("value_before"_id, Draw(Swatch, [&](ShapePainter& Painter) {
                         AddColor(Painter, {0.0f, 0.0f}, {Swatch.x * 0.5f, Swatch.y}, Before.value_or(GetColor()));
                         AddColor(Painter, {Swatch.x * 0.5f, 0.0f}, Swatch, GetColor());
                     }));
}

void DrawValuePreviews(std::string_view List, FieldRows& Rows, EditorShell& Shell) {
    for (usize Index = 0; Index < Rows.Items.size(); ++Index) {
        const FieldRowSource& Source = Rows.Sources[Index];
        if (!Source.IsColor() && !Source.HasLifeKeys()) {
            continue;
        }
        Rows.Items[Index].Drawing = std::format("{}:{}", List, Index);
        const Json Shown = ParticlePanel::ReadShown(Source);
        const std::vector<LifeKey> Keys = Source.HasLifeKeys() ? ReadLifeKeys(Shown) : std::vector<LifeKey>{};
        Shell.SetDrawing(
            core::StringId::FromText(Rows.Items[Index].Drawing),
            Draw(PreviewSize, [&](ShapePainter& Painter) {
                if (Keys.empty()) {
                    AddColor(Painter, {0.0f, 0.0f}, PreviewSize, ReadColor(Shown));
                } else if (Source.IsColor()) {
                    AddGradient(Painter, {0.0f, 0.0f}, PreviewSize, Keys);
                } else {
                    const ValueEditor::ShownRange Range = ValueEditor::RangeOf(Keys);
                    std::vector<core::Vec2> Points;
                    for (const LifeKey& Key : Keys) {
                        const f32 Height = (Key.Value.x - Range.Bottom) / (Range.Top - Range.Bottom);
                        Points.push_back(PointAt(PreviewSize, {0.0f, 2.0f}, {Key.Life, 1.0f - Height}));
                    }
                    AddCurve(Painter, Points, PreviewSize);
                }
            })
        );
    }
}

}  // namespace plana::editor
