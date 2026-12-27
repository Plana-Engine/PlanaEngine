#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "plana/core/UiDrawList.h"

using namespace plana;

TEST_CASE("UiDrawList::AddRect appends one Rect quad clipped to the display by default", "[core][ui]") {
    core::UiDrawList List{};
    List.DisplayWidth = 320;
    List.DisplayHeight = 240;
    List.AddRect(
        core::UiRectDrawOptions{
            .Rect = {.Min = core::Vec2{10.0f, 20.0f}, .Size = core::Vec2{30.0f, 40.0f}, .BorderWidth = 2.0f},
            .FillColorRgba8 = 0xFF112233u,
        }
    );
    List.AddRect(
        core::UiRectDrawOptions{
            .Rect = {.Min = core::Vec2{0.0f, 0.0f}, .Size = core::Vec2{4.0f, 8.0f}},
            .BindlessTextureIndex = 7u,
            .UvMin = core::Vec2{0.25f, 0.5f},
            .UvMax = core::Vec2{0.75f, 1.0f},
            .Scissor = core::UiScissor{.X = 1, .Y = 2, .Width = 3u, .Height = 4u},
        }
    );

    REQUIRE_FALSE(List.IsEmpty());
    REQUIRE(List.Vertices.size() == 8u);
    REQUIRE(List.Indices.size() == 12u);
    REQUIRE(List.Commands.size() == 2u);

    CHECK(List.Vertices[0].Position == core::Vec2{10.0f, 20.0f});
    CHECK(List.Vertices[1].Position == core::Vec2{40.0f, 20.0f});
    CHECK(List.Vertices[2].Position == core::Vec2{40.0f, 60.0f});
    CHECK(List.Vertices[3].Position == core::Vec2{10.0f, 60.0f});
    CHECK(List.Vertices[1].Uv == core::Vec2{1.0f, 0.0f});
    CHECK(List.Vertices[3].Uv == core::Vec2{0.0f, 1.0f});
    CHECK(List.Vertices[2].ColorRgba8 == 0xFF112233u);

    const core::UiDrawCommand& First = List.Commands[0];
    CHECK(First.Kind == core::UiShapeKind::Rect);
    CHECK(First.FirstIndex == 0u);
    CHECK(First.IndexCount == 6u);
    CHECK(First.VertexOffset == 0);
    CHECK(First.BindlessTextureIndex == core::UiNoTexture);
    CHECK(First.Rect.BorderWidth == 2.0f);
    CHECK(First.Scissor.X == 0);
    CHECK(First.Scissor.Y == 0);
    CHECK(First.Scissor.Width == 320u);
    CHECK(First.Scissor.Height == 240u);

    const core::UiDrawCommand& Second = List.Commands[1];
    CHECK(Second.FirstIndex == 6u);
    CHECK(Second.VertexOffset == 4);
    CHECK(Second.BindlessTextureIndex == 7u);
    CHECK(List.Vertices[4].Uv == core::Vec2{0.25f, 0.5f});
    CHECK(List.Vertices[6].Uv == core::Vec2{0.75f, 1.0f});
    CHECK(List.Vertices[7].Position == core::Vec2{0.0f, 8.0f});
    CHECK(Second.Scissor.X == 1);
    CHECK(Second.Scissor.Y == 2);
    CHECK(Second.Scissor.Width == 3u);
    CHECK(Second.Scissor.Height == 4u);
    CHECK(List.Indices[6] == 0u);
    CHECK(List.Indices[11] == 3u);

    List.Clear();
    CHECK(List.IsEmpty());
}

TEST_CASE("UiDrawList::AddNineSlice keeps the corners at their size and stretches the rest", "[core][ui]") {
    core::UiDrawList List{};
    List.DisplayWidth = 320;
    List.DisplayHeight = 240;
    List.AddNineSlice(
        core::UiNineSliceDrawOptions{
            .Min = core::Vec2{10.0f, 20.0f},
            .Size = core::Vec2{100.0f, 50.0f},
            .SliceImagePixels = core::Vec4{8.0f, 8.0f, 8.0f, 8.0f},
            .ImageSizePixels = core::Vec2{32.0f, 32.0f},
            .Scale = 2.0f,
            .BindlessTextureIndex = 5u,
        }
    );
    REQUIRE(List.Commands.size() == 1u);
    CHECK(List.Commands[0].Kind == core::UiShapeKind::Triangles);
    CHECK(List.Commands[0].IndexCount == 54u);
    CHECK(List.Commands[0].BindlessTextureIndex == 5u);
    CHECK(List.Commands[0].Scissor.Width == 320u);
    REQUIRE(List.Vertices.size() == 16u);
    CHECK(List.Vertices[5].Position == core::Vec2{26.0f, 36.0f});
    CHECK(List.Vertices[5].Uv == core::Vec2{0.25f, 0.25f});
    CHECK(List.Vertices[10].Position == core::Vec2{94.0f, 54.0f});
    CHECK(List.Vertices[10].Uv == core::Vec2{0.75f, 0.75f});
    CHECK(List.Vertices[15].Position == core::Vec2{110.0f, 70.0f});
}

