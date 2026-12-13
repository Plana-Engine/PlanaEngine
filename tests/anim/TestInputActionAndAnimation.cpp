#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "AnimationWriteKey.h"
#include "CharacterWriteKey.h"
#include "TestAnimationGraphs.h"
#include "TestAnimationTick.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimationSystems.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/TwoBoneIk.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Assert.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/InputActionMap.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

using plana::operator""_id;

TEST_CASE("InputActionMap deadzones, curves, context routing, and JSON live patching", "[input]") {
    using namespace plana;

    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR}));

    // The shipped bindings file: its values over the defaults, as the input_bindings tuning domain loads it.
    std::string BindingsText;
    REQUIRE(Vfs.ReadText("engine://config/input_bindings.json", BindingsText));
    const core::Json BindingsFile = core::Json::Parse(BindingsText).value_or(core::Json());
    REQUIRE(BindingsFile.IsObject());
    const core::TypeDescriptor& BindingsDescriptor = platform::InputBindingsParams::DescribeType();
    platform::InputBindingsParams Bindings{};
    REQUIRE(BindingsDescriptor.PatchFromJson(&Bindings, BindingsFile["values"]));
    CHECK(Bindings.ActiveContext == "Default"_id);
    u64 Revision = 1;
    platform::InputActionMap ActionMap;

    // Shipped FreeCamera context binds Unreal-style viewport fly keys (queried without switching context).
    {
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
        CHECK(Bindings.ActiveContext == "Default"_id);
    }

    // 1. Sub-deadzone stick noise must collapse to exact zero.
    const plana::core::Vec2 NoiseStick =
        platform::InputActionMap::ApplyStickDeadzoneAndCurve(plana::core::Vec2{0.05f, -0.06f}, 0.14f, 0.04f, 1.6f);
    CHECK(NoiseStick.x == 0.0f);
    CHECK(NoiseStick.y == 0.0f);

    // Axial snap: pure forward push with tiny X drift snaps X to 0.
    const plana::core::Vec2 PureForward =
        platform::InputActionMap::ApplyStickDeadzoneAndCurve(plana::core::Vec2{0.02f, 0.90f}, 0.14f, 0.04f, 1.6f);
    CHECK(PureForward.x == 0.0f);
    CHECK(PureForward.y > 0.75f);
    CHECK(PureForward.y <= 1.0f);

    // Full deflection reaches unit magnitude monotonically.
    const plana::core::Vec2 HalfPush =
        platform::InputActionMap::ApplyStickDeadzoneAndCurve(plana::core::Vec2{0.55f, 0.0f}, 0.14f, 0.04f, 1.6f);
    const plana::core::Vec2 FullPush =
        platform::InputActionMap::ApplyStickDeadzoneAndCurve(plana::core::Vec2{1.0f, 0.0f}, 0.14f, 0.04f, 1.6f);
    CHECK(HalfPush.x > 0.0f);
    CHECK(HalfPush.x < FullPush.x);
    CHECK(FullPush.x == Catch::Approx(1.0f).margin(1e-4f));

    // 2. Default context evaluation (WASD + Jump + Interact, custom axes stay 0).
    platform::InputFrame Frame1{};
    Frame1.Tick = 1;
    Frame1.DeltaSec = 1.0f / 60.0f;
    Frame1.MoveAxis = plana::core::Vec2{0.0f, 1.0f};
    Frame1.SetKeyDown(platform::KeyCode::Space, true);
    Frame1.SetKeyDown(platform::KeyCode::GamepadWest, true);
    Frame1.ComputeKeyTransitions({});

    const platform::ResolvedInputActions FootResolved = ActionMap.Evaluate(Bindings, Revision, Frame1);
    CHECK(FootResolved.ActiveContext == "Default"_id);
    CHECK(FootResolved.MoveVector.y == Catch::Approx(1.0f));
    CHECK(FootResolved.WasActionPressed("jump"_id));
    CHECK(FootResolved.WasActionPressed("interact"_id));

    // Move keys alone produce the move vector (no analog input).
    platform::InputFrame KeyMoveFrame{};
    KeyMoveFrame.SetKeyDown(platform::KeyCode::KeyW, true);
    KeyMoveFrame.SetKeyDown(platform::KeyCode::KeyD, true);
    const platform::ResolvedInputActions KeyMoveResolved = ActionMap.Evaluate(Bindings, Revision, KeyMoveFrame);
    CHECK(KeyMoveResolved.MoveVector.x == Catch::Approx(0.70710678f));
    CHECK(KeyMoveResolved.MoveVector.y == Catch::Approx(0.70710678f));
    CHECK(FootResolved.Axes.empty());  // No custom axis is defined yet.

    // 3. A game-defined context ("CustomMount") added to the bindings; evaluate axes/actions.
    platform::InputContextBindings CustomContext{};
    CustomContext.Actions["boost"_id] = {{platform::KeyCode::KeyB, platform::KeyCode::GamepadEast}};
    platform::InputAxisBinding ForwardAxis{};
    ForwardAxis.UseRightTrigger = true;
    ForwardAxis.MinValue = 0.0f;
    ForwardAxis.MaxValue = 1.0f;
    CustomContext.Axes["throttle"_id] = ForwardAxis;
    platform::InputAxisBinding TurnAxis{};
    TurnAxis.UseLeftStickX = true;
    TurnAxis.UseSignedAxisCurve = true;
    TurnAxis.MinValue = -1.0f;
    TurnAxis.MaxValue = 1.0f;
    CustomContext.Axes["turn"_id] = TurnAxis;
    Bindings.Contexts["CustomMount"_id] = std::move(CustomContext);
    ++Revision;
    // Sorted, so the DevTools Shortcuts window lists contexts in a stable order.
    REQUIRE(
        Bindings.ListContextNames() ==
        std::vector<core::StringId>{"CustomMount"_id, "Default"_id, "FreeCamera"_id, "Ui"_id}
    );

    Bindings.ActiveContext = "CustomMount"_id;
    platform::InputFrame Frame2{};
    Frame2.Tick = 2;
    Frame2.DeltaSec = 1.0f / 60.0f;
    Frame2.HasGamepadAnalog = true;
    Frame2.RawRightTrigger = 0.85f;
    Frame2.RawLeftStick = plana::core::Vec2{-0.75f, 0.0f};
    Frame2.SetKeyDown(platform::KeyCode::GamepadEast, true);
    Frame2.ComputeKeyTransitions({});

    const platform::ResolvedInputActions CustomResolved = ActionMap.Evaluate(Bindings, Revision, Frame2);
    CHECK(CustomResolved.ActiveContext == "CustomMount"_id);
    CHECK(CustomResolved.GetAxis("throttle"_id) > 0.75f);
    CHECK(CustomResolved.GetAxis("turn"_id) < -0.45f);
    CHECK(CustomResolved.IsActionDown("boost"_id));
    CHECK(CustomResolved.MoveVector.y == 0.0f);

    // 4. The "Ui" context: gameplay axes and the camera stop, ui_confirm routes.
    Bindings.ActiveContext = "Ui"_id;
    platform::InputFrame Frame3 = Frame2;
    Frame3.LookDelta = plana::core::Vec2{4.0f, 2.0f};
    Frame3.SetKeyDown(platform::KeyCode::Enter, true);
    Frame3.ComputeKeyTransitions({});
    const platform::ResolvedInputActions UiBlocked = ActionMap.Evaluate(Bindings, Revision, Frame3);
    CHECK(UiBlocked.ActiveContext == "Ui"_id);
    CHECK(UiBlocked.GetAxis("throttle"_id) == 0.0f);
    CHECK(UiBlocked.GetAxis("turn"_id) == 0.0f);
    CHECK_FALSE(UiBlocked.IsActionDown("boost"_id));
    CHECK(UiBlocked.WasActionPressed("ui_confirm"_id));
    CHECK(UiBlocked.LookDelta.x == 0.0f);
    Bindings.ActiveContext = "CustomMount"_id;

    // 5. Transactional JSON patch (as tuning_patch writes it) & invalid rollback.
    const core::Json BeforeBadPatch = BindingsDescriptor.ToJson(&Bindings);
    const plana::core::Json BadPatch = {{"active_context", "Default"}, {"gamepad", {{"radial_deadzone", 2.0f}}}};
    CHECK_FALSE(BindingsDescriptor.PatchFromJson(&Bindings, BadPatch));
    CHECK(BindingsDescriptor.ToJson(&Bindings) == BeforeBadPatch);

    // A "contexts" patch replaces every context: the patch lists the ones it keeps.
    core::Json Contexts = BeforeBadPatch["contexts"];
    Contexts["RpgMenu"] = core::Json{
        {"camera_look", false},
        {"actions", {{"inventory", {"KeyI"}}, {"choice_1", {"Digit1"}}, {"quick_menu", {"Tab", "KeyM"}}}},
        {"axes",
         {{"zoom",
           {{"positive_keys", {"Equals"}}, {"negative_keys", {"Minus"}}, {"min_value", -1.0f}, {"max_value", 1.0f}}}}},
    };
    const plana::core::Json ValidPatch = {
        {"active_context", "Default"},
        {"gamepad", {{"radial_deadzone", 0.18f}}},
        {"contexts", std::move(Contexts)},
    };
    REQUIRE(BindingsDescriptor.PatchFromJson(&Bindings, ValidPatch));
    ++Revision;
    CHECK(Bindings.ActiveContext == "Default"_id);
    CHECK(Bindings.Gamepad.RadialDeadzone == Catch::Approx(0.18f));
    CHECK(Bindings.FindContext("CustomMount"_id) != nullptr);
    REQUIRE(Bindings.FindContext("RpgMenu"_id) != nullptr);
    CHECK_FALSE(Bindings.FindContext("RpgMenu"_id)->Move.has_value());

    // 6. Verify arbitrary raw KeyCode bindings (KeyI, Digit1, Tab, Equals/Minus) evaluate and round-trip cleanly.
    Bindings.ActiveContext = "RpgMenu"_id;
    platform::InputFrame RawKeyFrame{};
    RawKeyFrame.Tick = 3;
    RawKeyFrame.DeltaSec = 1.0f / 60.0f;
    RawKeyFrame.SetKeyDown(platform::KeyCode::KeyI, true);
    RawKeyFrame.SetKeyDown(platform::KeyCode::Digit1, true);
    RawKeyFrame.SetKeyDown(platform::KeyCode::Equals, true);
    RawKeyFrame.ComputeKeyTransitions({});
    const platform::ResolvedInputActions RpgResolved = ActionMap.Evaluate(Bindings, Revision, RawKeyFrame);
    CHECK(RpgResolved.IsActionDown("inventory"_id));
    CHECK(RpgResolved.WasActionPressed("inventory"_id));
    CHECK(RpgResolved.WasActionPressed("choice_1"_id));
    CHECK_FALSE(RpgResolved.IsActionDown("quick_menu"_id));
    CHECK(RpgResolved.GetAxis("zoom"_id) == Catch::Approx(1.0f));

    platform::InputBindingsParams RoundTrip{};
    REQUIRE(BindingsDescriptor.PatchFromJson(&RoundTrip, BindingsDescriptor.ToJson(&Bindings)));
    CHECK(RoundTrip.ActiveContext == "RpgMenu"_id);
    platform::InputActionMap RoundTripMap;
    const platform::ResolvedInputActions RoundTripResolved = RoundTripMap.Evaluate(RoundTrip, 1, RawKeyFrame);
    CHECK(RoundTripResolved.IsActionDown("inventory"_id));
    CHECK(RoundTripResolved.GetAxis("zoom"_id) == Catch::Approx(1.0f));
}

