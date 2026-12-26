#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

#include "AnimationWriteKey.h"
#include "GameplayWriteKey.h"
#include "TestAnimationGraphs.h"
#include "TestAnimationTick.h"
#include "TestConsoleSilence.h"
#include "TestRecordedWarnings.h"
#include "TestValueOf.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimationSystems.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/TwoBoneIk.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Assert.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/ScopeExit.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/InputActionMap.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

using plana::operator""_id;

namespace {

[[nodiscard]] plana::platform::InputContextBindings MakeMountContext() {
    using namespace plana;
    platform::InputContextBindings Mount{};
    Mount.Actions["boost"_id] = {{platform::KeyCode::KeyB, platform::KeyCode::GamepadEast}};
    platform::InputAxisBinding ForwardAxis{};
    ForwardAxis.Sources = {platform::InputAxisSource::RightTrigger};
    ForwardAxis.MinValue = 0.0f;
    ForwardAxis.MaxValue = 1.0f;
    Mount.Axes["throttle"_id] = ForwardAxis;
    platform::InputAxisBinding TurnAxis{};
    TurnAxis.Sources = {platform::InputAxisSource::LeftStickX};
    TurnAxis.UseSignedAxisCurve = true;
    TurnAxis.MinValue = -1.0f;
    TurnAxis.MaxValue = 1.0f;
    Mount.Axes["turn"_id] = TurnAxis;
    return Mount;
}

[[nodiscard]] plana::platform::InputFrame MakeMountInputFrame() {
    using namespace plana;
    platform::InputFrame Frame{};
    Frame.Tick = 2;
    Frame.DeltaSec = 1.0f / 60.0f;
    Frame.HasGamepadAnalog = true;
    Frame.RawRightTrigger = 0.85f;
    Frame.RawLeftStick = plana::core::Vec2{-0.75f, 0.0f};
    Frame.SetKeyDown(platform::KeyCode::GamepadEast, true);
    Frame.AddKeyDownChanges({});
    return Frame;
}

}  // namespace

TEST_CASE("Free camera keys fly up and down only in their own context", "[input]") {
    using namespace plana;
    platform::InputBindingsParams Bindings{};
    const auto KeyFrame = [](platform::KeyCode Key) {
        platform::InputFrame Frame{};
        Frame.SetKeyDown(Key, true);
        return Frame;
    };
    CHECK(
        platform::InputActionMap::IsContextActionDown(
            Bindings,
            "FreeCamera"_id,
            "fly_up"_id,
            KeyFrame(platform::KeyCode::KeyE)
        )
    );
    CHECK_FALSE(
        platform::InputActionMap::IsContextActionDown(
            Bindings,
            "FreeCamera"_id,
            "fly_down"_id,
            KeyFrame(platform::KeyCode::KeyE)
        )
    );
    CHECK(
        platform::InputActionMap::IsContextActionDown(
            Bindings,
            "FreeCamera"_id,
            "fly_down"_id,
            KeyFrame(platform::KeyCode::KeyQ)
        )
    );
    CHECK_FALSE(
        platform::InputActionMap::IsContextActionDown(
            Bindings,
            "FreeCamera"_id,
            "fly_up"_id,
            KeyFrame(platform::KeyCode::KeyQ)
        )
    );
    for (const platform::KeyCode Key :
         {platform::KeyCode::Numpad9,
          platform::KeyCode::PageUp,
          platform::KeyCode::Numpad7,
          platform::KeyCode::PageDown}) {
        CHECK_FALSE(
            platform::InputActionMap::IsContextActionDown(Bindings, "FreeCamera"_id, "fly_up"_id, KeyFrame(Key))
        );
        CHECK_FALSE(
            platform::InputActionMap::IsContextActionDown(Bindings, "FreeCamera"_id, "fly_down"_id, KeyFrame(Key))
        );
    }
    CHECK_FALSE(
        platform::InputActionMap::IsContextActionDown(
            Bindings,
            "FreeCamera"_id,
            "fly_up"_id,
            KeyFrame(platform::KeyCode::Space)
        )
    );
    CHECK_FALSE(
        platform::InputActionMap::IsContextActionDown(
            Bindings,
            "MissingContext"_id,
            "fly_up"_id,
            KeyFrame(platform::KeyCode::KeyE)
        )
    );
}

TEST_CASE("Stick deadzone cuts noise and keeps a full push at one", "[input]") {
    using namespace plana;
    const plana::core::Vec2 NoiseStick =
        platform::InputActionMap::ApplyStickDeadzoneAndCurve(plana::core::Vec2{0.05f, -0.06f}, 0.14f, 0.04f, 1.6f);
    CHECK(NoiseStick.x == 0.0f);
    CHECK(NoiseStick.y == 0.0f);

    const plana::core::Vec2 PureForward =
        platform::InputActionMap::ApplyStickDeadzoneAndCurve(plana::core::Vec2{0.02f, 0.90f}, 0.14f, 0.04f, 1.6f);
    CHECK(PureForward.x == 0.0f);
    CHECK(PureForward.y > 0.75f);
    CHECK(PureForward.y <= 1.0f);

    const plana::core::Vec2 HalfPush =
        platform::InputActionMap::ApplyStickDeadzoneAndCurve(plana::core::Vec2{0.55f, 0.0f}, 0.14f, 0.04f, 1.6f);
    const plana::core::Vec2 FullPush =
        platform::InputActionMap::ApplyStickDeadzoneAndCurve(plana::core::Vec2{1.0f, 0.0f}, 0.14f, 0.04f, 1.6f);
    CHECK(HalfPush.x > 0.0f);
    CHECK(HalfPush.x < FullPush.x);
    CHECK(FullPush.x == Catch::Approx(1.0f).margin(1e-4f));
}