TEST_CASE("UiDrawList::AddNineSlice shrinks corners that do not fit", "[core][ui]") {
    core::UiDrawList List{};
    List.AddNineSlice(
        core::UiNineSliceDrawOptions{
            .Size = core::Vec2{30.0f, 100.0f},
            .SliceImagePixels = core::Vec4{20.0f, 10.0f, 20.0f, 10.0f},
            .ImageSizePixels = core::Vec2{64.0f, 64.0f},
        }
    );
    REQUIRE(List.Vertices.size() == 16u);
    CHECK(List.Vertices[1].Position.x == 15.0f);
    CHECK(List.Vertices[2].Position.x == 15.0f);
    CHECK(List.Vertices[0].Position.y == 0.0f);
    CHECK(List.Vertices[4].Position.y == 10.0f);
    CHECK(List.Vertices[8].Position.y == 90.0f);

    List.AddNineSlice(core::UiNineSliceDrawOptions{.Size = core::Vec2{0.0f, 10.0f}});
    List.AddNineSlice(core::UiNineSliceDrawOptions{.Size = core::Vec2{10.0f, 10.0f}, .ImageSizePixels = {}});
    CHECK(List.Commands.size() == 1u);
}

TEST_CASE("UiDrawTransform scales and turns about From and lands it on To", "[core][ui]") {
    const core::UiDrawTransform Identity{};
    CHECK(Identity.Apply(core::Vec2{3.0f, 4.0f}) == core::Vec2{3.0f, 4.0f});

    const core::UiDrawTransform Turn{
        .Pivot = core::Vec2{10.0f, 10.0f},
        .PivotPosition = core::Vec2{100.0f, 50.0f},
        .Scale = core::Vec2{2.0f, 2.0f},
        .Rotation = core::ToRadians(core::Degrees{90.0f}),
    };
    CHECK(Turn.Apply(core::Vec2{10.0f, 10.0f}) == core::Vec2{100.0f, 50.0f});
    const core::Vec2 Right = Turn.Apply(core::Vec2{11.0f, 10.0f});
    CHECK(std::abs(Right.x - 100.0f) < 1e-4f);
    CHECK(std::abs(Right.y - 52.0f) < 1e-4f);
}

TEST_CASE("UiDrawList::AddRect turns its corners by the rectangle's rotation", "[core][ui]") {
    core::UiDrawList List{};
    List.DisplayWidth = 320;
    List.DisplayHeight = 240;
    List.AddRect(
        core::UiRectDrawOptions{
            .Rect = {
                .Min = core::Vec2{10.0f, 20.0f},
                .Size = core::Vec2{40.0f, 20.0f},
                .Rotation = core::ToRadians(core::Degrees{90.0f})
            },
        }
    );
    REQUIRE(List.Vertices.size() == 4u);
    CHECK(std::abs(List.Vertices[0].Position.x - 40.0f) < 1e-4f);
    CHECK(std::abs(List.Vertices[0].Position.y - 10.0f) < 1e-4f);
    CHECK(List.Commands[0].Rect.Min == core::Vec2{10.0f, 20.0f});
    CHECK(List.Commands[0].Rect.Rotation.Value == core::ToRadians(core::Degrees{90.0f}).Value);
}

TEST_CASE(
    "UiDrawList::Append puts the other list's commands after its own, pointing at their copied vertices",
    "[core][ui]"
) {
    core::UiDrawList Below{};
    Below.AddRect(core::UiRectDrawOptions{.Rect = {.Size = core::Vec2{4.0f, 4.0f}}, .FillColorRgba8 = 0xFF0000FFu});
    core::UiDrawList Above{};
    Above.AddRect(core::UiRectDrawOptions{.Rect = {.Size = core::Vec2{2.0f, 2.0f}}, .FillColorRgba8 = 0xFF00FF00u});
    const core::UiDrawCommand Own = Below.Commands.front();
    const core::UiDrawCommand Other = Above.Commands.front();

    Below.Append(Above);

    REQUIRE(Below.Commands.size() == 2u);
    REQUIRE(Below.Vertices.size() == 8u);
    REQUIRE(Below.Indices.size() == 12u);
    CHECK(Below.Commands[0].FirstIndex == Own.FirstIndex);
    CHECK(Below.Commands[1].FirstIndex == Other.FirstIndex + 6u);
    CHECK(Below.Commands[1].VertexOffset == Other.VertexOffset + 4);
    CHECK(Below.Commands[1].IndexCount == Other.IndexCount);
    CHECK(Below.Vertices[4].ColorRgba8 == 0xFF00FF00u);
}