TEST_CASE("InputActionMap synthetic input by action and axis name", "[input][agent]") {
    using namespace plana;

    platform::InputBindingsParams Bindings{};
    platform::InputActionMap ActionMap;
    platform::InputContextBindings VehicleContext{};
    VehicleContext.Actions["handbrake"_id] = {{platform::KeyCode::Space, platform::KeyCode::GamepadEast}};
    platform::InputAxisBinding Throttle{};
    Throttle.PositiveKeys = {{platform::KeyCode::KeyW}};
    Throttle.UseRightTrigger = true;
    Throttle.MinValue = 0.0f;
    Throttle.MaxValue = 1.0f;
    VehicleContext.Axes["throttle"_id] = Throttle;
    platform::InputAxisBinding Steer{};
    Steer.PositiveKeys = {{platform::KeyCode::KeyD}};
    Steer.NegativeKeys = {{platform::KeyCode::KeyA}};
    VehicleContext.Axes["steer"_id] = Steer;
    Bindings.Contexts["Vehicle"_id] = std::move(VehicleContext);

    // Active context ("Default") wins; the binding is written into the frame.
    platform::InputFrame Frame{};
    const core::Result<core::StringId> JumpContext =
        platform::InputActionMap::ApplyActionToFrame(Bindings, "jump"_id, Frame);
    REQUIRE(JumpContext);
    CHECK(*JumpContext == "Default"_id);
    CHECK(Frame.IsKeyDown(platform::KeyCode::Space));

    // A name only another context defines still resolves (staged before a context switch).
    const core::Result<core::StringId> HandbrakeContext =
        platform::InputActionMap::ApplyActionToFrame(Bindings, "handbrake"_id, Frame);
    REQUIRE(HandbrakeContext);
    CHECK(*HandbrakeContext == "Vehicle"_id);
    CHECK(Frame.IsKeyDown(platform::KeyCode::Space));

    // Analog channel keeps fractional values; values are clamped to the axis range.
    REQUIRE(platform::InputActionMap::ApplyAxisToFrame(Bindings, "throttle"_id, 0.4f, Frame));
    CHECK(Frame.RightTrigger == Catch::Approx(0.4f));
    platform::InputFrame Clamped{};
    REQUIRE(platform::InputActionMap::ApplyAxisToFrame(Bindings, "throttle"_id, 3.0f, Clamped));
    CHECK(Clamped.RightTrigger == Catch::Approx(1.0f));

    // Digital-only axis falls back to the first positive / negative key.
    platform::InputFrame SteerFrame{};
    REQUIRE(platform::InputActionMap::ApplyAxisToFrame(Bindings, "steer"_id, -0.7f, SteerFrame));
    CHECK(SteerFrame.IsKeyDown(platform::KeyCode::KeyA));
    CHECK_FALSE(SteerFrame.IsKeyDown(platform::KeyCode::KeyD));

    Bindings.ActiveContext = "Vehicle"_id;
    const platform::ResolvedInputActions Resolved = ActionMap.Evaluate(Bindings, 1, Frame);
    CHECK(Resolved.IsActionDown("handbrake"_id));
    CHECK(Resolved.GetAxis("throttle"_id) == Catch::Approx(0.4f));
    const plana::core::Json Last = ActionMap.InspectLastResolved();
    CHECK(Last["active_context"] == "Vehicle");
    CHECK(Last["axes"]["throttle"].AsF32().value_or(0.0f) == Catch::Approx(0.4f));

    // Unknown names fail and list what exists.
    platform::InputFrame Untouched{};
    const core::Result<core::StringId> UnknownAction =
        platform::InputActionMap::ApplyActionToFrame(Bindings, "teleport"_id, Untouched);
    REQUIRE_FALSE(UnknownAction);
    CHECK(UnknownAction.error().Code == core::ErrorCode::NotFound);
    CHECK(UnknownAction.error().Message.find("Vehicle:handbrake") != std::string::npos);
    const core::Result<core::StringId> UnknownAxis =
        platform::InputActionMap::ApplyAxisToFrame(Bindings, "altitude"_id, 1.0f, Untouched);
    REQUIRE_FALSE(UnknownAxis);
    CHECK(UnknownAxis.error().Code == core::ErrorCode::NotFound);
    CHECK(UnknownAxis.error().Message.find("Vehicle:throttle") != std::string::npos);
}

