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
    CHECK(Settings.Shading.AmbientScale == Approx(Look.Shading.AmbientScale));
    CHECK(Settings.Shading.EyeParallaxDepthUv == Approx(Look.Shading.EyeParallaxDepthUv));

    const render::RenderToonSettings Fallback{};
    CHECK(Fallback.RampRows[0].ShadowSoftnessRatio == Approx(Look.RampDefault.ShadowSoftnessRatio));
    CHECK(Fallback.RampRows[0].DeepShadowTint == Look.RampDefault.DeepShadowTint);

    const core::TypeDescriptor& Descriptor = render_extract::ToonComponent::DescribeType();
    render_extract::ToonComponent Edited{};
    REQUIRE(Descriptor.PatchFromJson(
        &Edited,
        core::Json{{"Shading.AmbientScale", 0.5}, {"RampSkin.ShadowThresholdRatio", 0.4}},
        core::FieldFilter::All
    ));
    CHECK(Edited.Shading.AmbientScale == Approx(0.5f));
    CHECK(Edited.RampSkin.ShadowThresholdRatio == Approx(0.4f));
    const core::Json Saved = Descriptor.ToJson(&Edited, core::FieldFilter::Saved);
    CHECK(test::ValueOf(Saved["Shading.AmbientScale"].AsF32()) == Approx(0.5f));
    CHECK(test::ValueOf(Saved["RampSkin.ShadowThresholdRatio"].AsF32()) == Approx(0.4f));
    CHECK(Saved.Contains("RampHair.DeepShadowTint"));
    CHECK_FALSE(Saved.Contains("Shading"));
    CHECK_FALSE(Saved.Contains("RampSkin"));
}
