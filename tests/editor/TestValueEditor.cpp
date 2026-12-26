// The Editor's color picker, curve graph and gradient strip: the color math, and the panel in a real Editor.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#if defined(PLANA_BUILD_EDITOR)
#include <optional>
#include <string>
#include <utility>

#include "ColorModel.h"
#include "FieldRows.h"
#include "TestValueOf.h"
#include "ValueEditor.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/ui/UiWorld.h"

using namespace plana;

namespace {

[[nodiscard]] bool IsNear(const core::Vec4& Left, const core::Vec4& Right) {
    const core::Vec4 Off = glm::abs(Left - Right);
    return Off.x < 0.0005f && Off.y < 0.0005f && Off.z < 0.0005f && Off.w < 0.0005f;
}

[[nodiscard]] ui::UiRequestedAction Type(core::StringId Action, std::string Text) {
    return {.Action = Action, .Value = {.TextEdit = core::UiTextEdit::Submitted}, .Text = std::move(Text)};
}

struct OpenCurve {
    core::FieldDescriptor Field{.JsonKey = "scale", .CppName = "scale", .Kind = core::FieldKind::Float32};
    editor::ValueEditor Editor;

    OpenCurve() {
        Editor.Toggle(
            {.OwnerKind = editor::FieldOwnerKind::Particle,
             .Field = &Field,
             .Particle = editor::ParticleValuePlace{.Shape = editor::ParticleValueShape::Keys}}
        );
        Editor.SetValue(core::Json::MakeArray({{0.0, 0.5}, {0.4, 1.0}, {1.0, 0.2}}));
    }
};

}  // namespace

TEST_CASE("A linear color picked as hue, saturation and value is the same color again", "[editor][color]") {
    for (const core::Vec4 Color :
         {core::Vec4{0.2f, 0.6f, 0.05f, 0.5f},
          core::Vec4{0.0f, 0.01f, 0.9f, 1.0f},
          core::Vec4{4.0f, 1.0f, 0.0f, 1.0f},
          core::Vec4{0.3f, 0.3f, 0.3f, 1.0f},
          core::Vec4{0.0f, 0.0f, 0.0f, 0.0f}}) {
        CHECK(IsNear(editor::PickLinear(Color, {}).ToLinear(), Color));
    }
    const editor::PickedColor Fire = editor::PickLinear({4.0f, 1.0f, 0.0f, 1.0f}, {});
    CHECK(Fire.Brightness == Catch::Approx(4.0f));
    CHECK(Fire.Value == Catch::Approx(1.0f));
}

TEST_CASE("A grey keeps the hue and a black the saturation picked before", "[editor][color]") {
    const editor::PickedColor Blue{.Hue = 0.6f, .Saturation = 0.8f, .Value = 0.5f};
    const editor::PickedColor Grey = editor::PickLinear({0.5f, 0.5f, 0.5f, 1.0f}, Blue);
    CHECK(Grey.Hue == Blue.Hue);
    CHECK(Grey.Saturation == 0.0f);
    const editor::PickedColor Black = editor::PickLinear({0.0f, 0.0f, 0.0f, 1.0f}, Blue);
    CHECK(Black.Saturation == Blue.Saturation);
    CHECK(Black.Value == 0.0f);
}

TEST_CASE("A color reads the hex text it shows", "[editor][color]") {
    const editor::PickedColor Bright{.Brightness = 3.0f};
    const editor::PickedColor Orange = test::ValueOf(editor::ReadHexText("#ff8000", Bright));
    CHECK(editor::ToHexText(Orange, false) == "#ff8000");
    CHECK(Orange.Brightness == 3.0f);
    CHECK(Orange.Alpha == 1.0f);
    CHECK(editor::ToHexText(test::ValueOf(editor::ReadHexText("10203040", Bright)), true) == "#10203040");
    CHECK_FALSE(editor::ReadHexText("#ff80", Bright).has_value());
    CHECK_FALSE(editor::ReadHexText("orange", Bright).has_value());
}

TEST_CASE("The value editor's fields change one key and keep the keys in order", "[editor][value_editor]") {
    OpenCurve Test;
    CHECK(
        test::ValueOf(Test.Editor.ReadEdit(Type("editor.value_number"_id, "0.7"))) ==
        core::Json::MakeArray({{0.0, 0.7}, {0.4, 1.0}, {1.0, 0.2}})
    );
    CHECK(
        test::ValueOf(Test.Editor.ReadEdit(Type("editor.value_life"_id, "0.9"))) ==
        core::Json::MakeArray({{0.399, 0.5}, {0.4, 1.0}, {1.0, 0.2}})
    );
    CHECK_FALSE(Test.Editor.ReadEdit(Type("editor.value_life"_id, "late")).has_value());
    CHECK(
        test::ValueOf(Test.Editor.ReadEdit({.Action = "editor.value_remove_key"_id})) ==
        core::Json::MakeArray({{0.4, 1.0}, {1.0, 0.2}})
    );
}

TEST_CASE("The value editor closes on its own row and on its button", "[editor][value_editor]") {
    OpenCurve Test;
    const editor::FieldRowSource Row = test::ValueOf(Test.Editor.TryGetRow());
    Test.Editor.Toggle(Row);
    CHECK_FALSE(Test.Editor.TryGetRow().has_value());
    Test.Editor.Toggle(Row);
    CHECK(Test.Editor.TryGetRow().has_value());
    CHECK_FALSE(Test.Editor.ReadEdit({.Action = "editor.value_close"_id}).has_value());
    CHECK_FALSE(Test.Editor.TryGetRow().has_value());
}

TEST_CASE("A color's fields and its button write linear colors", "[editor][value_editor]") {
    const core::FieldDescriptor Field{
        .JsonKey = "color",
        .CppName = "Color",
        .Kind = core::FieldKind::Vector3,
        .Flags = core::FieldFlags::LinearColor,
    };
    const core::Json Before = core::Json::MakeArray({0.5, 0.25, 0.1});
    editor::ValueEditor Editor;
    Editor.Toggle({.OwnerKind = editor::FieldOwnerKind::Component, .Field = &Field});
    Editor.SetValue(Before);
    const core::Json Red = test::ValueOf(Editor.ReadEdit(Type("editor.value_hex"_id, "#ff0000")));
    CHECK(Red == core::Json::MakeArray({1.0, 0.0, 0.0}));
    Editor.SetValue(Red);
    CHECK_FALSE(Editor.ReadEdit(Type("editor.value_hex"_id, "#ff0000")).has_value());
    CHECK(
        test::ValueOf(Editor.ReadEdit(Type("editor.value_brightness"_id, "2.5"))) ==
        core::Json::MakeArray({2.5, 0.0, 0.0})
    );
    CHECK(test::ValueOf(Editor.ReadEdit({.Action = "editor.value_restore"_id})) == Before);
}
#endif
