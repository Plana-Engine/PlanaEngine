#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "TestConsoleSilence.h"
#include "plana/core/Json.h"
#include "plana/render/RenderScene.h"
#include "plana/render_extract/PostProcessVolume.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;
using Catch::Approx;
using render_extract::PostProcessComponent;
using render_extract::PostProcessVolumeComponent;

namespace {

// A look with every effect on, so an override has something to change.
[[nodiscard]] PostProcessComponent MakeFullLook() {
    PostProcessComponent Look{};
    Look.MotionBlur.Enabled = true;
    Look.Bloom.Enabled = true;
    Look.ColorGrading.Enabled = true;
    Look.Ao.Enabled = true;
    return Look;
}

[[nodiscard]] core::Json ToJson(const PostProcessComponent& Look) {
    return PostProcessComponent::DescribeType().ToJson(&Look, core::FieldFilter::All);
}

// A value in Field's limits that differs from its default.
[[nodiscard]] core::Json MakeOtherValue(const core::FieldDescriptor& Field, const core::Json& Default) {
    if (Default.IsArray()) {
        return core::Json::MakeArray({0.25, 0.5, 0.75});
    }
    const f64 Old = Default.AsF64().value_or(0.0);
    const f64 Low = Field.Minimum.value_or(Old - 1.0);
    const f64 High = Field.Maximum.value_or(Old + 1.0);
    return Old - Low > High - Old ? core::Json((Old + Low) * 0.5) : core::Json((Old + High) * 0.5);
}

struct VolumeTestWorld {
    plana::test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    world::EntityId Camera{};

    VolumeTestWorld() {
        runtime::RuntimeConfig Config{};
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Disabled;
        REQUIRE(Engine.Initialize(Config));
        world::World& World = Engine.GetWorld();
        Camera = World.Spawn("Camera");
        World.AddOrReplace<world::TransformComponent>(Camera);
        World.AddOrReplace<world::CameraComponent>(Camera);
        World.AddOrReplace<PostProcessComponent>(Camera).ColorGrading.Enabled = true;
    }
    ~VolumeTestWorld() {
        Engine.Shutdown();
    }
    VolumeTestWorld(const VolumeTestWorld&) = delete;
    VolumeTestWorld& operator=(const VolumeTestWorld&) = delete;

    world::EntityId SpawnVolume(f32 Saturation, i32 Priority) {
        world::World& World = Engine.GetWorld();
        const world::EntityId Entity = World.Spawn("Volume");
        World.AddOrReplace<world::TransformComponent>(Entity);
        auto& Volume = World.AddOrReplace<PostProcessVolumeComponent>(Entity);
        Volume.Priority = Priority;
        Volume.ColorGrading.Saturation = Saturation;
        return Entity;
    }

    [[nodiscard]] f32 DrawnSaturation() {
        return Engine.BuildWorldRenderScene({.WaitForAssets = false}).PostProcess.ColorGrading.Saturation;
    }
};

}  // namespace

TEST_CASE("Post-process volume: the weight falls from the box face to the blend distance", "[render_extract]") {
    PostProcessVolumeComponent Volume{};
    Volume.HalfExtentsM = {2.0f, 1.0f, 4.0f};
    Volume.OuterBlendDistanceM = 2.0f;
    world::GlobalTransformComponent Transform{};
    Transform.Position = {100.0, 0.0, 0.0};
    const auto WeightAt = [&](f64 X, f64 Y, f64 Z) {
        return Volume.WeightAt(Transform, core::WorldPosition64{100.0 + X, Y, Z});
    };

    CHECK(WeightAt(0.0, 0.0, 0.0) == 1.0f);
    CHECK(WeightAt(2.0, 1.0, 4.0) == 1.0f);
    CHECK(WeightAt(3.0, 0.0, 0.0) == Approx(0.5f));
    CHECK(WeightAt(3.0, 2.0, 0.0) == Approx(1.0f - (std::sqrt(2.0f) / 2.0f)));
    CHECK(WeightAt(4.0, 0.0, 0.0) == 0.0f);

    Volume.BlendWeight = 0.5f;
    CHECK(WeightAt(0.0, 0.0, 0.0) == 0.5f);
    CHECK(WeightAt(3.0, 0.0, 0.0) == Approx(0.25f));
    Volume.BlendWeight = 1.0f;

    SECTION("the box turns and grows with the entity") {
        Transform.Rotation = glm::angleAxis(core::ToRadians(core::Degrees{90.0f}).Value, core::Axis::Up);
        CHECK(WeightAt(4.0, 0.0, 0.0) == Approx(1.0f));
        CHECK(WeightAt(0.0, 0.0, 4.0) == Approx(0.0f).margin(1e-5));
        Transform.Scale = {2.0f, 1.0f, 1.0f};
        CHECK(WeightAt(0.0, 0.0, 4.0) == Approx(1.0f));
    }
    SECTION("no blend distance is a hard border") {
        Volume.OuterBlendDistanceM = 0.0f;
        CHECK(WeightAt(2.0, 0.0, 0.0) == 1.0f);
        CHECK(WeightAt(2.01, 0.0, 0.0) == 0.0f);
    }
    SECTION("an infinite extent has no border") {
        Volume.InfiniteExtent = true;
        CHECK(WeightAt(1.0e6, 0.0, 0.0) == 1.0f);
    }
}

