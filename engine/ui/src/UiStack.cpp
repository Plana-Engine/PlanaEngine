#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "UiSystems.h"
#include "UiText.h"
#include "UiWriteKey.h"
#include "plana/core/Profiler.h"
#include "plana/world/Components.h"
#include "plana/world/SystemWorld.h"

namespace plana::ui {

namespace {

using StackWorld = world::SystemWorld<
    world::Reads<
        world::ChildOfComponent,
        PanelComponent,
        ZIndexComponent,
        GlobalZIndexComponent,
        TextComponent,
        TextRuntimeComponent,
        TextLayoutComponent,
        ImageNodeComponent,
        TextureNodeComponent,
        UiTextures,
        DrawingNodeComponent,
        UiDrawings,
        VideoNodeComponent,
        UiTransformComponent,
        UiOpacityComponent,
        UiRadialFillComponent,
        UiTransitionRuntimeComponent,
        UiAnimationRuntimeComponent,
        CheckboxComponent,
        SliderComponent,
        ScrollPositionComponent,
        UiScrollBarDrag,
        UiDrag,
        UiInput,
        TextInputComponent,
        TextInputRuntimeComponent,
        UiTime,
        UiStyles,
        UiScreens,
        UiViewport,
        UiScale,
        UiTextService>,
    world::Writes<UiLayoutService, NodeRuntimeComponent, UiDrawOutput, UiImageService, UiVideoService>>;

struct DrawPlace {
    core::Vec2 LayoutCenter{0.0f, 0.0f};
    core::Vec2 DrawCenter{0.0f, 0.0f};
    core::Vec2 Scale{1.0f, 1.0f};
    core::Radians Rotation{};
    f32 Opacity = 1.0f;

