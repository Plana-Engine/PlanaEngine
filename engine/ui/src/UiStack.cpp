// ui.stack: the draw order of every shown Node and the frame's draw list (UiDrawOutput).

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <unordered_map>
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
        NodeComponent,
        world::ChildOfComponent,
        PanelComponent,
        ZIndexComponent,
        TextComponent,
        TextRuntimeComponent,
        ImageNodeComponent,
        UiStyles,
        UiViewport,
        UiScale,
        UiTextService>,
    world::Writes<NodeRuntimeComponent, UiDrawOutput, UiImageService>>;

u32 PackColor(const core::Vec4& Color) {
    const auto Channel = [](f32 Value, u32 Shift) {
        return static_cast<u32>(std::lround(std::clamp(Value, 0.0f, 1.0f) * 255.0f)) << Shift;
    };
    return Channel(Color.r, 0u) | Channel(Color.g, 8u) | Channel(Color.b, 16u) | Channel(Color.a, 24u);
}

// Children of each Node and the roots, siblings in ZIndex order (child order on ties).
struct StackTree {
    std::vector<world::EntityId> Roots;
    std::unordered_map<u64, std::vector<world::EntityId>> Children;
};

StackTree CollectStackTree(StackWorld& World) {
    StackTree Tree;
    World.Each<NodeComponent>([&](world::EntityId Entity, const NodeComponent&) {
        const auto* Parent = World.TryGet<world::ChildOfComponent>(Entity);
        const world::EntityId ParentEntity = Parent != nullptr ? World.Resolve(Parent->Parent) : world::EntityId{};
        if (ParentEntity.IsValid() && World.Has<NodeComponent>(ParentEntity)) {
            // Layout skips the children of a Text node, so they do not draw either.
            if (!World.Has<TextComponent>(ParentEntity)) {
                Tree.Children[ParentEntity.Pack64()].push_back(Entity);
            }
        } else {
            Tree.Roots.push_back(Entity);
        }
    });
    const auto ByZIndex = [&](world::EntityId Left, world::EntityId Right) {
        const auto* LeftZ = World.TryGet<ZIndexComponent>(Left);
        const auto* RightZ = World.TryGet<ZIndexComponent>(Right);
        return (LeftZ != nullptr ? LeftZ->Value : 0) < (RightZ != nullptr ? RightZ->Value : 0);
    };
    std::ranges::stable_sort(Tree.Roots, ByZIndex);
    for (auto& [Key, Siblings] : Tree.Children) {
        std::ranges::stable_sort(Siblings, ByZIndex);
    }
    return Tree;
}

// The display pixels a Node's clip area covers, rounded out to whole pixels; nullopt when nothing of Box shows in it.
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

void DrawPanelImage(
    StackWorld& World,
    const UiPanelStyle& Style,
    const NodeRuntimeComponent& Placed,
    const core::UiScissor& Scissor,
    core::UiDrawList& Out
) {
    const UiImageInfo* Image = World.GetResource<UiImageService>().Find(Style.Image);
    if (Image == nullptr) {
        return;
    }
    Out.AddNineSlice(
        core::UiNineSliceDrawOptions{
            .Min = Placed.PositionPixels,
            .Size = Placed.SizePixels,
            .SliceImagePixels = Style.SlicePixels,
            .ImageSizePixels = Image->SizePixels,
            .Scale = World.GetResource<UiScale>().Factor,
            .ColorRgba8 = PackColor(Style.ImageColor),
            .BindlessTextureIndex = Image->BindlessTextureIndex,
            .Scissor = Scissor,
        }
    );
}