TEST_CASE("Skeletal asset loading, locomotion blend space, state transition, and 2-bone IK", "[anim][asset]") {
    using namespace plana;

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR}));

    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    const asset::MeshLease MeshH = Assets.LoadMeshSync("engine://models/ual_mannequin/mesh_0");
    const asset::SkeletonLease MeshSkeletonH = Assets.LoadSkeletonSync("engine://models/ual_mannequin/skeleton");
    const asset::SkeletonLease SkeletonH = Assets.LoadSkeletonSync("engine://models/mpfb2_human/skeleton");
    const asset::AnimationLease IdleH = Assets.LoadAnimationSync("engine://models/mpfb2_human/anim_Idle");
    const asset::AnimationLease WalkH = Assets.LoadAnimationSync("engine://models/mpfb2_human/anim_WalkFwd");
    const asset::AnimationLease RunH = Assets.LoadAnimationSync("engine://models/mpfb2_human/anim_RunFwd");

    REQUIRE(MeshH.IsValid());
    REQUIRE(MeshSkeletonH.IsValid());
    REQUIRE(SkeletonH.IsValid());
    REQUIRE(IdleH.IsValid());
    REQUIRE(WalkH.IsValid());
    REQUIRE(RunH.IsValid());

    const auto MeshData = Assets.GetMesh(MeshH);
    const auto MeshSkeletonData = Assets.GetSkeleton(MeshSkeletonH);
    const auto SkeletonData = Assets.GetSkeleton(SkeletonH);
    REQUIRE(MeshData != nullptr);
    REQUIRE(MeshSkeletonData != nullptr);
    REQUIRE(SkeletonData != nullptr);

    // Verify cooked skinning vertex stream integrity (standard mannequin mesh on its own skeleton).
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

    // Verify the AnimationEngine blend space (idle -> run) & custom state transition.
    world::World World;
    anim::AnimationEngine AnimationEngine;
    AnimationEngine.GetAnimationGraphs().SetFileSystem(&Vfs);
    anim::AnimationEngine::RegisterComponents(World);

    const world::EntityId Player = World.Spawn("Mannequin");
    World.AddOrReplace<world::MeshComponent>(Player);
    auto& SkeletonMesh = World.AddOrReplace<anim::SkinnedMeshComponent>(Player, anim::SkinnedMeshComponent{});
    SkeletonMesh.SkeletonAssetPath = core::SkeletonPath("engine://models/mpfb2_human/skeleton");
    World.AddOrReplace<anim::AnimatorComponent>(Player, anim::AnimatorComponent{});
    auto& GraphPlayer = World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Player);
    GraphPlayer.Graph = core::AnimationGraphPath(test::BlendSpaceGraph);
    World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(character::CharacterWrite, Player).LocomotionSpeedMps = 0.0f;

    test::RunAnimationTick(AnimationEngine, World, Assets, Jobs, 0.1f);
    const auto IdlePalette = plana::anim::FindSkinningPalette(World, Player);
    REQUIRE(IdlePalette.size() == JointCount);
    const plana::core::Mat4 IdleThighMatrix = IdlePalette[static_cast<usize>(ThighIndex)];

    World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(character::CharacterWrite, Player).LocomotionSpeedMps =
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

    // Transition into a custom state the graph does not have (OverrideClipPath plays) and step until the transition
    // has faded.
    GraphPlayer.OverrideClipPath = core::AnimationClipPath("engine://models/mpfb2_human/anim_RunFwd");
    GraphPlayer.CustomStateName = "RunOverride";
    for (plana::i32 StepIndex = 0; StepIndex < 15; ++StepIndex) {
        test::RunAnimationTick(AnimationEngine, World, Assets, Jobs, 1.0f / 60.0f);
    }
    const auto OverridePalette = plana::anim::FindSkinningPalette(World, Player);
    REQUIRE(OverridePalette.size() == JointCount);

    // Verify analytic 2-Bone IK converges the left foot (thigh -> calf -> foot) onto target.
    const auto IdleClip = Assets.GetAnimationEngine(IdleH);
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

    REQUIRE(anim::SolveTwoBoneIk(*SkeletonData, LocalPoses, ModelMatrices, SkinMatrices, IkTarget));
    const plana::core::Vec3 SolvedFootPosition{ModelMatrices[static_cast<usize>(FootIndex)][3]};
    const f32 PositionError = glm::length(SolvedFootPosition - DesiredFootPosition);
    CHECK(PositionError < 2.0e-3f);
}