TEST_CASE("Bound keys and sticks give actions and a move vector", "[input]") {
    using namespace plana;
    platform::InputBindingsParams Bindings{};
    platform::InputContextBindings& GameContext = Bindings.Contexts["Default"_id];
    CHECK(GameContext.Actions.empty());
    CHECK_FALSE(GameContext.Move.has_value());
    GameContext.Actions["jump"_id] = {{platform::KeyCode::Space}};
    GameContext.Actions["interact"_id] = {{platform::KeyCode::GamepadWest}};
    GameContext.Move = platform::InputMoveBinding{
        .Forward = {{platform::KeyCode::KeyW}},
        .Right = {{platform::KeyCode::KeyD}},
    };
    platform::InputActionMap ActionMap;
    platform::InputFrame Frame1{};
    Frame1.Tick = 1;
    Frame1.DeltaSec = 1.0f / 60.0f;
    Frame1.MoveAxis = plana::core::Vec2{0.0f, 1.0f};
    Frame1.SetKeyDown(platform::KeyCode::Space, true);
    Frame1.SetKeyDown(platform::KeyCode::GamepadWest, true);
    Frame1.AddKeyDownChanges({});

    const platform::ResolvedInputActions FootResolved = ActionMap.Evaluate(Bindings, 1, "Default"_id, Frame1);
    CHECK(FootResolved.ActiveContext == "Default"_id);
    CHECK(FootResolved.MoveVector.y == Catch::Approx(1.0f));
    CHECK(FootResolved.WasActionPressed("jump"_id));
    CHECK(FootResolved.WasActionPressed("interact"_id));

    platform::InputFrame KeyMoveFrame{};
    KeyMoveFrame.SetKeyDown(platform::KeyCode::KeyW, true);
    KeyMoveFrame.SetKeyDown(platform::KeyCode::KeyD, true);
    const platform::ResolvedInputActions KeyMoveResolved = ActionMap.Evaluate(Bindings, 1, "Default"_id, KeyMoveFrame);
    CHECK(KeyMoveResolved.MoveVector.x == Catch::Approx(0.70710678f));
    CHECK(KeyMoveResolved.MoveVector.y == Catch::Approx(0.70710678f));
    CHECK(FootResolved.Axes.empty());  // No custom axis is defined yet.
}

TEST_CASE("A custom context gives its own axes and actions", "[input]") {
    using namespace plana;
    platform::InputBindingsParams Bindings{};
    platform::InputActionMap ActionMap;
    CHECK(ActionMap.Evaluate(Bindings, 1, "Default"_id, platform::InputFrame{}).ActiveContext == "Default"_id);
    Bindings.Contexts["CustomMount"_id] = MakeMountContext();
    REQUIRE(
        Bindings.ListContextNames() ==
        std::vector<core::StringId>{"CustomMount"_id, "Default"_id, "FreeCamera"_id, "Ui"_id}
    );

    const platform::ResolvedInputActions CustomResolved =
        ActionMap.Evaluate(Bindings, 2, "CustomMount"_id, MakeMountInputFrame());
    CHECK(CustomResolved.ActiveContext == "CustomMount"_id);
    CHECK(CustomResolved.GetAxis("throttle"_id) > 0.75f);
    CHECK(CustomResolved.GetAxis("turn"_id) < -0.45f);
    CHECK(CustomResolved.IsActionDown("boost"_id));
    CHECK(CustomResolved.MoveVector.y == 0.0f);
}

TEST_CASE("The UI context blocks game input and gives UI actions", "[input]") {
    using namespace plana;
    platform::InputBindingsParams Bindings{};
    Bindings.Contexts["CustomMount"_id] = MakeMountContext();
    platform::InputActionMap ActionMap;
    platform::InputFrame Frame3 = MakeMountInputFrame();
    Frame3.LookDelta = plana::core::Vec2{4.0f, 2.0f};
    Frame3.SetKeyDown(platform::KeyCode::Enter, true);
    Frame3.AddKeyDownChanges({});
    const platform::ResolvedInputActions UiBlocked = ActionMap.Evaluate(Bindings, 1, "Ui"_id, Frame3);
    CHECK(UiBlocked.ActiveContext == "Ui"_id);
    CHECK(UiBlocked.GetAxis("throttle"_id) == 0.0f);
    CHECK(UiBlocked.GetAxis("turn"_id) == 0.0f);
    CHECK_FALSE(UiBlocked.IsActionDown("boost"_id));
    CHECK(UiBlocked.WasActionPressed("ui_confirm"_id));
    CHECK(UiBlocked.LookDelta.x == 0.0f);
}

TEST_CASE("A bad bindings patch changes nothing, and a valid one adds a context", "[input]") {
    using namespace plana;
    const core::TypeDescriptor& BindingsDescriptor = platform::InputBindingsParams::DescribeType();
    platform::InputBindingsParams Bindings{};
    Bindings.Contexts["CustomMount"_id] = MakeMountContext();
    const core::Json BeforeBadPatch = BindingsDescriptor.ToJson(&Bindings, core::FieldFilter::Saved);
    const plana::core::Json BadPatch = {
        {"contexts", core::Json::MakeObject()},
        {"gamepad", {{"radial_deadzone", 2.0f}}}
    };
    CHECK_FALSE(BindingsDescriptor.PatchFromJson(&Bindings, BadPatch, core::FieldFilter::All));
    CHECK(BindingsDescriptor.ToJson(&Bindings, core::FieldFilter::Saved) == BeforeBadPatch);

    core::Json Contexts = BeforeBadPatch["contexts"];
    Contexts["RpgMenu"] = core::Json{
        {"camera_look", false},
        {"actions", {{"inventory", {"KeyI"}}, {"choice_1", {"Digit1"}}, {"quick_menu", {"Tab", "KeyM"}}}},
        {"axes",
         {{"zoom",
           {{"positive_keys", {"Equals"}}, {"negative_keys", {"Minus"}}, {"min_value", -1.0f}, {"max_value", 1.0f}}}}},
    };
    const plana::core::Json ValidPatch = {
        {"gamepad", {{"radial_deadzone", 0.18f}}},
        {"contexts", std::move(Contexts)},
    };
    REQUIRE(BindingsDescriptor.PatchFromJson(&Bindings, ValidPatch, core::FieldFilter::All));
    CHECK(Bindings.Gamepad.RadialDeadzone == Catch::Approx(0.18f));
    CHECK(Bindings.FindContext("CustomMount"_id) != nullptr);
    REQUIRE(Bindings.FindContext("RpgMenu"_id) != nullptr);
    CHECK_FALSE(Bindings.FindContext("RpgMenu"_id)->Move.has_value());

    platform::InputActionMap ActionMap;
    platform::InputFrame RawKeyFrame{};
    RawKeyFrame.Tick = 3;
    RawKeyFrame.DeltaSec = 1.0f / 60.0f;
    RawKeyFrame.SetKeyDown(platform::KeyCode::KeyI, true);
    RawKeyFrame.SetKeyDown(platform::KeyCode::Digit1, true);
    RawKeyFrame.SetKeyDown(platform::KeyCode::Equals, true);
    RawKeyFrame.AddKeyDownChanges({});
    const platform::ResolvedInputActions RpgResolved = ActionMap.Evaluate(Bindings, 1, "RpgMenu"_id, RawKeyFrame);
    CHECK(RpgResolved.IsActionDown("inventory"_id));
    CHECK(RpgResolved.WasActionPressed("inventory"_id));
    CHECK(RpgResolved.WasActionPressed("choice_1"_id));
    CHECK_FALSE(RpgResolved.IsActionDown("quick_menu"_id));
    CHECK(RpgResolved.GetAxis("zoom"_id) == Catch::Approx(1.0f));

    platform::InputBindingsParams RoundTrip{};
    REQUIRE(BindingsDescriptor.PatchFromJson(
        &RoundTrip,
        BindingsDescriptor.ToJson(&Bindings, core::FieldFilter::Saved),
        core::FieldFilter::All
    ));
    platform::InputActionMap RoundTripMap;
    const platform::ResolvedInputActions RoundTripResolved =
        RoundTripMap.Evaluate(RoundTrip, 1, "RpgMenu"_id, RawKeyFrame);
    CHECK(RoundTripResolved.IsActionDown("inventory"_id));
    CHECK(RoundTripResolved.GetAxis("zoom"_id) == Catch::Approx(1.0f));
}

