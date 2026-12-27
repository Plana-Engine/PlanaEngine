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

TEST_CASE("Clip key search: clamped ends, step channels, and cuts read the later key", "[core][anim][clip]") {
    const std::array<f32, 4> Times{0.0f, 1.0f, 1.0f, 3.0f};
    using Interp = asset::AnimationInterpolation;

    const anim::ClipKeySegment Before = anim::FindClipKeySegment(Times, -1.0f, Interp::Linear);
    CHECK((Before.Frame0 == 0u && Before.Frame1 == 0u && Before.Alpha == 0.0f));
    const anim::ClipKeySegment After = anim::FindClipKeySegment(Times, 5.0f, Interp::Linear);
    CHECK((After.Frame0 == 3u && After.Frame1 == 3u));
    const anim::ClipKeySegment Mid = anim::FindClipKeySegment(Times, 0.25f, Interp::Linear);
    CHECK((Mid.Frame0 == 0u && Mid.Frame1 == 1u));
    CHECK(Mid.Alpha == Approx(0.25f));
    CHECK(anim::FindClipKeySegment(Times, 0.25f, Interp::Step).Alpha == 0.0f);
    const anim::ClipKeySegment Cut = anim::FindClipKeySegment(Times, 1.0f, Interp::Linear);
    CHECK((Cut.Frame0 == 2u && Cut.Frame1 == 3u && Cut.Alpha == 0.0f));
    const std::array<f32, 1> Single{2.0f};
    CHECK(anim::FindClipKeySegment(Single, 9.0f, Interp::Linear).Frame1 == 0u);

    asset::AnimationAssetData Clip{};
    Clip.DurationSec = 2.0f;
    CHECK(anim::ResolveClipTime(Clip, 5.0f, true) == Approx(1.0f));
    CHECK(anim::ResolveClipTime(Clip, -0.5f, true) == Approx(1.5f));
    CHECK(anim::ResolveClipTime(Clip, 5.0f, false) == Approx(2.0f));
    Clip.DurationSec = 0.0f;
    CHECK(anim::ResolveClipTime(Clip, 5.0f, true) == 0.0f);
}