TEST_CASE("TwoBoneIk pre-bent limb convergence, pole twist, NaN clip safety, and handle retention", "[anim][ik]") {
    using namespace plana;

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR}));

    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    // 1. Pre-bent knee IK convergence + pole vector alignment (+X vs forward -Z pole).
    {
        const asset::SkeletonLease SkeletonH = Assets.LoadSkeletonSync("engine://models/mpfb2_human/skeleton");
        const asset::AnimationLease WalkH = Assets.LoadAnimationSync("engine://models/mpfb2_human/anim_WalkFwd");
        REQUIRE(SkeletonH.IsValid());
        REQUIRE(WalkH.IsValid());

        const auto SkeletonData = Assets.GetSkeleton(SkeletonH);
        const auto WalkClip = Assets.GetAnimationEngine(WalkH);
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

        // Sample Walk clip at mid-stride where the knee is already pre-bent, plus force an
        // explicit 50-degree knee bend to stress non-straight initial interior angles.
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

        REQUIRE(anim::SolveTwoBoneIk(*SkeletonData, LocalPoses, ModelMatrices, SkinMatrices, IkTarget));
        const plana::core::Vec3 SolvedKneeForward{ModelMatrices[Calf][3]};
        const plana::core::Vec3 SolvedFootForward{ModelMatrices[Foot][3]};
        CHECK(glm::length(SolvedFootForward - DesiredFootPosition) < 2.0e-3f);
        CHECK(SolvedKneeForward.z < HipPosition.z - 0.05f);  // Forward is -Z.

        // Now solve with PoleVectorModelDirection pointing +X and verify knee swings toward +X while
        // keeping the end effector locked on DesiredFootPosition.
        IkTarget.PoleVectorModelDirection = plana::core::Vec3{1.0f, 0.0f, 0.0f};
        REQUIRE(anim::SolveTwoBoneIk(*SkeletonData, LocalPoses, ModelMatrices, SkinMatrices, IkTarget));
        const plana::core::Vec3 SolvedKneeRight{ModelMatrices[Calf][3]};
        const plana::core::Vec3 SolvedFootRight{ModelMatrices[Foot][3]};
        CHECK(glm::length(SolvedFootRight - DesiredFootPosition) < 2.0e-3f);
        CHECK(SolvedKneeRight.x > HipPosition.x + 0.05f);

        // 2. NaN and +Inf sample times must never crash or produce non-finite transforms.
        anim::SampleAnimationClip(*SkeletonData, *WalkClip, std::numeric_limits<f32>::quiet_NaN(), true, LocalPoses);
        for (const anim::JointLocalTransform& Joint : LocalPoses) {
            CHECK(std::isfinite(Joint.Translation.x));
            CHECK(std::isfinite(Joint.Rotation.w));
        }
        anim::SampleAnimationClip(*SkeletonData, *WalkClip, std::numeric_limits<f32>::infinity(), false, LocalPoses);
        for (const anim::JointLocalTransform& Joint : LocalPoses) {
            CHECK(std::isfinite(Joint.Translation.x));
            CHECK(std::isfinite(Joint.Rotation.w));
        }

        (void)Assets.CollectUnreferenced();
    }

    // 3. AnimationEngine retains Skeleton & Animation handles across CollectUnreferenced() and
    // releases them when the entity is destroyed.
    world::World World;
    anim::AnimationEngine AnimationEngine;
    AnimationEngine.GetAnimationGraphs().SetFileSystem(&Vfs);
    anim::AnimationEngine::RegisterComponents(World);

    const world::EntityId Npc = World.Spawn("RetainedNpc");
    World.AddOrReplace<world::MeshComponent>(Npc);
    auto& NpcMesh = World.AddOrReplace<anim::SkinnedMeshComponent>(Npc, anim::SkinnedMeshComponent{});
    NpcMesh.SkeletonAssetPath = core::SkeletonPath("engine://models/mpfb2_human/skeleton");
    World.AddOrReplace<anim::AnimatorComponent>(Npc, anim::AnimatorComponent{});
    auto& NpcGraphPlayer = World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Npc);
    NpcGraphPlayer.Graph = core::AnimationGraphPath(test::BlendSpaceGraph);
    NpcGraphPlayer.OverrideClipPath = core::AnimationClipPath("engine://models/mpfb2_human/anim_RunFwd");
    NpcGraphPlayer.CustomStateName = "RunOverride";

    // Step 0 should start directly in RunOverride (no transition from Grounded) and
    // retain asset handles inside AnimationEngine.
    test::RunAnimationTick(AnimationEngine, World, Assets, Jobs, 1.0f / 60.0f);
    CHECK(Assets.CollectUnreferenced() == 0u);
    REQUIRE_FALSE(plana::anim::FindSkinningPalette(World, Npc).empty());

    // The next prepare stage drops the caches of despawned entities, releasing their leases.
    REQUIRE(World.Despawn(Npc));
    test::RunAnimationTick(AnimationEngine, World, Assets, Jobs, 1.0f / 60.0f);
    CHECK(Assets.CollectUnreferenced() >= 2u);
}