    [[nodiscard]] core::UiDrawTransform Transform() const {
        return core::UiDrawTransform{
            .Pivot = LayoutCenter,
            .PivotPosition = DrawCenter,
            .Scale = Scale,
            .Rotation = Rotation
        };
    }
    [[nodiscard]] f32 UniformScale() const {
        return std::min(Scale.x, Scale.y);
    }
};

core::Vec2 Rotate(core::Vec2 Point, core::Radians Angle) {
    if (Angle.Value == 0.0f) {
        return Point;
    }
    const f32 Cos = std::cos(Angle.Value);
    const f32 Sin = std::sin(Angle.Value);
    return core::Vec2{(Point.x * Cos) - (Point.y * Sin), (Point.x * Sin) + (Point.y * Cos)};
}

const UiTransitionValues* FindTransitionShown(StackWorld& World, world::EntityId Entity) {
    const auto* State = World.TryGet<UiTransitionRuntimeComponent>(Entity);
    return State != nullptr && State->Started ? &State->Shown : nullptr;
}

DrawPlace PlaceNode(
    StackWorld& World,
    world::EntityId Entity,
    const NodeRuntimeComponent& Placed,
    const DrawPlace& Parent
) {
    core::Vec2 TranslationPixels{0.0f, 0.0f};
    core::Vec2 Scale{1.0f, 1.0f};
    core::Degrees Rotation{};
    f32 Opacity = 1.0f;
    if (const UiTransitionValues* Shown = FindTransitionShown(World, Entity); Shown != nullptr) {
        TranslationPixels = Shown->TranslationPixels;
        Scale = Shown->Scale;
        Rotation = Shown->Rotation;
        Opacity = Shown->Opacity;
    } else {
        if (const auto* Transform = World.TryGet<UiTransformComponent>(Entity); Transform != nullptr) {
            TranslationPixels = Transform->TranslationPixels;
            Scale = Transform->Scale;
            Rotation = Transform->Rotation;
        }
        if (const auto* Own = World.TryGet<UiOpacityComponent>(Entity); Own != nullptr) {
            Opacity = Own->Value;
        }
    }
    if (const auto* Clip = World.TryGet<UiAnimationRuntimeComponent>(Entity); Clip != nullptr && Clip->Started) {
        TranslationPixels += Clip->TranslationPixels;
        Scale *= Clip->Scale;
        Rotation = Rotation + Clip->Rotation;
        Opacity *= Clip->Opacity;
    }
    const core::Vec2 LayoutCenter = Placed.PositionPixels + (Placed.SizePixels * 0.5f);
    const core::Vec2 Moved = LayoutCenter + (TranslationPixels * World.GetResource<UiScale>().Factor);
    return DrawPlace{
        .LayoutCenter = LayoutCenter,
        .DrawCenter = Parent.DrawCenter + Rotate(Parent.Scale * (Moved - Parent.LayoutCenter), Parent.Rotation),
        .Scale = Parent.Scale * Scale,
        .Rotation = Parent.Rotation + core::ToRadians(Rotation),
        .Opacity = Parent.Opacity * std::clamp(Opacity, 0.0f, 1.0f),
    };
}

using LayoutEntry = UiLayoutService::Entry;

std::vector<usize> OrderForDrawing(StackWorld& World, UiLayoutService& Layout) {
    const auto ZIndex = [&](const LayoutEntry* Item) {
        const auto* Z = World.TryGet<ZIndexComponent>(Item->Entity);
        return Z != nullptr ? Z->Value : 0;
    };
    std::unordered_map<u64, usize> LayerOfRoot;
    const std::vector<UiScreenLayer>& Layers = World.GetResource<UiScreens>().Layers;
    for (usize Layer = 0; Layer < Layers.size(); ++Layer) {
        for (const world::EntityRef& Root : Layers[Layer].Roots) {
            LayerOfRoot.insert_or_assign(World.Resolve(Root).Pack64(), Layer);
        }
    }
    const auto LayerOf = [&](const LayoutEntry* Root) {
        const auto Found = LayerOfRoot.find(Root->Entity.Pack64());
        return Found != LayerOfRoot.end() ? Found->second : usize{0};
    };
    std::ranges::stable_sort(Layout.Roots, {}, ZIndex);
    std::ranges::stable_sort(Layout.Roots, {}, LayerOf);
    std::vector<usize> RootLayers;
    RootLayers.reserve(Layout.Roots.size());
    for (const LayoutEntry* Root : Layout.Roots) {
        RootLayers.push_back(LayerOf(Root));
    }
    for (LayoutEntry* Parent : Layout.Nodes) {
        auto& Siblings = Parent->Children;
        if (Siblings.size() > 1 && !std::ranges::is_sorted(Siblings, {}, ZIndex)) {
            std::ranges::stable_sort(Siblings, {}, ZIndex);
        }
    }
    return RootLayers;
}

std::optional<core::UiScissor> ClipScissor(const NodeRuntimeComponent& Placed) {
    const core::Vec2 BoxMax = Placed.PositionPixels + Placed.SizePixels;
    if (Placed.ClipMaxPixels.x <= Placed.ClipMinPixels.x || Placed.ClipMaxPixels.y <= Placed.ClipMinPixels.y ||
        BoxMax.x < Placed.ClipMinPixels.x || BoxMax.y < Placed.ClipMinPixels.y ||
        Placed.PositionPixels.x > Placed.ClipMaxPixels.x || Placed.PositionPixels.y > Placed.ClipMaxPixels.y) {
        return std::nullopt;
    }
    const f32 Left = std::floor(Placed.ClipMinPixels.x);
    const f32 Top = std::floor(Placed.ClipMinPixels.y);
    return core::UiScissor{
        .X = static_cast<i32>(Left),
        .Y = static_cast<i32>(Top),
        .Width = static_cast<u32>(std::ceil(Placed.ClipMaxPixels.x) - Left),
        .Height = static_cast<u32>(std::ceil(Placed.ClipMaxPixels.y) - Top),
    };
}

core::UiRect PlaceRect(core::Vec2 Min, core::Vec2 BoxSize, const core::Vec4& CornerRadii, const DrawPlace& Place) {
    const core::Vec2 Size = BoxSize * Place.Scale;
    return core::UiRect{
        .Min = Place.Transform().Apply(Min + (BoxSize * 0.5f)) - (Size * 0.5f),
        .Size = Size,
        .CornerRadii = CornerRadii * Place.UniformScale(),
        .Rotation = Place.Rotation,
    };
}

void ApplyRadialFill(StackWorld& World, world::EntityId Entity, core::UiRect& Rect) {
    if (const auto* Radial = World.TryGet<UiRadialFillComponent>(Entity); Radial != nullptr) {
        Rect.RadialFraction = std::clamp(Radial->Fraction, 0.0f, 1.0f);
        Rect.RadialStart = core::ToRadians(Radial->Start);
    }
}

struct PanelColors {
    std::optional<core::Vec4> Background;
    core::Vec4 BackgroundEnd{0.0f};
    std::optional<core::Vec4> Border;
};

PanelColors ColorsOf(const UiPanelStyle& Style) {
    const core::Vec4 Fill = Style.BackgroundColor.value_or(core::Vec4{0.0f});
    return PanelColors{
        .Background = Style.BackgroundColor,
        .BackgroundEnd = Style.BackgroundEndColor.value_or(Fill),
        .Border = Style.BorderColor,
    };
}

// Rect holds where the panel is drawn and its border's width; its colors come from the style and Colors.
void DrawPanelRect(
    const UiPanelStyle* Style,
    const PanelColors& Colors,
    core::UiRect Rect,
    f32 Opacity,
    const core::UiScissor& Scissor,
    core::UiDrawList& Out
) {
    const core::Vec4 Fade{1.0f, 1.0f, 1.0f, Opacity};
    Rect.BorderWidth = Colors.Border.has_value() ? Rect.BorderWidth : 0.0f;
    if (!Colors.Background.has_value() && Rect.BorderWidth <= 0.0f) {
        return;
    }
    Rect.BorderColorRgba8 = Colors.Border.has_value() ? core::PackUiColor(*Colors.Border * Fade) : 0u;
    if (Style != nullptr && Colors.Background.has_value() && Colors.BackgroundEnd != *Colors.Background) {
        Rect.GradientDirection = Style->BackgroundDirection;
        Rect.GradientEndColorRgba8 = core::PackUiColor(Colors.BackgroundEnd * Fade);
    }
    Out.AddRect(
        core::UiRectDrawOptions{
            .Rect = Rect,
            .FillColorRgba8 = Colors.Background.has_value() ? core::PackUiColor(*Colors.Background * Fade) : 0u,
            .Scissor = Scissor,
        }
    );
}

void DrawPanelImage(
    StackWorld& World,
    const UiPanelStyle* Style,
    core::Vec2 Min,
    core::Vec2 Size,
    const DrawPlace& Place,
    const core::UiScissor& Scissor,
    core::UiDrawList& Out
) {
    if (Style == nullptr || Style->Image.empty()) {
        return;
    }
    const UiImageInfo* Image = World.GetResource<UiImageService>().Find(Style->Image);
    if (Image == nullptr) {
        return;
    }
    Out.AddNineSlice(
        core::UiNineSliceDrawOptions{
            .Min = Min,
            .Size = Size,
            .SliceImagePixels = Style->SlicePixels,
            .ImageSizePixels = Image->SizePixels,
            .Scale = World.GetResource<UiScale>().Factor,
            .ColorRgba8 = core::PackUiColor(Style->ImageColor * core::Vec4(1.0f, 1.0f, 1.0f, Place.Opacity)),
            .BindlessTextureIndex = Image->BindlessTextureIndex,
            .Transform = Place.Transform(),
            .Scissor = Scissor,
        }
    );
}

struct WidgetPart {
    core::StringId Style;
    core::Vec2 Min{0.0f, 0.0f};
    core::Vec2 Size{0.0f, 0.0f};
    f32 CornerRadius = 0.0f;
    f32 BorderWidth = 0.0f;
};

void DrawWidgetPart(
    StackWorld& World,
    const WidgetPart& Part,
    const DrawPlace& Place,
    const core::UiScissor& Scissor,
    core::UiDrawList& Out
) {
    const UiPanelStyle* Style = World.GetResource<UiStyles>().FindPanel(Part.Style);
    if (Style == nullptr || Part.Size.x <= 0.0f || Part.Size.y <= 0.0f) {
        return;
    }
    core::UiRect Rect = PlaceRect(Part.Min, Part.Size, core::Vec4(Part.CornerRadius), Place);
    Rect.BorderWidth = Part.BorderWidth * Place.UniformScale();
    DrawPanelRect(Style, ColorsOf(*Style), Rect, Place.Opacity, Scissor, Out);
    DrawPanelImage(World, Style, Part.Min, Part.Size, Place, Scissor, Out);
}

void DrawWidgetParts(
    StackWorld& World,
    world::EntityId Entity,
    const NodeRuntimeComponent& Placed,
    const DrawPlace& Place,
    const core::UiScissor& Scissor,
    core::UiDrawList& Out
) {
    const UiStyles& Styles = World.GetResource<UiStyles>();
    const f32 Scale = World.GetResource<UiScale>().Factor;
    if (const auto* Checkbox = World.TryGet<CheckboxComponent>(Entity); Checkbox != nullptr) {
        if (const UiCheckboxStyle* Style = Styles.FindCheckbox(Checkbox->Style); Style != nullptr) {
            const f32 BoxSize = Style->BoxSizePixels * Scale;
            const core::Vec2 BoxMin{
                Placed.InsideBorder().MinPixels.x,
                Placed.PositionPixels.y + ((Placed.SizePixels.y - BoxSize) * 0.5f),
            };
            const f32 Radius = Style->CornerRadiusPixels * Scale;
            const f32 Border = Style->BorderPixels * Scale;
            const WidgetPart Box{
                .Style = Style->Box,
                .Min = BoxMin,
                .Size = core::Vec2(BoxSize),
                .CornerRadius = Radius,
                .BorderWidth = Border,
            };
            DrawWidgetPart(World, Box, Place, Scissor, Out);
            if (Checkbox->Checked) {
                const f32 Inset = Style->CheckInsetPixels * Scale;
                const WidgetPart Check{
                    .Style = Style->Check,
                    .Min = BoxMin + core::Vec2(Inset),
                    .Size = core::Vec2(BoxSize - (2.0f * Inset)),
                    .CornerRadius = std::max(Radius - Inset, 0.0f),
                    .BorderWidth = Border,
                };
                DrawWidgetPart(World, Check, Place, Scissor, Out);
            }
        }
    }
    if (const auto* Slider = World.TryGet<SliderComponent>(Entity); Slider != nullptr) {
        if (const UiSliderStyle* Style = Styles.FindSlider(Slider->Style); Style != nullptr) {
            const SliderTrack Track = PlaceSliderTrack(Placed, *Style, Scale);
            WidgetPart Part{
                .Style = Style->Track,
                .Min = Track.Min,
                .Size = Track.Size,
                .CornerRadius = Style->CornerRadiusPixels * Scale,
                .BorderWidth = Style->BorderPixels * Scale,
            };
            DrawWidgetPart(World, Part, Place, Scissor, Out);
            const f32 ThumbX = Track.TravelStart.x + (Slider->Fraction() * Track.TravelPixels);
            Part.Style = Style->Fill;
            Part.Size.x = ThumbX - Track.Min.x;
            DrawWidgetPart(World, Part, Place, Scissor, Out);
            Part.Style = Style->Thumb;
            Part.Min = core::Vec2{ThumbX, Track.TravelStart.y} - (Track.ThumbSize * 0.5f);
            Part.Size = Track.ThumbSize;
            DrawWidgetPart(World, Part, Place, Scissor, Out);
        }
    }
}

struct EditMarks {
    const UiTextInputStyle* Style = nullptr;
    f32 LineHeight = 0.0f;
    f32 WidestLine = 0.0f;
    UiCaretStop SelectionMin;
    UiCaretStop SelectionMax;
    UiCaretStop CompositionMin;
    UiCaretStop CompositionMax;
    UiCaretStop Caret;
    bool CaretShown = false;
};

std::optional<EditMarks> FindEditMarks(StackWorld& World, world::EntityId Entity, const TextRuntimeComponent& Text) {
    constexpr f64 CaretBlinkSec = 0.5;
    const auto* Parent = World.TryGet<world::ChildOfComponent>(Entity);
    const world::EntityId Field = Parent != nullptr ? World.Resolve(Parent->Parent) : world::EntityId{};
    const auto* Input = Field.IsValid() ? World.TryGet<TextInputComponent>(Field) : nullptr;
    const auto* State = Field.IsValid() ? World.TryGet<TextInputRuntimeComponent>(Field) : nullptr;
    const UiTextInputStyle* Style =
        Input != nullptr ? World.GetResource<UiStyles>().FindTextInput(Input->Style) : nullptr;
    if (State == nullptr || !State->Editing || Style == nullptr) {
        return std::nullopt;
    }
    const auto Composition = static_cast<u32>(State->Composition.size());
    const bool Typed = !Input->Text.empty() || Composition > 0;
    const auto At = [&](u32 Byte) {
        return Typed ? FindCaretStop(Text.CaretStops, Byte) : UiCaretStop{};
    };
    const u32 First = std::min(State->CaretByte, State->AnchorByte);
    const u32 Last = std::max(State->CaretByte, State->AnchorByte);
    const f64 Blink = World.GetResource<UiTime>().ElapsedSec - State->CaretMovedSec;
    return EditMarks{
        .Style = Style,
        .LineHeight = Text.LineHeightPixels,
        .WidestLine = Text.SizePixels.x,
        .SelectionMin = At(First),
        .SelectionMax = At(Last),
        .CompositionMin = At(State->CaretByte),
        .CompositionMax = At(State->CaretByte + Composition),
        .Caret = At(State->CaretByte + Composition),
        .CaretShown = std::fmod(std::max(Blink, 0.0), 2.0 * CaretBlinkSec) < CaretBlinkSec,
    };
}

void DrawEditMarks(
    StackWorld& World,
    const EditMarks& Marks,
    const NodeRuntimeComponent& Placed,
    const DrawPlace& Place,
    const core::UiScissor& Scissor,
    bool OverText,
    core::UiDrawList& Out
) {
    const f32 Scale = World.GetResource<UiScale>().Factor;
    const core::Vec2 Origin = Placed.InsidePadding().MinPixels;
    const f32 Thickness = Marks.Style->CaretWidthPixels * Scale;
    // Between two places in the text, over every line from the first to the last and from Top to the line's end.
    const auto DrawSpan = [&](core::StringId Style, const UiCaretStop& From, const UiCaretStop& To, f32 Top) {
        for (u32 Line = From.Line; Line <= To.Line; ++Line) {
            const f32 Left = Line == From.Line ? From.XPixels : 0.0f;
            const f32 Right = Line == To.Line ? To.XPixels : Marks.WidestLine;
            const WidgetPart Part{
                .Style = Style,
                .Min = Origin + core::Vec2{Left, (static_cast<f32>(Line) * Marks.LineHeight) + Top},
                .Size = core::Vec2{Right - Left, Marks.LineHeight - Top},
            };
            DrawWidgetPart(World, Part, Place, Scissor, Out);
        }
    };
    if (!OverText) {
        DrawSpan(Marks.Style->Selection, Marks.SelectionMin, Marks.SelectionMax, 0.0f);
        return;
    }
    DrawSpan(Marks.Style->Caret, Marks.CompositionMin, Marks.CompositionMax, Marks.LineHeight - Thickness);
    if (Marks.CaretShown) {
        const WidgetPart Caret{
            .Style = Marks.Style->Caret,
            .Min = Origin + core::Vec2{Marks.Caret.XPixels, static_cast<f32>(Marks.Caret.Line) * Marks.LineHeight},
            .Size = core::Vec2{Thickness, Marks.LineHeight},
        };
        DrawWidgetPart(World, Caret, Place, Scissor, Out);
    }
}

void AddDrawing(
    const UiDrawing& Drawing,
    const core::UiRect& Rect,
    f32 Opacity,
    const core::UiScissor& Scissor,
    core::UiDrawList& Out
) {
    const core::UiDrawTransform Stretch{
        .Pivot = Drawing.SizePixels * 0.5f,
        .PivotPosition = Rect.Min + (Rect.Size * 0.5f),
        .Scale = Rect.Size / Drawing.SizePixels,
        .Rotation = Rect.Rotation,
    };
    core::UiDrawCommand Command{
        .FirstIndex = static_cast<u32>(Out.Indices.size()),
        .IndexCount = static_cast<u32>(Drawing.Indices.size()),
        .VertexOffset = static_cast<i32>(Out.Vertices.size()),
        .Scissor = Scissor,
    };
    for (core::UiVertex Vertex : Drawing.Vertices) {
        const auto Alpha = static_cast<u32>(std::lround(static_cast<f32>(Vertex.ColorRgba8 >> 24u) * Opacity));
        Vertex.Position = Stretch.Apply(Vertex.Position);
        Vertex.ColorRgba8 = (Vertex.ColorRgba8 & 0x00FFFFFFu) | (Alpha << 24u);
        Out.Vertices.push_back(Vertex);
    }
    Out.Indices.insert(Out.Indices.end(), Drawing.Indices.begin(), Drawing.Indices.end());
    if (Command.IndexCount > 0u) {
        Out.Commands.push_back(Command);
    }
}

struct ShownColors {
    PanelColors Panel;
    std::optional<core::Vec4> Text;
};

// A playing clip wins over a transition, which wins over the style.
[[nodiscard]] ShownColors FindShownColors(StackWorld& World, world::EntityId Entity) {
    const UiStyles& Styles = World.GetResource<UiStyles>();
    ShownColors Colors;
    const auto* Panel = World.TryGet<PanelComponent>(Entity);
    if (const UiPanelStyle* Style = Panel != nullptr ? Styles.FindPanel(Panel->Style) : nullptr; Style != nullptr) {
        Colors.Panel = ColorsOf(*Style);
    }
    const auto* Text = World.TryGet<TextRuntimeComponent>(Entity);
    if (const UiTextStyle* Style = Text != nullptr ? Styles.FindText(Text->Style) : nullptr; Style != nullptr) {
        Colors.Text = Style->Color;
    }
    if (const UiTransitionValues* Shown = FindTransitionShown(World, Entity); Shown != nullptr) {
        if (Panel != nullptr) {
            const bool Filled = Shown->FillColor.a > 0.0f || Shown->FillEndColor.a > 0.0f;
            Colors.Panel.Background = Filled ? std::optional(Shown->FillColor) : std::nullopt;
            Colors.Panel.BackgroundEnd = Shown->FillEndColor;
            Colors.Panel.Border = Shown->BorderColor.a > 0.0f ? std::optional(Shown->BorderColor) : std::nullopt;
        }
        if (Colors.Text.has_value()) {
            Colors.Text = Shown->TextColor;
        }
    }
    if (const auto* Clip = World.TryGet<UiAnimationRuntimeComponent>(Entity); Clip != nullptr && Clip->Started) {
        if (Clip->FillColor.has_value()) {
            Colors.Panel.Background = Clip->FillColor;
            Colors.Panel.BackgroundEnd = *Clip->FillColor;
        }
        Colors.Panel.Border = Clip->BorderColor.has_value() ? Clip->BorderColor : Colors.Panel.Border;
        if (Colors.Text.has_value() && Clip->TextColor.has_value()) {
            Colors.Text = Clip->TextColor;
        }
    }
    return Colors;
}

void DrawPanel(
    StackWorld& World,
    world::EntityId Entity,
    const NodeRuntimeComponent& Placed,
    const DrawPlace& Place,
    const core::UiScissor& Scissor,
    const PanelColors& Colors,
    core::UiDrawList& Out
) {
    const auto* Panel = World.TryGet<PanelComponent>(Entity);
    const UiPanelStyle* Style = Panel != nullptr ? World.GetResource<UiStyles>().FindPanel(Panel->Style) : nullptr;
    core::UiRect Rect = PlaceRect(Placed.PositionPixels, Placed.SizePixels, Placed.BorderRadiusPixels, Place);
    Rect.BorderWidth = Placed.BorderPixels * Place.UniformScale();
    ApplyRadialFill(World, Entity, Rect);
    DrawPanelRect(Style, Colors, Rect, Place.Opacity, Scissor, Out);
    DrawPanelImage(World, Style, Placed.PositionPixels, Placed.SizePixels, Place, Scissor, Out);
}

void DrawPictures(
    StackWorld& World,
    world::EntityId Entity,
    const NodeRuntimeComponent& Placed,
    const DrawPlace& Place,
    const core::UiScissor& Scissor,
    core::UiDrawList& Out
) {
    const core::Vec4 Fade{1.0f, 1.0f, 1.0f, Place.Opacity};
    core::UiRectDrawOptions Picture{
        .Rect = PlaceRect(Placed.PositionPixels, Placed.SizePixels, Placed.BorderRadiusPixels, Place),
        .FillColorRgba8 = core::PackUiColor(Fade),
        .Scissor = Scissor,
    };
    ApplyRadialFill(World, Entity, Picture.Rect);
    if (const auto* Image = World.TryGet<ImageNodeComponent>(Entity); Image != nullptr && !Image->Image.empty()) {
        if (const UiImageInfo* Found = World.GetResource<UiImageService>().Find(Image->Image); Found != nullptr) {
            const core::Vec4* Tint = World.GetResource<UiStyles>().FindColor(Image->Color);
            core::UiRectDrawOptions Tinted = Picture;
            Tinted.BindlessTextureIndex = Found->BindlessTextureIndex;
            Tinted.FillColorRgba8 = Tint != nullptr ? core::PackUiColor(*Tint * Fade) : Picture.FillColorRgba8;
            Out.AddRect(Tinted);
        }
    }
    if (const auto* Texture = World.TryGet<TextureNodeComponent>(Entity); Texture != nullptr) {
        const auto& Named = World.GetResource<UiTextures>().Textures;
        if (const auto Found = Named.find(Texture->Texture);
            Found != Named.end() && Found->second.BindlessTextureIndex != core::UiNoTexture) {
            Picture.BindlessTextureIndex = Found->second.BindlessTextureIndex;
            Out.AddRect(Picture);
        }
    }
    if (const auto* Shapes = World.TryGet<DrawingNodeComponent>(Entity); Shapes != nullptr) {
        const auto& Named = World.GetResource<UiDrawings>().Drawings;
        if (const auto Found = Named.find(Shapes->Drawing); Found != Named.end()) {
            AddDrawing(Found->second, Picture.Rect, Place.Opacity, Scissor, Out);
        }
    }
    if (const auto* Video = World.TryGet<VideoNodeComponent>(Entity); Video != nullptr && !Video->Video.empty()) {
        const std::optional<UiVideoFrame> Frame = World.GetResource<UiVideoService>().Show(
            UiVideoPlayOptions{
                .NodeKey = Entity.Pack64(),
                .Video = Video->Video,
                .Loop = Video->Loop,
                .FinishedAction = Video->FinishedAction,
            }
        );
        if (Frame.has_value()) {
            Picture.BindlessTextureIndex = Frame->LumaTextureIndex;
            Out.AddVideoRect(Picture, Frame->Chroma);
        }
    }
}

void DrawText(
    StackWorld& World,
    world::EntityId Entity,
    const NodeRuntimeComponent& Placed,
    const DrawPlace& Place,
    const core::UiScissor& Scissor,
    const std::optional<core::Vec4>& Color,
    core::UiDrawList& Out
) {
    const auto* Text = World.TryGet<TextRuntimeComponent>(Entity);
    if (Text == nullptr) {
        return;
    }
    const std::optional<EditMarks> Marks = FindEditMarks(World, Entity, *Text);
    const auto* Layout = World.TryGet<TextLayoutComponent>(Entity);
    if (Marks.has_value()) {
        DrawEditMarks(World, *Marks, Placed, Place, Scissor, false, Out);
    }
    if (!Text->Glyphs.empty() && Color.has_value()) {
        core::UiSdfTextDrawOptions Letters{
            .Quads = Text->Glyphs,
            .Offset = Placed.InsidePadding().MinPixels,
            .BindlessTextureIndex = World.GetResource<UiTextService>().GetAtlasTexture(),
            .Transform = Place.Transform(),
            .Scissor = Scissor,
            .VisibleRatio = Layout != nullptr ? Layout->VisibleRatio : 1.0f,
        };
        const UiTextStyle* Style = World.GetResource<UiStyles>().FindText(Text->Style);
        if (Style != nullptr && Style->OutlinePixels > 0.0f) {
            Letters.GrowPixels = Style->OutlinePixels * World.GetResource<UiScale>().Factor * Place.UniformScale();
            Letters.ColorRgba8 =
                core::PackUiColor(Style->OutlineColor * core::Vec4{1.0f, 1.0f, 1.0f, Color->a * Place.Opacity});
            Out.AddSdfText(Letters);
        }
        Letters.GrowPixels = 0.0f;
        Letters.ColorRgba8 = core::PackUiColor(*Color * core::Vec4{1.0f, 1.0f, 1.0f, Place.Opacity});
        Out.AddSdfText(Letters);
    }
    if (Marks.has_value()) {
        DrawEditMarks(World, *Marks, Placed, Place, Scissor, true, Out);
    }
}

void DrawNode(
    StackWorld& World,
    world::EntityId Entity,
    const NodeRuntimeComponent& Placed,
    const DrawPlace& Place,
    const core::UiScissor& Scissor,
    core::UiDrawList& Out
) {
    const ShownColors Colors = FindShownColors(World, Entity);
    DrawPanel(World, Entity, Placed, Place, Scissor, Colors.Panel, Out);
    DrawWidgetParts(World, Entity, Placed, Place, Scissor, Out);
    DrawPictures(World, Entity, Placed, Place, Scissor, Out);
    DrawText(World, Entity, Placed, Place, Scissor, Colors.Text, Out);
}

void DrawScrollBar(
    StackWorld& World,
    world::EntityId Entity,
    const NodeRuntimeComponent& Placed,
    const DrawPlace& Place,
    const core::UiScissor& Scissor,
    core::UiDrawList& Out
) {
    const auto* Scroll = World.TryGet<ScrollPositionComponent>(Entity);
    const UiScrollBarStyle* Style =
        Scroll != nullptr ? World.GetResource<UiStyles>().FindScrollBar(Scroll->Bar) : nullptr;
    if (Style == nullptr) {
        return;
    }
    const f32 Scale = World.GetResource<UiScale>().Factor;
    const std::optional<ScrollBarPlace> Bar = PlaceScrollBar(Placed, *Style, Scale);
    if (!Bar.has_value()) {
        return;
    }
    const bool Dragged = World.Resolve(World.GetResource<UiScrollBarDrag>().Node) == Entity;
    const f32 Radius = Style->CornerRadiusPixels * Scale;
    DrawWidgetPart(
        World,
        WidgetPart{.Style = Style->Track, .Min = Bar->TrackMin, .Size = Bar->TrackSize, .CornerRadius = Radius},
        Place,
        Scissor,
        Out
    );
    DrawWidgetPart(
        World,
        WidgetPart{
            .Style = Dragged ? Style->ThumbDragged : Style->Thumb,
            .Min = Bar->ThumbMin,
            .Size = Bar->ThumbSize,
            .CornerRadius = Radius,
        },
        Place,
        Scissor,
        Out
    );
}

struct StackWalk {
    struct DeferredNode {
        const LayoutEntry* Node;
        DrawPlace Parent;
        i32 Value = 0;
    };