TEST_CASE("Post-process volume: each override changes its own PostProcess value and no other", "[render_extract]") {
    const core::Json Before = ToJson(MakeFullLook());
    u32 Overrides = 0;
    for (const core::FieldDescriptor& Field : PostProcessVolumeComponent::DescribeType().Fields) {
        if (!Field.ValueWhenSet.has_value()) {
            continue;
        }
        ++Overrides;
        INFO(Field.CppName);
        CHECK(*Field.ValueWhenSet == Before[Field.JsonKey]);
        PostProcessVolumeComponent Volume{};
        const core::Json Wanted = MakeOtherValue(Field, *Field.ValueWhenSet);
        REQUIRE(Field.WriteJson(&Volume, Wanted));
        PostProcessComponent Look = MakeFullLook();
        Volume.BlendOver(Look, 1.0f);
        const core::Json After = ToJson(Look);
        for (const auto& [Key, Value] : After.Members()) {
            INFO(Key);
            if (Key == Field.JsonKey) {
                CHECK(Value == Field.ReadJson(&Volume, core::FieldFilter::All));
                CHECK(Value != Before[Key]);
            } else {
                CHECK(Value == Before[Key]);
            }
        }
    }
    CHECK(Overrides > 0u);
}

TEST_CASE("Post-process volume: an override outside the PostProcess limits is refused", "[render_extract]") {
    PostProcessVolumeComponent Volume{};
    const core::TypeDescriptor& Type = PostProcessVolumeComponent::DescribeType();
    CHECK_FALSE(Type.PatchFromJson(&Volume, {{"color_grading_saturation", 5.0}}, core::FieldFilter::Saved));
    CHECK(Type.PatchFromJson(&Volume, {{"color_grading_saturation", 0.5}}, core::FieldFilter::Saved));
    CHECK(Volume.ColorGrading.Saturation == 0.5f);
    CHECK(Type.PatchFromJson(&Volume, {{"color_grading_saturation", core::Json()}}, core::FieldFilter::Saved));
    CHECK_FALSE(Volume.ColorGrading.Saturation.has_value());
}

TEST_CASE("Post-process volume: an effect the camera has off fades in from nothing", "[render_extract]") {
    PostProcessComponent Look{};
    Look.Bloom.IntensityScale = 2.0f;
    Look.ColorGrading.Saturation = 0.0f;
    PostProcessVolumeComponent Volume{};

    SECTION("only when the volume sets its strength") {
        Volume.Bloom.ScatterFraction = 0.1f;
        Volume.Ao.RadiusM = 2.0f;
        Volume.BlendOver(Look, 1.0f);
        CHECK_FALSE(Look.Bloom.Enabled);
        CHECK_FALSE(Look.Ao.Enabled);
        CHECK_FALSE(Look.MotionBlur.Enabled);
        CHECK_FALSE(Look.ColorGrading.Enabled);
    }
    SECTION("and not from the values the camera left unused") {
        Volume.Bloom.IntensityScale = 1.0f;
        Volume.ColorGrading.Saturation = 0.5f;
        Volume.Ao.PowerExponent = 2.0f;
        Volume.MotionBlur.ShutterFraction = 0.5f;
        Volume.BlendOver(Look, 0.1f);
        CHECK(Look.Bloom.Enabled);
        CHECK(Look.Bloom.IntensityScale == Approx(0.1f));
        CHECK(Look.ColorGrading.Enabled);
        CHECK(Look.ColorGrading.Saturation == Approx(0.95f));
        CHECK(Look.Ao.Enabled);
        CHECK(Look.Ao.PowerExponent == Approx(0.2f));
        CHECK(Look.MotionBlur.Enabled);
        CHECK(Look.MotionBlur.ShutterFraction == Approx(0.05f));
    }
}

TEST_CASE("Post-process volume: the extraction blends volumes over the camera's values", "[render_extract]") {
    VolumeTestWorld Test;
    world::World& World = Test.Engine.GetWorld();
    CHECK(Test.DrawnSaturation() == 1.0f);

    const world::EntityId High = Test.SpawnVolume(0.2f, 1);
    const world::EntityId Low = Test.SpawnVolume(0.6f, 0);
    CHECK(Test.DrawnSaturation() == Approx(0.2f));
    World.Get<PostProcessVolumeComponent>(High).BlendWeight = 0.5f;
    CHECK(Test.DrawnSaturation() == Approx(0.4f));

    World.AddOrReplace<world::VisibilityComponent>(
        High,
        world::VisibilityComponent{.Value = world::Visibility::Hidden}
    );
    CHECK(Test.DrawnSaturation() == Approx(0.6f));
    World.AddOrReplace<world::TransformComponent>(
        Low,
        world::TransformComponent{.Position = core::WorldPosition64{5.5, 0.0, 0.0}}
    );
    CHECK(Test.DrawnSaturation() == Approx(0.8f));

    CHECK(World.Get<PostProcessComponent>(Test.Camera).ColorGrading.Saturation == 1.0f);
}