TEST_CASE("Reading an input action or axis no context defines fails an assert", "[platform][input][guardrails]") {
#if !defined(NDEBUG) || defined(PLANA_ENABLE_ASSERTS)
    std::vector<std::string> Messages;
    plana::core::SetAssertionHandler([&Messages](const plana::core::AssertionInfo& Info) {
        Messages.emplace_back(Info.Message);
        return plana::core::AssertionAction::Ignore;
    });

    plana::platform::InputBindingsParams Bindings{};
    plana::platform::InputActionMap ActionMap;
    plana::platform::InputContextBindings Mount{};
    Mount.Actions["boost"_id] = {{plana::platform::KeyCode::KeyB}};
    plana::platform::InputAxisBinding Throttle{};
    Throttle.UseRightTrigger = true;
    Mount.Axes["throttle"_id] = Throttle;
    Bindings.Contexts["Mount"_id] = std::move(Mount);

    const plana::platform::ResolvedInputActions Resolved =
        ActionMap.Evaluate(Bindings, 1, plana::platform::InputFrame{});
    // Names of an inactive context are known: they read as released / 0 without an assert.
    CHECK_FALSE(Resolved.IsActionDown("boost"_id));
    CHECK(Resolved.GetAxis("throttle"_id) == 0.0f);
    CHECK_FALSE(Resolved.WasActionPressed("jump"_id));
    CHECK(Messages.empty());

    // A typo is reported instead of silently reading as released / 0.
    CHECK_FALSE(Resolved.IsActionDown("bost"_id));
    CHECK(Resolved.GetAxis("throtle"_id) == 0.0f);
    REQUIRE(Messages.size() == 2u);
    CHECK(Messages[0].find("bost") != std::string::npos);
    CHECK(Messages[1].find("throtle") != std::string::npos);

    plana::core::ResetAssertionHandler();
#else
    SUCCEED("asserts are compiled out in this build");
#endif
}