    StackWorld& World;
    core::UiDrawList& Out;
    // The node being dragged (invalid for none) follows the pointer over everything else.
    world::EntityId Dragged{};
    core::Vec2 DragPixels{0.0f, 0.0f};
    std::vector<DeferredNode> Deferred;
    u32 NextIndex = 0;

    void Draw(const LayoutEntry* Root, const DrawPlace& RootParent, bool RootDeferred = false) {
        struct PendingNode {
            const LayoutEntry* Node;
            DrawPlace Parent;
            bool BarOnly = false;
        };
        std::vector<PendingNode> Pending{PendingNode{.Node = Root, .Parent = RootParent}};
        while (!Pending.empty()) {
            const PendingNode Item = Pending.back();
            Pending.pop_back();
            if (Item.BarOnly) {
                DrawBar(Item.Node->Entity, Item.Parent);
                continue;
            }
            if (const auto* Global = World.TryGet<GlobalZIndexComponent>(Item.Node->Entity);
                Global != nullptr && !(RootDeferred && Item.Node == Root)) {
                Deferred.push_back(DeferredNode{.Node = Item.Node, .Parent = Item.Parent, .Value = Global->Value});
                continue;
            }
            if (Dragged.IsValid() && Item.Node->Entity == Dragged && !(RootDeferred && Item.Node == Root)) {
                DrawPlace Parent = Item.Parent;
                Parent.DrawCenter += DragPixels;
                Deferred.push_back(
                    DeferredNode{.Node = Item.Node, .Parent = Parent, .Value = std::numeric_limits<i32>::max()}
                );
                continue;
            }
            const DrawPlace Place = DrawOne(Item.Node->Entity, Item.Parent);
            if (World.Has<ScrollPositionComponent>(Item.Node->Entity)) {
                Pending.push_back(PendingNode{.Node = Item.Node, .Parent = Place, .BarOnly = true});
            }
            for (const LayoutEntry* Child : std::views::reverse(Item.Node->Children)) {
                Pending.push_back(PendingNode{.Node = Child, .Parent = Place});
            }
        }
    }