TEST_CASE("InputActionMap synthetic input by action and axis name", "[input][agent]") {
    using namespace plana;

    platform::InputBindingsParams Bindings{};
    Bindings.Contexts["Default"_id].Actions["jump"_id] = {{platform::KeyCode::Space}};
    platform::InputActionMap ActionMap;
    platform::InputContextBindings VehicleContext{};
    VehicleContext.Actions["handbrake"_id] = {{platform::KeyCode::Space, platform::KeyCode::GamepadEast}};
    platform::InputAxisBinding Throttle{};
    Throttle.PositiveKeys = {{platform::KeyCode::KeyW}};
    Throttle.Sources = {platform::InputAxisSource::RightTrigger};
    Throttle.MinValue = 0.0f;
    Throttle.MaxValue = 1.0f;
    VehicleContext.Axes["throttle"_id] = Throttle;
    platform::InputAxisBinding Steer{};
    Steer.PositiveKeys = {{platform::KeyCode::KeyD}};
    Steer.NegativeKeys = {{platform::KeyCode::KeyA}};
    VehicleContext.Axes["steer"_id] = Steer;
    Bindings.Contexts["Vehicle"_id] = std::move(VehicleContext);

    platform::InputFrame Frame{};
    const core::Result<core::StringId> JumpContext =
        platform::InputActionMap::ApplyActionToFrame(Bindings, "Default"_id, "jump"_id, Frame);
    REQUIRE(JumpContext);
    CHECK(*JumpContext == "Default"_id);
    CHECK(Frame.IsKeyDown(platform::KeyCode::Space));

    const core::Result<core::StringId> HandbrakeContext =
        platform::InputActionMap::ApplyActionToFrame(Bindings, "Default"_id, "handbrake"_id, Frame);
    REQUIRE(HandbrakeContext);
    CHECK(*HandbrakeContext == "Vehicle"_id);
    CHECK(Frame.IsKeyDown(platform::KeyCode::Space));

    REQUIRE(platform::InputActionMap::ApplyAxisToFrame(Bindings, "Default"_id, "throttle"_id, 0.4f, Frame));
    CHECK(Frame.RightTrigger == Catch::Approx(0.4f));
    platform::InputFrame Clamped{};
    REQUIRE(platform::InputActionMap::ApplyAxisToFrame(Bindings, "Default"_id, "throttle"_id, 3.0f, Clamped));
    CHECK(Clamped.RightTrigger == Catch::Approx(1.0f));

    platform::InputFrame SteerFrame{};
    REQUIRE(platform::InputActionMap::ApplyAxisToFrame(Bindings, "Default"_id, "steer"_id, -0.7f, SteerFrame));
    CHECK(SteerFrame.IsKeyDown(platform::KeyCode::KeyA));
    CHECK_FALSE(SteerFrame.IsKeyDown(platform::KeyCode::KeyD));

    const platform::ResolvedInputActions Resolved = ActionMap.Evaluate(Bindings, 1, "Vehicle"_id, Frame);
    CHECK(Resolved.IsActionDown("handbrake"_id));
    CHECK(Resolved.GetAxis("throttle"_id) == Catch::Approx(0.4f));
    const plana::core::Json Last = ActionMap.InspectLastResolved();
    CHECK(Last["active_context"] == "Vehicle");
    CHECK(test::ValueOf(Last["axes"]["throttle"].AsF32()) == Catch::Approx(0.4f));

    platform::InputFrame Untouched{};
    const core::Result<core::StringId> UnknownAction =
        platform::InputActionMap::ApplyActionToFrame(Bindings, "Default"_id, "teleport"_id, Untouched);
    REQUIRE_FALSE(UnknownAction);
    CHECK(UnknownAction.error().Code == core::ErrorCode::NotFound);
    CHECK(UnknownAction.error().Message.find("Vehicle:handbrake") != std::string::npos);
    const core::Result<core::StringId> UnknownAxis =
        platform::InputActionMap::ApplyAxisToFrame(Bindings, "Default"_id, "altitude"_id, 1.0f, Untouched);
    REQUIRE_FALSE(UnknownAxis);
    CHECK(UnknownAxis.error().Code == core::ErrorCode::NotFound);
    CHECK(UnknownAxis.error().Message.find("Vehicle:throttle") != std::string::npos);
}

TEST_CASE("Moving takes the longest of the injected axis, the stick and the keys", "[input]") {
    using namespace plana;
    platform::InputBindingsParams Bindings{};
    Bindings.Contexts["Default"_id].Move = platform::InputMoveBinding{.Forward = {{platform::KeyCode::KeyW}}};
    platform::InputActionMap Map;
    // A stick that rests past the deadzone.
    platform::InputFrame Frame{};
    Frame.HasGamepadAnalog = true;
    Frame.RawLeftStick = core::Vec2{0.25f, 0.0f};
    CHECK(Map.Evaluate(Bindings, 1, "Default"_id, Frame).MoveVector.x > 0.0f);
    Frame.SetKeyDown(platform::KeyCode::KeyW, true);
    CHECK(Map.Evaluate(Bindings, 1, "Default"_id, Frame).MoveVector == core::Vec2{0.0f, 1.0f});
    Frame.SetKeyDown(platform::KeyCode::KeyW, false);
    Frame.MoveAxis = core::Vec2{-1.0f, 0.0f};
    CHECK(Map.Evaluate(Bindings, 1, "Default"_id, Frame).MoveVector == core::Vec2{-1.0f, 0.0f});
}

TEST_CASE("An action is released once, with the last of its keys", "[input]") {
    using namespace plana;
    platform::InputBindingsParams Bindings{};
    Bindings.Contexts["Default"_id].Actions["fire"_id] = {{platform::KeyCode::KeyF, platform::KeyCode::MouseLeft}};
    platform::InputActionMap Map;
    platform::KeySet Previous;
    const auto Hold = [&](const std::vector<platform::KeyCode>& Keys) {
        platform::InputFrame Frame{};
        for (const platform::KeyCode Key : Keys) {
            Frame.SetKeyDown(Key, true);
        }
        Frame.AddKeyDownChanges(Previous);
        Previous = Frame.KeysDown;
        return Map.Evaluate(Bindings, 1, "Default"_id, Frame);
    };
    CHECK_FALSE(Hold({platform::KeyCode::KeyF, platform::KeyCode::MouseLeft}).WasActionReleased("fire"_id));
    CHECK_FALSE(Hold({platform::KeyCode::KeyF}).WasActionReleased("fire"_id));
    CHECK(Hold({}).WasActionReleased("fire"_id));
    CHECK_FALSE(Hold({}).WasActionReleased("fire"_id));
}