namespace {

// One joint whose translation x follows x = t^2 (keys every KeySpacingSec over one second).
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
    // Halfway between keys at 0.5 and 0.5 + spacing: a straight line lies above the parabola by spacing^2 / 4, the
    // curve through the neighbouring keys hits it.
    const plana::f32 Captured = 1.0f / 30.0f;
    const plana::f32 Mid = 0.5f + (Captured * 0.5f);
    const plana::asset::AnimationAssetData CapturedClip = MakeParabolaClip(Captured);
    CHECK(SampleParabolaX(CapturedClip, Mid) == Catch::Approx(Mid * Mid).margin(1e-5));
    // On a key the curve passes through it.
    CHECK(SampleParabolaX(CapturedClip, 0.5f) == Catch::Approx(0.25f).margin(1e-5));

    for (const plana::f32 Spacing : {1.0f / 60.0f, 1.0f / 10.0f}) {
        const plana::f32 Between = 0.5f + (Spacing * 0.5f);
        const plana::f32 Straight = ((0.5f * 0.5f) + ((0.5f + Spacing) * (0.5f + Spacing))) * 0.5f;
        CHECK(SampleParabolaX(MakeParabolaClip(Spacing), Between) == Catch::Approx(Straight).margin(1e-5));
    }
}

TEST_CASE("Distant animators run at half and quarter rate; a stage waits for the stage before it", "[anim][lod]") {
    using namespace plana;

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    SECTION("distance throttling") {
        world::World World;
        anim::AnimationEngine Animation;
        Animation.GetAnimationGraphs().SetFileSystem(&Vfs);
        anim::AnimationEngine::RegisterComponents(World);
        const anim::AnimationLodThrottleConfig Throttle{
            .Enabled = true,
            .HalfRateDistanceM = 28.0f,
            .QuarterRateDistanceM = 55.0f,
        };
        Animation.SetLodThrottleConfig(Throttle);
        Animation.SetViewerWorldPosition(plana::core::WorldPosition64{0.0, 0.0, 0.0});
        // Near the viewer, exactly at the half-rate distance and exactly at the quarter-rate distance.
        for (const f64 DistanceM : {0.0, 28.0, 55.0}) {
            const world::EntityId Npc = World.Spawn("ThrottledNpc");
            World.AddOrReplace<world::TransformComponent>(Npc).Position = core::WorldPosition64{0.0, 0.0, DistanceM};
            World.AddOrReplace<world::MeshComponent>(Npc);
            World.AddOrReplace<anim::SkinnedMeshComponent>(Npc).SkeletonAssetPath =
                core::SkeletonPath("engine://models/mpfb2_human/skeleton");
            World.AddOrReplace<anim::AnimatorComponent>(Npc);
            World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Npc).Graph =
                core::AnimationGraphPath(test::BlendSpaceGraph);
        }
        // The first tick evaluates everyone (no pose yet to hold).
        test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);
        CHECK(Animation.Inspect()["last_throttled_entities"].AsU32().value_or(99u) == 0u);

        // Over four ticks the half-rate animator skips two and the quarter-rate one three.
        u32 ThrottledSum = 0;
        for (i32 Tick = 0; Tick < 4; ++Tick) {
            test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);
            ThrottledSum += Animation.Inspect()["last_throttled_entities"].AsU32().value_or(99u);
        }
        CHECK(ThrottledSum == 5u);
        CHECK(Animation.Inspect()["steps_executed"].AsU64().value_or(0ULL) == 5ULL);

        // A zero-dt refresh evaluates everyone and does not move the throttle phase.
        test::RunAnimationTick(Animation, World, Assets, Jobs, 0.0f);
        CHECK(Animation.Inspect()["last_throttled_entities"].AsU32().value_or(99u) == 0u);
        CHECK(Animation.Inspect()["steps_executed"].AsU64().value_or(0ULL) == 5ULL);
    }

    SECTION("stage order") {
        world::World World;
        anim::AnimationEngine Animation;
        anim::AnimationEngine::RegisterComponents(World);
        const world::EntityId Statue = World.Spawn("BindPoseStatue");
        World.AddOrReplace<world::TransformComponent>(Statue);
        World.AddOrReplace<world::MeshComponent>(Statue);
        World.AddOrReplace<anim::SkinnedMeshComponent>(Statue).SkeletonAssetPath =
            core::SkeletonPath("engine://models/mpfb2_human/skeleton");

        // With anim.state turned off, anim.pose and anim.finish (which needs the pose) leave the entity unposed.
        World.SetService(Assets);
        World.SetService(Jobs);
        World.SetResource(world::FixedTime{.Deterministic = true});
        world::SystemScheduler Systems;
        REQUIRE(anim::AddAnimationSystems(Systems, World, Animation));
        REQUIRE(Systems.SetSystemEnabled("anim.state", false));
        REQUIRE(Systems.Build());
        world::SystemContext Context{.TargetWorld = &World, .Stage = world::SystemStage::Animation};
        REQUIRE(Systems.RunStage(world::SystemStage::Animation, Context));
        CHECK(plana::anim::FindModelSpaceMatrices(World, Statue).empty());

        // Every stage in order poses it (the bind pose: it has no Animator).
        test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);
        CHECK_FALSE(plana::anim::FindModelSpaceMatrices(World, Statue).empty());
    }
}