    void DrawBar(world::EntityId Entity, const DrawPlace& Place) {
        const auto* Placed = World.TryGet<NodeRuntimeComponent>(Entity);
        if (Placed == nullptr || !Placed->Shown || Place.Opacity <= 0.0f) {
            return;
        }
        if (const std::optional<core::UiScissor> Scissor = ClipScissor(*Placed); Scissor.has_value()) {
            DrawScrollBar(World, Entity, *Placed, Place, *Scissor, Out);
        }
    }

    DrawPlace DrawOne(world::EntityId Entity, const DrawPlace& Parent) {
        auto* Placed = World.TryGet<NodeRuntimeComponent>(Entity);
        if (Placed == nullptr) {
            return Parent;
        }
        const DrawPlace Place = PlaceNode(World, Entity, *Placed, Parent);
        Placed->DrawCenterPixels = Place.DrawCenter;
        Placed->DrawScale = Place.Scale;
        Placed->DrawRotation = Place.Rotation;
        Placed->DrawOpacity = Place.Opacity;
        if (Placed->Shown) {
            Placed->StackIndex = NextIndex++;
            if (const std::optional<core::UiScissor> Scissor = ClipScissor(*Placed);
                Scissor.has_value() && Place.Opacity > 0.0f) {
                DrawNode(World, Entity, *Placed, Place, *Scissor, Out);
            }
        }
        return Place;
    }
};

void StackSystem(StackWorld& World) {
    PLANA_PROFILE_SCOPE("ui.stack");
    const UiViewport& Display = World.GetResource<UiViewport>();
    core::UiDrawList& Out = World.GetResource<UiDrawOutput>().DrawList;
    Out.Clear();
    Out.DisplayWidth = Display.WidthPixels;
    Out.DisplayHeight = Display.HeightPixels;

    auto& Layout = World.GetResource<UiLayoutService>();
    const auto RootLayers = OrderForDrawing(World, Layout);
    StackWalk Walk{.World = World, .Out = Out};
    if (const UiDrag& Drag = World.GetResource<UiDrag>(); Drag.Dragging) {
        Walk.Dragged = World.Resolve(Drag.Source);
        Walk.DragPixels = World.GetResource<UiInput>().PointerPixels - Drag.StartPixels;
    }
    for (usize First = 0; First < Layout.Roots.size();) {
        usize End = First;
        while (End < Layout.Roots.size() && RootLayers[End] == RootLayers[First]) {
            Walk.Draw(Layout.Roots[End++], DrawPlace{});
        }
        while (!Walk.Deferred.empty()) {
            std::vector<StackWalk::DeferredNode> Round = std::exchange(Walk.Deferred, {});
            std::ranges::stable_sort(Round, {}, &StackWalk::DeferredNode::Value);
            for (const StackWalk::DeferredNode& Item : Round) {
                Walk.Draw(Item.Node, Item.Parent, true);
            }
        }
        First = End;
    }
}

}  // namespace

SliderTrack PlaceSliderTrack(const NodeRuntimeComponent& Placed, const UiSliderStyle& Style, f32 Scale) {
    const auto [ContentMin, ContentSize] = Placed.InsidePadding();
    const f32 MiddleY = ContentMin.y + (ContentSize.y * 0.5f);
    const f32 Thickness = Style.TrackThicknessPixels * Scale;
    const core::Vec2 ThumbSize = Style.ThumbSizePixels * Scale;
    return SliderTrack{
        .Min = core::Vec2{ContentMin.x, MiddleY - (Thickness * 0.5f)},
        .Size = core::Vec2{ContentSize.x, Thickness},
        .TravelStart = core::Vec2{ContentMin.x + (ThumbSize.x * 0.5f), MiddleY},
        .TravelPixels = std::max(ContentSize.x - ThumbSize.x, 0.0f),
        .ThumbSize = ThumbSize,
    };
}

std::optional<ScrollBarPlace> PlaceScrollBar(
    const NodeRuntimeComponent& Placed,
    const UiScrollBarStyle& Style,
    f32 Scale
) {
    const NodeArea View = Placed.InsideBorder();
    const f32 Visible = View.SizePixels.y;
    const f32 Reach = Placed.ScrollReachPixels().y;
    if (!(Visible > 0.0f) || Reach <= 0.5f) {
        return std::nullopt;
    }
    const f32 Width = Style.WidthPixels * Scale;
    const f32 Thumb =
        std::min(std::max(Visible * Visible / Placed.ContentSizePixels.y, Style.MinThumbPixels * Scale), Visible);
    const f32 Travel = Visible - Thumb;
    const f32 Fraction = std::clamp(Placed.ScrollOffsetPixels.y / Reach, 0.0f, 1.0f);
    const core::Vec2 TrackMin{View.MaxPixels().x - Width, View.MinPixels.y};
    return ScrollBarPlace{
        .TrackMin = TrackMin,
        .TrackSize = core::Vec2{Width, Visible},
        .ThumbMin = TrackMin + core::Vec2{0.0f, Travel * Fraction},
        .ThumbSize = core::Vec2{Width, Thumb},
        .TravelPixels = Travel,
        .ReachPixels = Reach,
    };
}

const UiImageInfo* UiImageService::Find(const std::string& Path) {
    if (const auto Found = Images.find(Path); Found != Images.end()) {
        return &Found->second;
    }
    if (!Resolve) {
        return nullptr;
    }
    const std::optional<UiImageInfo> Resolved = Resolve(Path);
    if (!Resolved || Resolved->BindlessTextureIndex == core::UiNoTexture) {
        return nullptr;
    }
    return &Images.insert_or_assign(Path, *Resolved).first->second;
}

core::Result<void> AddStackSystems(UiScheduler& Systems) {
    return Systems.AddSystem(
        world::MakeSystem<UiStage>({.Name = "ui.stack", .Stage = UiStage::Stack}, &StackSystem, UiWrite)
    );
}

}  // namespace plana::ui