void DrawNode(
    StackWorld& World,
    world::EntityId Entity,
    const NodeRuntimeComponent& Placed,
    const core::UiScissor& Scissor,
    core::UiDrawList& Out
) {
    const UiStyles& Styles = World.GetResource<UiStyles>();
    const auto* Panel = World.TryGet<PanelComponent>(Entity);
    // A missing style draws nothing: screen files cannot name one.
    const UiPanelStyle* PanelStyle = Panel != nullptr ? Styles.FindPanel(Panel->Style) : nullptr;
    const std::optional<core::Vec4> Background = PanelStyle != nullptr ? PanelStyle->BackgroundColor : std::nullopt;
    const std::optional<core::Vec4> BorderColor = PanelStyle != nullptr ? PanelStyle->BorderColor : std::nullopt;
    // One border width for the whole box: the shader draws an even border, so the widest side sets it.
    const f32 BorderWidth = BorderColor.has_value()
        ? std::max({Placed.BorderPixels.x, Placed.BorderPixels.y, Placed.BorderPixels.z, Placed.BorderPixels.w})
        : 0.0f;
    if (Background.has_value() || BorderWidth > 0.0f) {
        Out.AddRect(
            core::UiRectDrawOptions{
                .Rect =
                    {.Min = Placed.PositionPixels,
                     .Size = Placed.SizePixels,
                     .CornerRadii = Placed.BorderRadiusPixels,
                     .BorderWidth = BorderWidth,
                     .BorderColorRgba8 = BorderColor.has_value() ? PackColor(*BorderColor) : 0u},
                .FillColorRgba8 = Background.has_value() ? PackColor(*Background) : 0u,
                .Scissor = Scissor,
            }
        );
    }
    if (PanelStyle != nullptr && !PanelStyle->Image.empty()) {
        DrawPanelImage(World, *PanelStyle, Placed, Scissor, Out);
    }
    if (const auto* Image = World.TryGet<ImageNodeComponent>(Entity); Image != nullptr && !Image->Image.empty()) {
        if (const UiImageInfo* Found = World.GetResource<UiImageService>().Find(Image->Image); Found != nullptr) {
            Out.AddRect(
                core::UiRectDrawOptions{
                    .Rect =
                        {.Min = Placed.PositionPixels,
                         .Size = Placed.SizePixels,
                         .CornerRadii = Placed.BorderRadiusPixels},
                    .BindlessTextureIndex = Found->BindlessTextureIndex,
                    .Scissor = Scissor,
                }
            );
        }
    }
    const auto* Text = World.TryGet<TextRuntimeComponent>(Entity);
    const auto* Source = World.TryGet<TextComponent>(Entity);
    const UiTextStyle* TextStyle = Source != nullptr ? Styles.FindText(Source->Style) : nullptr;
    if (Text != nullptr && !Text->Glyphs.empty() && TextStyle != nullptr) {
        Out.AddSdfText(
            core::UiSdfTextDrawOptions{
                .Quads = Text->Glyphs,
                .Offset = Placed.PositionPixels +
                    core::Vec2{
                        Placed.BorderPixels.x + Placed.PaddingPixels.x,
                        Placed.BorderPixels.y + Placed.PaddingPixels.y,
                    },
                .ColorRgba8 = PackColor(TextStyle->Color),
                .BindlessTextureIndex = World.GetResource<UiTextService>().GetAtlasTexture(),
                .Scissor = Scissor,
            }
        );
    }
}

void StackSystem(StackWorld& World) {
    PLANA_PROFILE_SCOPE("ui.stack");
    const UiViewport& Display = World.GetResource<UiViewport>();
    core::UiDrawList& Out = World.GetResource<UiDrawOutput>().DrawList;
    Out.Clear();
    Out.DisplayWidth = Display.WidthPixels;
    Out.DisplayHeight = Display.HeightPixels;

    const StackTree Tree = CollectStackTree(World);
    // Depth first, parents under their children, siblings in ZIndex order.
    std::vector<world::EntityId> Pending(Tree.Roots.rbegin(), Tree.Roots.rend());
    u32 NextIndex = 0;
    while (!Pending.empty()) {
        const world::EntityId Entity = Pending.back();
        Pending.pop_back();
        auto* Placed = World.TryGet<NodeRuntimeComponent>(Entity);
        // A hidden node still walks its children: one marked Visible draws.
        if (Placed != nullptr && Placed->Shown) {
            Placed->StackIndex = NextIndex++;
            // Outside its clip area (scrolled away, or past a clipping parent) a node draws nothing.
            if (const std::optional<core::UiScissor> Scissor = ClipScissor(*Placed)) {
                DrawNode(World, Entity, *Placed, *Scissor, Out);
            }
        }
        if (const auto Found = Tree.Children.find(Entity.Pack64()); Found != Tree.Children.end()) {
            Pending.insert(Pending.end(), Found->second.rbegin(), Found->second.rend());
        }
    }
}

}  // namespace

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
