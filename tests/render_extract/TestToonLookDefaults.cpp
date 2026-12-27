// From tests/core, where it stood beside the tests of core.

#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/anim/ClipChannels.h"
#include "plana/core/AsciiText.h"
#include "plana/core/ClosestName.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/SrgbTransfer.h"
#include "plana/core/UnknownName.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/RenderScene.h"
#include "plana/render_extract/RenderLookTuning.h"

using namespace plana;
using Catch::Approx;

TEST_CASE("Toon look component and render settings share one set of shading defaults", "[core][render][toon]") {
    const render_extract::ToonComponent Look{};
    const render::RenderToonSettings Settings = Look.ToRenderSettings();
    CHECK(Settings.Shading.Light.AmbientScale == Approx(Look.Light.AmbientScale));
    CHECK(Settings.Shading.Eyes.ParallaxDepthUv == Approx(Look.Eyes.ParallaxDepthUv));

    const render::RenderToonSettings Fallback{};
    CHECK(Fallback.RampRows[0].FirstShadeSoftnessRatio == Approx(Look.Other.FirstShadeSoftnessRatio));
    CHECK(Fallback.RampRows[0].SecondShadeTint == Look.Other.SecondShadeTint);

    const core::TypeDescriptor& Descriptor = render_extract::ToonComponent::DescribeType();
    render_extract::ToonComponent Edited{};
    REQUIRE(Descriptor.PatchFromJson(
        &Edited,
        core::Json{{"Light.AmbientScale", 0.5}, {"Skin.FirstShadeAmountRatio", 0.4}},
        core::FieldFilter::All
    ));
    CHECK(Edited.Light.AmbientScale == Approx(0.5f));
    CHECK(Edited.Skin.FirstShadeAmountRatio == Approx(0.4f));
    const core::Json Saved = Descriptor.ToJson(&Edited, core::FieldFilter::Saved);
    CHECK(test::ValueOf(Saved["Light.AmbientScale"].AsF32()) == Approx(0.5f));
    CHECK(test::ValueOf(Saved["Skin.FirstShadeAmountRatio"].AsF32()) == Approx(0.4f));
    CHECK(Saved.Contains("Hair.SecondShadeTint"));
    CHECK_FALSE(Saved.Contains("Shading"));
    CHECK_FALSE(Saved.Contains("Skin"));
}