TEST_CASE("The right stick and the mouse wheel drive an axis, and synthetic input reaches them", "[input]") {
    using namespace plana;
    platform::InputBindingsParams Bindings{};
    auto& Axes = Bindings.Contexts["Default"_id].Axes;
    Axes["aim_x"_id].Sources = {platform::InputAxisSource::RightStickX};
    Axes["aim_y"_id].Sources = {platform::InputAxisSource::RightStickY};
    Axes["zoom"_id].Sources = {platform::InputAxisSource::MouseWheel};
    Axes["zoom"_id].MinValue = -3.0f;
    Axes["zoom"_id].MaxValue = 3.0f;
    platform::InputActionMap Map;
    platform::InputFrame Frame{};
    Frame.HasGamepadAnalog = true;
    Frame.RawRightStick = core::Vec2{1.0f, 0.0f};
    Frame.ScrollDelta = -2.0f;
    const platform::ResolvedInputActions Resolved = Map.Evaluate(Bindings, 1, "Default"_id, Frame);
    CHECK(Resolved.GetAxis("aim_x"_id) == Catch::Approx(1.0f));
    CHECK(Resolved.GetAxis("aim_y"_id) == 0.0f);
    CHECK(Resolved.GetAxis("zoom"_id) == -2.0f);

    for (const f32 Value : {-1.0f, -0.4f, 0.3f, 0.8f}) {
        platform::InputFrame Synthetic{};
        REQUIRE(platform::InputActionMap::ApplyAxisToFrame(Bindings, "Default"_id, "aim_x"_id, Value, Synthetic));
        REQUIRE(platform::InputActionMap::ApplyAxisToFrame(Bindings, "Default"_id, "zoom"_id, Value, Synthetic));
        const platform::ResolvedInputActions Read = Map.Evaluate(Bindings, 1, "Default"_id, Synthetic);
        CHECK(Read.GetAxis("aim_x"_id) == Catch::Approx(Value).margin(1e-4));
        CHECK(Read.GetAxis("zoom"_id) == Catch::Approx(Value));
    }
}

TEST_CASE("Skeletal asset loading, locomotion blend space, state transition, and 2-bone IK", "[anim][asset]") {
    using namespace plana;

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR});

    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    const asset::MeshLease MeshH = Assets.LoadMeshSync("engine://models/ual_mannequin/ual_mannequin.glb/mesh_0");
    const asset::SkeletonLease MeshSkeletonH =
        Assets.LoadSkeletonSync("engine://models/ual_mannequin/ual_mannequin.glb/skeleton");
    const asset::SkeletonLease SkeletonH =
        Assets.LoadSkeletonSync("engine://models/mpfb2_human/mpfb2_human.glb/skeleton");
    const asset::AnimationLease IdleH =
        Assets.LoadAnimationSync("engine://models/mpfb2_human/mpfb2_human.glb/anim_Idle");
    const asset::AnimationLease WalkH =
        Assets.LoadAnimationSync("engine://models/mpfb2_human/mpfb2_human.glb/anim_WalkFwd");
    const asset::AnimationLease RunH =
        Assets.LoadAnimationSync("engine://models/mpfb2_human/mpfb2_human.glb/anim_RunFwd");

    REQUIRE(MeshH.HoldsSlot());
    REQUIRE(MeshSkeletonH.HoldsSlot());
    REQUIRE(SkeletonH.HoldsSlot());
    REQUIRE(IdleH.HoldsSlot());
    REQUIRE(WalkH.HoldsSlot());
    REQUIRE(RunH.HoldsSlot());

    const auto MeshData = Assets.GetMesh(MeshH.Get());
    const auto MeshSkeletonData = Assets.GetSkeleton(MeshSkeletonH.Get());
    const auto SkeletonData = Assets.GetSkeleton(SkeletonH.Get());
    REQUIRE(MeshData != nullptr);
    REQUIRE(MeshSkeletonData != nullptr);
    REQUIRE(SkeletonData != nullptr);

    CHECK((MeshData->Header.VertexFlags & asset::MeshVertexFlags::HasSkinning) != 0u);
    REQUIRE(MeshData->SkinVertices.size() == MeshData->Vertices.size());
    for (const asset::SkinnedVertexBinary& Sv : MeshData->SkinVertices) {
        const u32 WeightSum =
            static_cast<u32>(Sv.WeightsUnorm16[0]) + Sv.WeightsUnorm16[1] + Sv.WeightsUnorm16[2] + Sv.WeightsUnorm16[3];
        CHECK(WeightSum == 65535u);
        for (u16 JointIndex : Sv.JointIndices) {
            CHECK(JointIndex < MeshSkeletonData->Joints.size());
        }
    }
    const usize JointCount = SkeletonData->Joints.size();
    const i32 ThighIndex = SkeletonData->FindJointIndexByName("thigh_l");
    const i32 CalfIndex = SkeletonData->FindJointIndexByName("calf_l");
    const i32 FootIndex = SkeletonData->FindJointIndexByName("foot_l");
    REQUIRE(ThighIndex >= 0);
    REQUIRE(CalfIndex >= 0);
    REQUIRE(FootIndex >= 0);

    world::World World;
    anim::AnimationEngine AnimationEngine;
    AnimationEngine.GetAnimationGraphs().SetFileSystem(&Vfs);
    anim::AnimationEngine::RegisterComponents(World);

    const world::EntityId Player = World.Spawn("Mannequin");
    World.AddOrReplace<world::MeshComponent>(Player);
    auto& SkeletonMesh = World.AddOrReplace<anim::SkinnedMeshComponent>(Player, anim::SkinnedMeshComponent{});
    SkeletonMesh.SkeletonAssetPath = core::SkeletonPath("engine://models/mpfb2_human/mpfb2_human.glb/skeleton");
    World.AddOrReplace<anim::AnimatorComponent>(Player, anim::AnimatorComponent{});
    auto& GraphPlayer = World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Player);
    GraphPlayer.Graph = core::AnimationGraphPath(test::BlendSpaceGraph);
    World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(gameplay::GameplayWrite, Player).LocomotionSpeedMps = 0.0f;

    test::RunAnimationTick(AnimationEngine, World, Assets, Jobs, 0.1f);
    const auto IdlePalette = plana::anim::FindSkinningPalette(World, Player);
    REQUIRE(IdlePalette.size() == JointCount);
    const plana::core::Mat4 IdleThighMatrix = IdlePalette[static_cast<usize>(ThighIndex)];

    World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(gameplay::GameplayWrite, Player).LocomotionSpeedMps =
        5.5f;  // Run blend region
    test::RunAnimationTick(AnimationEngine, World, Assets, Jobs, 0.25f);
    const auto RunPalette = plana::anim::FindSkinningPalette(World, Player);
    REQUIRE(RunPalette.size() == JointCount);
    const plana::core::Mat4 RunThighMatrix = RunPalette[static_cast<usize>(ThighIndex)];

    f32 ThighDiff = 0.0f;
    for (plana::i32 Column = 0; Column < 4; ++Column) {
        for (plana::i32 Row = 0; Row < 4; ++Row) {
            ThighDiff += std::abs(RunThighMatrix[Column][Row] - IdleThighMatrix[Column][Row]);
        }
    }
    CHECK(ThighDiff > 0.05f);

    {
        const test::ScopedConsoleSilence ConsoleSilence;
        test::RecordedWarnings Warnings(core::LogCategory::Animation);
        GraphPlayer.CustomStateName = "RunOverride"_id;
        World.Get<anim::AnimatorComponent>(Player).UpperBodyAction = "aim_rifel"_id;
        test::RunAnimationTick(AnimationEngine, World, Assets, Jobs, 1.0f / 60.0f);
        test::RunAnimationTick(AnimationEngine, World, Assets, Jobs, 1.0f / 60.0f);
        CHECK(Warnings.Count("custom_state_name 'RunOverride'", test::BlendSpaceGraph) == 1);
        CHECK(Warnings.Count("upper_body_action 'aim_rifel'", test::BlendSpaceGraph) == 1);
        World.Get<anim::AnimatorComponent>(Player).UpperBodyAction = {};
    }

    GraphPlayer.OverrideClipPath = core::AnimationClipPath("engine://models/mpfb2_human/mpfb2_human.glb/anim_RunFwd");
    for (plana::i32 StepIndex = 0; StepIndex < 15; ++StepIndex) {
        test::RunAnimationTick(AnimationEngine, World, Assets, Jobs, 1.0f / 60.0f);
    }
    CHECK(
        AnimationEngine.InspectEntity(World, Player).StringOr("active_clip") == GraphPlayer.OverrideClipPath.GetPath()
    );

    const auto IdleClip = Assets.GetAnimation(IdleH.Get());
    REQUIRE(IdleClip != nullptr);
    std::vector<anim::JointLocalTransform> LocalPoses;
    std::vector<plana::core::Mat4> ModelMatrices;
    std::vector<plana::core::Mat4> SkinMatrices;
    anim::SampleAnimationClip(*SkeletonData, *IdleClip, 0.0f, true, LocalPoses);
    anim::ComputeModelAndSkinningMatrices(*SkeletonData, LocalPoses, ModelMatrices, SkinMatrices);

    const plana::core::Vec3 HipPosition{ModelMatrices[static_cast<usize>(ThighIndex)][3]};
    const plana::core::Vec3 DesiredFootPosition = HipPosition + plana::core::Vec3{0.04f, -0.62f, -0.22f};

    anim::TwoBoneIkTarget IkTarget{};
    IkTarget.Enabled = true;
    IkTarget.RootJointIndex = ThighIndex;
    IkTarget.MidJointIndex = CalfIndex;
    IkTarget.EndJointIndex = FootIndex;
    IkTarget.TargetModelPosition = DesiredFootPosition;
    IkTarget.PoleVectorModelDirection = plana::core::Axis::Forward;
    IkTarget.Weight = 1.0f;

    anim::SolveTwoBoneIk(*SkeletonData, LocalPoses, ModelMatrices, SkinMatrices, IkTarget);
    const plana::core::Vec3 SolvedFootPosition{ModelMatrices[static_cast<usize>(FootIndex)][3]};
    const f32 PositionError = glm::length(SolvedFootPosition - DesiredFootPosition);
    CHECK(PositionError < 2.0e-3f);
}

