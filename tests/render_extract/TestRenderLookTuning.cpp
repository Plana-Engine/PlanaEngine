#include <catch2/catch_test_macros.hpp>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/render/RenderSettings.h"
#include "plana/render_extract/RenderLookTuning.h"

using namespace plana;

namespace {

// A valid value of Field that differs from Value.
[[nodiscard]] core::Json MakeOtherValue(const core::FieldDescriptor& Field, const core::Json& Value) {
    if (Field.Kind == core::FieldKind::Bool) {
        return Value != true;
    }
    if (Field.Kind == core::FieldKind::Enum) {
        for (const core::EnumEntry& Option : Field.EnumOptions) {
            if (Value != Option.Name) {
                return Option.Name;
            }
        }
    }
    const auto MakeOtherNumber = [&Field](const core::Json& Number) -> core::Json {
        const f64 Lowest = Field.Minimum.value_or(-7.0);
        const f64 Other = Number.AsF64() == Lowest ? Field.Maximum.value_or(7.0) : Lowest;
        const bool IsWhole = Field.Kind == core::FieldKind::Int32 || Field.Kind == core::FieldKind::UInt32;
        return IsWhole ? core::Json(static_cast<i64>(Other)) : core::Json(Other);
    };
    if (!Value.IsArray()) {
        return MakeOtherNumber(Value);
    }
    core::Json Changed = core::Json::MakeArray();
    for (usize Index = 0; Index < Value.Size(); ++Index) {
        Changed.PushBack(MakeOtherNumber(Value[Index]));
    }
    return Changed;
}

template <typename ParamsType>
[[nodiscard]] render::RenderPostProcessSettings Apply(const ParamsType& Params) {
    render::RenderPostProcessSettings Settings{};
    Params.ApplyTo(Settings);
    return Settings;
}

template <typename ParamsType>
void CheckReachesRenderSettings(const core::FieldDescriptor& Field) {
    INFO("Field: " << Field.CppName);
    ParamsType Params{};
    const render::RenderPostProcessSettings Before = Apply(Params);
    REQUIRE(Field.WriteJson(&Params, MakeOtherValue(Field, Field.ReadJson(&Params, core::FieldFilter::All))));
    CHECK_FALSE(Apply(Params) == Before);
}

}  // namespace

TEST_CASE("Every look field reaches the render settings", "[render_extract][tuning]") {
    for (const core::FieldDescriptor& Field : render_extract::PostProcessComponent::DescribeType().Fields) {
        // RenderLookLutCache reads the file this one names.
        if (Field.CppName != "LutPath") {
            CheckReachesRenderSettings<render_extract::PostProcessComponent>(Field);
        }
    }
    for (const core::FieldDescriptor& Field : render_extract::RenderTuningParams::DescribeType().Fields) {
        // The other fields set the scene's lights, decals and meshes, not the post process settings.
        if (Field.CppName.contains('.')) {
            CheckReachesRenderSettings<render_extract::RenderTuningParams>(Field);
        }
    }
}