TEST_CASE("Auto blink closes and opens the eyes over its duration, once per interval", "[anim][expression]") {
    using namespace plana;

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));
    world::World World;
    anim::AnimationEngine Animation;
    anim::AnimationEngine::RegisterComponents(World);
    const world::EntityId Face = World.Spawn("BlinkingFace");
    World.AddOrReplace<world::TransformComponent>(Face);
    World.AddOrReplace<world::MeshComponent>(Face);
    World.AddOrReplace<anim::SkinnedMeshComponent>(Face).SkeletonAssetPath =
        core::SkeletonPath("engine://models/mpfb2_human/skeleton");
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
    // A quarter into the blink the eyes are sin(pi / 4) closed.
    test::RunAnimationTick(Animation, World, Assets, Jobs, 0.05f);
    const auto BlinkTimerSec = [&] {
        const auto* Run = World.TryGet<anim::AnimatorRuntimeComponent>(Face);
        REQUIRE(Run != nullptr);
        return Run->BlinkTimerSec;
    };
    CHECK(BlinkTimerSec() == Catch::Approx(0.05f).margin(1e-5));
    CHECK(BlinkWeight() == Catch::Approx(0.70710678f).margin(0.01));
    // After the blink the eyes stay open until the next interval.
    test::RunAnimationTick(Animation, World, Assets, Jobs, 0.25f);
    CHECK(BlinkTimerSec() == Catch::Approx(0.30f).margin(1e-5));
    CHECK(BlinkWeight() == Catch::Approx(0.0f).margin(1e-3));
    // The timer wraps at the interval.
    test::RunAnimationTick(Animation, World, Assets, Jobs, 0.75f);
    CHECK(BlinkTimerSec() == Catch::Approx(0.05f).margin(1e-4));
}