TEST_CASE("TwoBoneIk pre-bent limb convergence, pole twist, and handle retention", "[anim][ik]") {
    using namespace plana;

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR});

    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    // 1. Pre-bent knee IK convergence + pole vector alignment (+X vs forward -Z pole).
    {
        const asset::SkeletonLease SkeletonH =
            Assets.LoadSkeletonSync("engine://models/mpfb2_human/mpfb2_human.glb/skeleton");
        const asset::AnimationLease WalkH =
            Assets.LoadAnimationSync("engine://models/mpfb2_human/mpfb2_human.glb/anim_WalkFwd");
        REQUIRE(SkeletonH.HoldsSlot());
        REQUIRE(WalkH.HoldsSlot());

        const auto SkeletonData = Assets.GetSkeleton(SkeletonH.Get());
        const auto WalkClip = Assets.GetAnimation(WalkH.Get());
        REQUIRE(SkeletonData != nullptr);
        REQUIRE(WalkClip != nullptr);
        const i32 ThighIndex = SkeletonData->FindJointIndexByName("thigh_l");
        const i32 CalfIndex = SkeletonData->FindJointIndexByName("calf_l");
        const i32 FootIndex = SkeletonData->FindJointIndexByName("foot_l");
        REQUIRE(ThighIndex >= 0);
        REQUIRE(CalfIndex >= 0);
        REQUIRE(FootIndex >= 0);
        const auto Thigh = static_cast<usize>(ThighIndex);
        const auto Calf = static_cast<usize>(CalfIndex);
        const auto Foot = static_cast<usize>(FootIndex);

        std::vector<anim::JointLocalTransform> LocalPoses;
        std::vector<plana::core::Mat4> ModelMatrices;
        std::vector<plana::core::Mat4> SkinMatrices;
        anim::SampleAnimationClip(*SkeletonData, *WalkClip, 0.25f, true, LocalPoses);
        LocalPoses[Calf].Rotation = glm::normalize(
            LocalPoses[Calf].Rotation * glm::angleAxis(glm::radians(50.0f), plana::core::Vec3{1.0f, 0.0f, 0.0f})
        );
        anim::ComputeModelAndSkinningMatrices(*SkeletonData, LocalPoses, ModelMatrices, SkinMatrices);

        const plana::core::Vec3 HipPosition{ModelMatrices[Thigh][3]};
        const plana::core::Vec3 PreBentKneePosition{ModelMatrices[Calf][3]};
        const plana::core::Vec3 PreBentFootPosition{ModelMatrices[Foot][3]};
        const f32 UpperLength = glm::length(PreBentKneePosition - HipPosition);
        const f32 LowerLength = glm::length(PreBentFootPosition - PreBentKneePosition);
        REQUIRE(UpperLength > 0.1f);
        REQUIRE(LowerLength > 0.1f);

        const plana::core::Vec3 DesiredFootPosition =
            HipPosition + plana::core::Vec3{-0.05f, -(UpperLength + LowerLength) * 0.72f, -0.14f};

        anim::TwoBoneIkTarget IkTarget{};
        IkTarget.Enabled = true;
        IkTarget.RootJointIndex = ThighIndex;
        IkTarget.MidJointIndex = CalfIndex;
        IkTarget.EndJointIndex = FootIndex;
        IkTarget.TargetModelPosition = DesiredFootPosition;
        IkTarget.PoleVectorModelDirection = plana::core::Axis::Forward;
        IkTarget.Weight = 1.0f;

        anim::SolveTwoBoneIk(*SkeletonData, LocalPoses, ModelMatrices, SkinMatrices, IkTarget);
        const plana::core::Vec3 SolvedKneeForward{ModelMatrices[Calf][3]};
        const plana::core::Vec3 SolvedFootForward{ModelMatrices[Foot][3]};
        CHECK(glm::length(SolvedFootForward - DesiredFootPosition) < 2.0e-3f);
        CHECK(SolvedKneeForward.z < HipPosition.z - 0.05f);  // Forward is -Z.

        IkTarget.PoleVectorModelDirection = plana::core::Vec3{1.0f, 0.0f, 0.0f};
        anim::SolveTwoBoneIk(*SkeletonData, LocalPoses, ModelMatrices, SkinMatrices, IkTarget);
        const plana::core::Vec3 SolvedKneeRight{ModelMatrices[Calf][3]};
        const plana::core::Vec3 SolvedFootRight{ModelMatrices[Foot][3]};
        CHECK(glm::length(SolvedFootRight - DesiredFootPosition) < 2.0e-3f);
        CHECK(SolvedKneeRight.x > HipPosition.x + 0.05f);

        Assets.CollectUnreferenced();
    }

    world::World World;
    anim::AnimationEngine AnimationEngine;
    AnimationEngine.GetAnimationGraphs().SetFileSystem(&Vfs);
    anim::AnimationEngine::RegisterComponents(World);

    const world::EntityId Npc = World.Spawn("RetainedNpc");
    World.AddOrReplace<world::MeshComponent>(Npc);
    auto& NpcMesh = World.AddOrReplace<anim::SkinnedMeshComponent>(Npc, anim::SkinnedMeshComponent{});
    NpcMesh.SkeletonAssetPath = core::SkeletonPath("engine://models/mpfb2_human/mpfb2_human.glb/skeleton");
    World.AddOrReplace<anim::AnimatorComponent>(Npc, anim::AnimatorComponent{});
    auto& NpcGraphPlayer = World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Npc);
    NpcGraphPlayer.Graph = core::AnimationGraphPath(test::BlendSpaceGraph);
    NpcGraphPlayer.OverrideClipPath =
        core::AnimationClipPath("engine://models/mpfb2_human/mpfb2_human.glb/anim_RunFwd");
    NpcGraphPlayer.CustomStateName = "RunOverride"_id;

    test::RunAnimationTick(AnimationEngine, World, Assets, Jobs, 1.0f / 60.0f);
    CHECK(Assets.CollectUnreferenced() == 0u);
    REQUIRE_FALSE(plana::anim::FindSkinningPalette(World, Npc).empty());

    REQUIRE(World.IsAlive(Npc));
    World.Despawn(Npc);
    test::RunAnimationTick(AnimationEngine, World, Assets, Jobs, 1.0f / 60.0f);
    CHECK(Assets.CollectUnreferenced() >= 2u);
}

