// ui.stack: the draw order of every shown Node and the frame's draw list (UiDrawOutput).

#include <algorithm>
#include <cmath>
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
        BackgroundColorComponent,
        BorderColorComponent,
        ZIndexComponent,
        TextComponent,
        TextRuntimeComponent,
        TextColorComponent,
        UiViewport,
        UiTextService>,
    world::Writes<NodeRuntimeComponent, UiDrawOutput>>;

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

void DrawNode(StackWorld& World, world::EntityId Entity, const NodeRuntimeComponent& Placed, core::UiDrawList& Out) {
    const auto* Background = World.TryGet<BackgroundColorComponent>(Entity);
    const auto* BorderColor = World.TryGet<BorderColorComponent>(Entity);
    // One border width for the whole box: the shader draws an even border, so the widest side sets it.
    const f32 BorderWidth = BorderColor != nullptr
        ? std::max({Placed.BorderPixels.x, Placed.BorderPixels.y, Placed.BorderPixels.z, Placed.BorderPixels.w})
        : 0.0f;
    if (Background != nullptr || BorderWidth > 0.0f) {
        Out.AddRect(
            core::UiRectDrawOptions{
                .Rect =
                    {.Min = Placed.PositionPixels,
                     .Size = Placed.SizePixels,
                     .CornerRadii = Placed.BorderRadiusPixels,
                     .BorderWidth = BorderWidth,
                     .BorderColorRgba8 = BorderColor != nullptr ? PackColor(BorderColor->Color) : 0u},
                .FillColorRgba8 = Background != nullptr ? PackColor(Background->Color) : 0u,
            }
        );
    }
    if (const auto* Text = World.TryGet<TextRuntimeComponent>(Entity); Text != nullptr && !Text->Glyphs.empty()) {
        const auto* Color = World.TryGet<TextColorComponent>(Entity);
        Out.AddSdfText(
            core::UiSdfTextDrawOptions{
                .Quads = Text->Glyphs,
                .Offset = Placed.PositionPixels +
                    core::Vec2{
                        Placed.BorderPixels.x + Placed.PaddingPixels.x,
                        Placed.BorderPixels.y + Placed.PaddingPixels.y,
                    },
                .ColorRgba8 = PackColor(Color != nullptr ? Color->Color : TextColorComponent{}.Color),
                .BindlessTextureIndex = World.GetResource<UiTextService>().GetAtlasTexture(),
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
            DrawNode(World, Entity, *Placed, Out);
        }
        if (const auto Found = Tree.Children.find(Entity.Pack64()); Found != Tree.Children.end()) {
            Pending.insert(Pending.end(), Found->second.rbegin(), Found->second.rend());
        }
    }
}

}  // namespace

bool AddStackSystems(UiScheduler& Systems, std::string& OutError) {
    return Systems.AddSystem(
        world::MakeSystem<UiStage>({.Name = "ui.stack", .Stage = UiStage::Stack}, &StackSystem, UiWrite),
        OutError
    );
}

}  // namespace plana::ui