TEST_CASE("A leg passing through straight does not flip its thigh", "[anim][ik]") {
    using namespace plana;
    asset::SkeletonAssetData Leg;
    for (i32 Joint = 0; Joint < 3; ++Joint) {
        auto& Added = Leg.Joints.emplace_back();
        Added.ParentIndex = Joint - 1;
        Added.BindTranslation = core::Vec3{0.0f, Joint == 0 ? 1.0f : -0.45f, 0.0f};
    }
    core::Quat Previous{1.0f, 0.0f, 0.0f, 0.0f};
    for (i32 Step = -20; Step <= 20; ++Step) {
        // The animated knee goes from bent a little sideways, through straight, to the other side.
        const f32 KneeRad = 0.005f * static_cast<f32>(Step);
        std::vector<anim::JointLocalTransform> Pose(3);
        for (usize Joint = 0; Joint < Pose.size(); ++Joint) {
            Pose[Joint].Translation = Leg.Joints[Joint].BindTranslation;
        }
        Pose[0].Rotation = glm::angleAxis(-KneeRad * 0.5f, core::Axis::Forward);
        Pose[1].Rotation = glm::angleAxis(KneeRad, core::Axis::Forward);
        std::vector<core::Mat4> Model;
        std::vector<core::Mat4> Skinning;
        anim::ComputeModelAndSkinningMatrices(Leg, Pose, Model, Skinning);
        const anim::TwoBoneIkTarget Target{
            .Enabled = true,
            .RootJointIndex = 0,
            .MidJointIndex = 1,
            .EndJointIndex = 2,
            .TargetModelPosition = core::Vec3{0.0f, 0.101f, 0.0f},
            .PoleVectorModelDirection = core::Axis::Forward,
            .Weight = 1.0f,
        };
        anim::SolveTwoBoneIk(Leg, Pose, Model, Skinning, Target);
        CHECK(glm::length(core::Vec3{Model[2][3]} - Target.TargetModelPosition) < 2.0e-3f);
        if (Step > -20) {
            INFO("knee " << KneeRad << " rad");
            CHECK(std::abs(glm::dot(Previous, Pose[0].Rotation)) > std::cos(glm::radians(10.0f)));
        }
        Previous = Pose[0].Rotation;
    }
}

TEST_CASE("Moving the foot of a turned out leg leaves its knee turned out", "[anim][ik]") {
    using namespace plana;
    asset::SkeletonAssetData Leg;
    for (i32 Joint = 0; Joint < 3; ++Joint) {
        auto& Added = Leg.Joints.emplace_back();
        Added.ParentIndex = Joint - 1;
        Added.BindTranslation = core::Vec3{0.0f, Joint == 0 ? 1.0f : -0.45f, 0.0f};
    }
    const core::Quat TurnedOut = glm::angleAxis(glm::radians(-40.0f), core::Axis::Up);
    for (const f32 KneeRad : {0.0f, 0.05f, 0.6f}) {
        std::vector<anim::JointLocalTransform> Pose(3);
        for (usize Joint = 0; Joint < Pose.size(); ++Joint) {
            Pose[Joint].Translation = Leg.Joints[Joint].BindTranslation;
        }
        Pose[0].Rotation = TurnedOut * glm::angleAxis(KneeRad * 0.5f, core::Axis::Right);
        Pose[1].Rotation = glm::angleAxis(-KneeRad, core::Axis::Right);
        std::vector<core::Mat4> Model;
        std::vector<core::Mat4> Skinning;
        anim::ComputeModelAndSkinningMatrices(Leg, Pose, Model, Skinning);
        const anim::TwoBoneIkTarget Target{
            .Enabled = true,
            .RootJointIndex = 0,
            .MidJointIndex = 1,
            .EndJointIndex = 2,
            .TargetModelPosition = core::Vec3{0.0f, 0.25f, 0.0f},
            .KeepsPosedBend = true,
        };
        anim::SolveTwoBoneIk(Leg, Pose, Model, Skinning, Target);
        INFO("knee " << KneeRad << " rad");
        CHECK(glm::length(core::Vec3{Model[2][3]} - Target.TargetModelPosition) < 2.0e-3f);
        const core::Vec3 Knee{Model[1][3].x, 0.0f, Model[1][3].z};
        CHECK(glm::dot(glm::normalize(Knee), TurnedOut * core::Axis::Forward) > 0.999f);
    }
}

#if !defined(NDEBUG) || defined(PLANA_ENABLE_ASSERTS)
TEST_CASE("Reading an input action or axis no context defines fails an assert", "[platform][input][guardrails]") {
    std::vector<std::string> Messages;
    plana::core::SetAssertionHandler([&Messages](const plana::core::AssertionInfo& Info) {
        Messages.emplace_back(Info.Message);
        return plana::core::AssertionAction::Ignore;
    });
    const plana::core::ScopeExit RestoreHandler([] {
        plana::core::ResetAssertionHandler();
    });

    plana::platform::InputBindingsParams Bindings{};
    Bindings.Contexts["Default"_id].Actions["jump"_id] = {{plana::platform::KeyCode::Space}};
    plana::platform::InputActionMap ActionMap;
    plana::platform::InputContextBindings Mount{};
    Mount.Actions["boost"_id] = {{plana::platform::KeyCode::KeyB}};
    plana::platform::InputAxisBinding Throttle{};
    Throttle.Sources = {plana::platform::InputAxisSource::RightTrigger};
    Mount.Axes["throttle"_id] = Throttle;
    Bindings.Contexts["Mount"_id] = std::move(Mount);

    const plana::platform::ResolvedInputActions Resolved =
        ActionMap.Evaluate(Bindings, 1, "Default"_id, plana::platform::InputFrame{});
    CHECK_FALSE(Resolved.IsActionDown("boost"_id));
    CHECK(Resolved.GetAxis("throttle"_id) == 0.0f);
    CHECK_FALSE(Resolved.WasActionPressed("jump"_id));
    CHECK(Messages.empty());

    CHECK_FALSE(Resolved.IsActionDown("bost"_id));
    CHECK(Resolved.GetAxis("throtle"_id) == 0.0f);
    REQUIRE(Messages.size() == 2u);
    CHECK(Messages[0].find("bost") != std::string::npos);
    CHECK(Messages[1].find("throtle") != std::string::npos);
}
#endif

namespace {

plana::asset::AnimationAssetData MakeParabolaClip(plana::f32 KeySpacingSec) {
    plana::asset::AnimationAssetData Clip;
    Clip.DurationSec = 1.0f;
    const plana::u32 KeyCount = static_cast<plana::u32>(std::lround(1.0f / KeySpacingSec)) + 1u;
    for (plana::u32 Key = 0; Key < KeyCount; ++Key) {
        const plana::f32 TimeSec = static_cast<plana::f32>(Key) * KeySpacingSec;
        Clip.KeyframeTimes.push_back(TimeSec);
        Clip.KeyframeValues.insert(Clip.KeyframeValues.end(), {TimeSec * TimeSec, 0.0f, 0.0f});
    }
    plana::asset::AnimationChannelBinaryDescription Channel{};
    Channel.TargetJointIndex = 0;
    Channel.TargetProperty = plana::asset::AnimationTargetProperty::Translation;
    Channel.Interpolation = plana::asset::AnimationInterpolation::Linear;
    Channel.SampleCount = KeyCount;
    Clip.Channels.push_back(Channel);
    return Clip;
}

plana::f32 SampleParabolaX(const plana::asset::AnimationAssetData& Clip, plana::f32 TimeSec) {
    plana::asset::SkeletonAssetData Skeleton;
    Skeleton.Joints.push_back(plana::asset::SkeletonJointDescription{.Name = "Root"});
    std::vector<plana::anim::JointLocalTransform> Pose;
    plana::anim::SampleAnimationClip(Skeleton, Clip, TimeSec, false, Pose);
    REQUIRE(Pose.size() == 1u);
    return Pose[0].Translation.x;
}

}  // namespace

TEST_CASE("Captured-rate linear keys are sampled on a curve; dense and sparse keys stay straight", "[anim]") {
    const plana::f32 Captured = 1.0f / 30.0f;
    const plana::f32 Mid = 0.5f + (Captured * 0.5f);
    const plana::asset::AnimationAssetData CapturedClip = MakeParabolaClip(Captured);
    CHECK(SampleParabolaX(CapturedClip, Mid) == Catch::Approx(Mid * Mid).margin(1e-5));
    CHECK(SampleParabolaX(CapturedClip, 0.5f) == Catch::Approx(0.25f).margin(1e-5));

    for (const plana::f32 Spacing : {1.0f / 60.0f, 1.0f / 10.0f}) {
        const plana::f32 Between = 0.5f + (Spacing * 0.5f);
        const plana::f32 Straight = ((0.5f * 0.5f) + ((0.5f + Spacing) * (0.5f + Spacing))) * 0.5f;
        CHECK(SampleParabolaX(MakeParabolaClip(Spacing), Between) == Catch::Approx(Straight).margin(1e-5));
    }
}

TEST_CASE(
    "Animators that look small are posed every second tick; a stage waits for the stage before it",
    "[anim][lod]"
) {
    using namespace plana;

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR});
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    SECTION("small on screen") {
        world::World World;
        anim::AnimationEngine Animation;
        Animation.GetAnimationGraphs().SetFileSystem(&Vfs);
        anim::AnimationEngine::RegisterComponents(World);
        const world::EntityId Camera = World.Spawn("Camera");
        World.AddOrReplace<world::TransformComponent>(Camera);
        World.AddOrReplace<world::CameraComponent>(Camera);
        World.AddOrReplace<world::ProjectionComponent>(Camera);
        const auto SpawnNpc = [&World](f64 DistanceM) {
            const world::EntityId Npc = World.Spawn("Npc");
            World.AddOrReplace<world::TransformComponent>(
                Npc,
                world::TransformComponent{.Position = core::WorldPosition64{0.0, 0.0, DistanceM}}
            );
            World.AddOrReplace<world::MeshComponent>(Npc);
            World.AddOrReplace<anim::SkinnedMeshComponent>(Npc).SkeletonAssetPath =
                core::SkeletonPath("engine://models/mpfb2_human/mpfb2_human.glb/skeleton");
            World.AddOrReplace<anim::AnimatorComponent>(Npc);
            World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Npc).Graph =
                core::AnimationGraphPath(test::BlendSpaceGraph);
            return Npc;
        };
        SpawnNpc(30.0);
        const world::EntityId Small = SpawnNpc(60.0);
        world::UpdateActiveCamera(World);
        World.SyncTransforms();
        test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);
        CHECK(Animation.Inspect(World)["last_throttled_entities"] == 0u);

        const auto CountHeldIn4Ticks = [&] {
            u32 Held = 0;
            for (i32 Tick = 0; Tick < 4; ++Tick) {
                test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);
                Held += Animation.Inspect(World)["last_throttled_entities"].AsU32().value_or(99u);
            }
            return Held;
        };
        CHECK(CountHeldIn4Ticks() == 2u);
        CHECK(Animation.Inspect(World)["steps_executed"] == 5ULL);

        test::RunAnimationTick(Animation, World, Assets, Jobs, 0.0f);
        CHECK(Animation.Inspect(World)["last_throttled_entities"] == 0u);
        CHECK(Animation.Inspect(World)["steps_executed"] == 5ULL);

        const core::Result<world::World::Snapshot> AfterFiveSteps = World.CaptureSnapshot();
        REQUIRE(AfterFiveSteps);
        World.SetResource(anim::AnimationWorldState{});
        CHECK(Animation.Inspect(World)["steps_executed"] == 0ULL);
        REQUIRE(World.RestoreSnapshot(*AfterFiveSteps));
        CHECK(Animation.Inspect(World)["steps_executed"] == 5ULL);

        const auto SetProjection = [&World, Camera](const world::ProjectionComponent& Projection) {
            World.AddOrReplace<world::ProjectionComponent>(Camera, Projection);
        };
        SetProjection({.FovYDeg = core::Degrees{20.0f}});
        CHECK(CountHeldIn4Ticks() == 0u);
        SetProjection({.Kind = world::ProjectionKind::Orthographic, .OrthographicHeightM = 100.0f});
        CHECK(CountHeldIn4Ticks() == 4u);
        SetProjection({.Kind = world::ProjectionKind::Orthographic, .OrthographicHeightM = 10.0f});
        CHECK(CountHeldIn4Ticks() == 0u);
        SetProjection({});
        CHECK(CountHeldIn4Ticks() == 2u);

        const world::EntityId Held = World.Spawn("Held");
        World.AddOrReplace<world::ChildOfComponent>(Held, world::ChildOfComponent{.Parent = World.MakeRef(Small)});
        World.AddOrReplace<world::BoneSocketComponent>(Held).SocketName = "RightHand"_id;
        CHECK(CountHeldIn4Ticks() == 0u);
    }

    SECTION("stage order") {
        world::World World;
        anim::AnimationEngine Animation;
        anim::AnimationEngine::RegisterComponents(World);
        const world::EntityId Statue = World.Spawn("BindPoseStatue");
        World.AddOrReplace<world::TransformComponent>(Statue);
        World.AddOrReplace<world::MeshComponent>(Statue);
        World.AddOrReplace<anim::SkinnedMeshComponent>(Statue).SkeletonAssetPath =
            core::SkeletonPath("engine://models/mpfb2_human/mpfb2_human.glb/skeleton");

        World.SetService(Assets);
        World.SetService(Jobs);
        World.SetResource(world::FixedTime{.Deterministic = true});
        world::SystemScheduler Systems;
        REQUIRE(world::AddWorldSystems(Systems));
        REQUIRE(anim::AddAnimationSystems(Systems, World, Animation));
        REQUIRE(Systems.SetSystemEnabled("anim.state", false));
        REQUIRE(Systems.Build());
        world::SystemContext Context{.TargetWorld = &World, .Stage = world::SystemStage::Animation};
        REQUIRE(Systems.RunStage(world::SystemStage::Animation, Context));
        CHECK(plana::anim::FindModelSpaceMatrices(World, Statue).empty());

        test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);
        CHECK_FALSE(plana::anim::FindModelSpaceMatrices(World, Statue).empty());
    }
}

TEST_CASE("Auto blink closes and opens the eyes over its duration, once per interval", "[anim][expression]") {
    using namespace plana;

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR});
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));
    world::World World;
    anim::AnimationEngine Animation;
    anim::AnimationEngine::RegisterComponents(World);
    const world::EntityId Face = World.Spawn("BlinkingFace");
    World.AddOrReplace<world::TransformComponent>(Face);
    World.AddOrReplace<world::MeshComponent>(Face);
    World.AddOrReplace<anim::SkinnedMeshComponent>(Face).SkeletonAssetPath =
        core::SkeletonPath("engine://models/mpfb2_human/mpfb2_human.glb/skeleton");
    auto& Expression = World.AddOrReplace<anim::ExpressionComponent>(Face);
    Expression.AutoBlinkEnabled = true;
    Expression.BlinkIntervalSec = 1.0f;
    Expression.BlinkDurationSec = 0.2f;

    const auto BlinkWeight = [&] {
        f32 Weight = 0.0f;
        for (const anim::ActiveMorphWeightEntry& Entry : plana::anim::FindActiveMorphWeights(World, Face)) {
            Weight = std::max(Weight, Entry.Weight);
        }
        return Weight;
    };
    test::RunAnimationTick(Animation, World, Assets, Jobs, 0.05f);
    const auto BlinkTimerSec = [&] {
        const auto* Run = World.TryGet<anim::AnimatorRuntimeComponent>(Face);
        REQUIRE(Run != nullptr);
        return Run->BlinkTimerSec;
    };
    CHECK(BlinkTimerSec() == Catch::Approx(0.05f).margin(1e-5));
    CHECK(BlinkWeight() == Catch::Approx(0.70710678f).margin(0.01));
    test::RunAnimationTick(Animation, World, Assets, Jobs, 0.25f);
    CHECK(BlinkTimerSec() == Catch::Approx(0.30f).margin(1e-5));
    CHECK(BlinkWeight() == Catch::Approx(0.0f).margin(1e-3));
    test::RunAnimationTick(Animation, World, Assets, Jobs, 0.75f);
    CHECK(BlinkTimerSec() == Catch::Approx(0.05f).margin(1e-4));
}
