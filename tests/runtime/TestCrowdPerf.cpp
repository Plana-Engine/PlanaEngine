// CPU cost of a survivors-like crowd: N enemies chasing one player, by how an enemy is built. Only logs times.
// Environment: PLANA_CROWD_KINDS (comma list), PLANA_CROWD_COUNTS (comma list), PLANA_CROWD_GPU=1 (draw too),
// PLANA_CROWD_REWIND=1 (keep the editor's rewind keyframes), PLANA_CROWD_NO_LOD=1 (every pose every tick),
// PLANA_CROWD_FRAME_HZ=144 (frames drawn between ticks, poses blended),
// PLANA_CROWD_CAPTURE=<file.ppm>.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <numbers>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "TestRuntimeConfig.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/gameplay/GameModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/platform/Process.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

using Clock = std::chrono::steady_clock;

[[nodiscard]] f64 MsSince(Clock::time_point Start) {
    return std::chrono::duration<f64, std::milli>(Clock::now() - Start).count();
}

[[nodiscard]] std::string EnvOr(const char* Name, std::string Default) {
    std::string Value = platform::ReadEnvironmentVariable(Name);
    return Value.empty() ? std::move(Default) : Value;
}

[[nodiscard]] std::vector<std::string> SplitList(const std::string& Text) {
    std::vector<std::string> Parts;
    std::stringstream Stream(Text);
    for (std::string Part; std::getline(Stream, Part, ',');) {
        Parts.push_back(Part);
    }
    return Parts;
}

enum class CrowdMove : u8 {
    Straight = 0,  // walks at the player, enemies overlap
    Grid = 1,  // walks at the player and is pushed out of its neighbors (uniform grid, no physics)
    Body = 2,  // a dynamic physics capsule whose velocity is set each tick
    Character = 3,  // the engine's CharacterController
};

struct CrowdEnemyComponent {
    CrowdMove Move = CrowdMove::Straight;
    f32 SpeedMps = 2.5f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<CrowdEnemyComponent>("Crowd benchmark enemy")
                                                           .Field("Move", &CrowdEnemyComponent::Move)
                                                           .Field("SpeedMps", &CrowdEnemyComponent::SpeedMps)
                                                           .Build();
        return Descriptor;
    }
};

using SteerWorld = gameplay::GameWorld<
    world::Reads<CrowdEnemyComponent, world::FixedTime, physics::RigidBodyRuntimeComponent>,
    world::Writes<world::TransformComponent, physics::CharacterMoveInputComponent>,
    world::Sends<physics::SetBodyVelocityRequest>>;

[[nodiscard]] core::Vec2 PlayerPosition(const world::FixedTime& Time) {
    const f64 Angle = static_cast<f64>(Time.Tick) * Time.StepSec * 3.0 / 15.0;
    return core::Vec2{static_cast<f32>(std::cos(Angle) * 15.0), static_cast<f32>(std::sin(Angle) * 15.0)};
}

struct GridAgent {
    world::EntityId Entity{};
    core::Vec2 Position{0.0f, 0.0f};
    core::Vec2 Push{0.0f, 0.0f};
};

constexpr f32 AgentRadiusM = 0.35f;

void PushOutOfNeighbors(std::vector<GridAgent>& Agents) {
    constexpr f32 CellM = AgentRadiusM * 2.0f;
    const auto CellOf = [](f32 Value) {
        return static_cast<i32>(std::floor(Value / CellM));
    };
    const auto KeyOf = [](i32 X, i32 Z) {
        return (static_cast<u64>(static_cast<u32>(X)) << 32u) | static_cast<u64>(static_cast<u32>(Z));
    };
    std::vector<std::pair<u64, u32>> Cells;
    Cells.reserve(Agents.size());
    for (u32 Index = 0; Index < Agents.size(); ++Index) {
        Cells.emplace_back(KeyOf(CellOf(Agents[Index].Position.x), CellOf(Agents[Index].Position.y)), Index);
    }
    std::ranges::sort(Cells);
    std::unordered_map<u64, std::pair<u32, u32>> Ranges;
    Ranges.reserve(Cells.size());
    for (u32 Begin = 0; Begin < Cells.size();) {
        u32 End = Begin;
        while (End < Cells.size() && Cells[End].first == Cells[Begin].first) {
            ++End;
        }
        Ranges.emplace(Cells[Begin].first, std::pair{Begin, End});
        Begin = End;
    }
    for (u32 Index = 0; Index < Agents.size(); ++Index) {
        GridAgent& Agent = Agents[Index];
        const i32 X = CellOf(Agent.Position.x);
        const i32 Z = CellOf(Agent.Position.y);
        for (i32 Dx = -1; Dx <= 1; ++Dx) {
            for (i32 Dz = -1; Dz <= 1; ++Dz) {
                const auto Found = Ranges.find(KeyOf(X + Dx, Z + Dz));
                if (Found == Ranges.end()) {
                    continue;
                }
                for (u32 At = Found->second.first; At < Found->second.second; ++At) {
                    const u32 Other = Cells[At].second;
                    const core::Vec2 Apart = Agent.Position - Agents[Other].Position;
                    const f32 DistanceSquared = glm::dot(Apart, Apart);
                    if (Other == Index || DistanceSquared >= CellM * CellM || DistanceSquared < 1e-8f) {
                        continue;
                    }
                    const f32 Distance = std::sqrt(DistanceSquared);
                    Agent.Push += Apart / Distance * ((CellM - Distance) * 0.5f);
                }
            }
        }
    }
}

void SteerCrowd(SteerWorld& World) {
    const world::FixedTime& Time = World.GetResource<world::FixedTime>();
    if (Time.IsPaused()) {
        return;
    }
    const core::Vec2 Player = PlayerPosition(Time);
    std::vector<GridAgent> Agents;
    World.Each<CrowdEnemyComponent, world::TransformComponent>(
        [&](world::EntityId Entity, const CrowdEnemyComponent& Enemy, const world::TransformComponent& Transform) {
            const core::Vec2 At{static_cast<f32>(Transform.Position.X), static_cast<f32>(Transform.Position.Z)};
            const core::Vec2 ToPlayer = Player - At;
            const f32 Distance = glm::length(ToPlayer);
            const core::Vec2 Direction = Distance > 1.0f ? ToPlayer / Distance : core::Vec2{0.0f, 0.0f};
            const core::Vec2 Velocity = Direction * Enemy.SpeedMps;
            switch (Enemy.Move) {
                case CrowdMove::Character:
                    if (auto* const Input = World.TryGet<physics::CharacterMoveInputComponent>(Entity)) {
                        // Yaw 0 faces -Z, so forward input is -Z.
                        Input->MoveInput = core::Vec2{Direction.x, -Direction.y};
                        Input->MoveSpeedMps = Enemy.SpeedMps;
                    }
                    return;
                case CrowdMove::Body: {
                    const auto* const Body = World.TryGet<physics::RigidBodyRuntimeComponent>(Entity);
                    const f32 Fall = Body != nullptr ? Body->LinearVelocityMps.y : 0.0f;
                    World.SendRequest(
                        physics::SetBodyVelocityRequest{
                            .Target = World.MakeRef(Entity),
                            .LinearVelocityMps = core::Vec3{Velocity.x, Fall, Velocity.y},
                        }
                    );
                    return;
                }
                case CrowdMove::Straight:
                case CrowdMove::Grid: {
                    world::TransformComponent Moved = Transform;
                    Moved.Position = Transform.Position.Translated(
                        core::Vec3{Velocity.x * Time.DeltaSec, 0.0f, Velocity.y * Time.DeltaSec}
                    );
                    if (Distance > 1.0f) {
                        Moved.Rotation =
                            glm::angleAxis(core::YawOf(core::Vec3{Direction.x, 0.0f, Direction.y}), core::Axis::Up);
                    }
                    World.Set(Entity, Moved);
                    if (Enemy.Move == CrowdMove::Grid) {
                        Agents.push_back(GridAgent{.Entity = Entity, .Position = At + Velocity * Time.DeltaSec});
                    }
                    return;
                }
            }
        }
    );
    if (Agents.empty()) {
        return;
    }
    PushOutOfNeighbors(Agents);
    for (const GridAgent& Agent : Agents) {
        world::TransformComponent Moved = *std::as_const(World).TryGet<world::TransformComponent>(Agent.Entity);
        Moved.Position = Moved.Position.Translated(core::Vec3{Agent.Push.x, 0.0f, Agent.Push.y});
        World.Set(Agent.Entity, Moved);
    }
}

class CrowdModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "crowd";
    }
    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterComponent<CrowdEnemyComponent>();
    }
    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        Systems.Add({.Name = "crowd.steer", .Stage = world::SystemStage::Input}, SteerCrowd);
    }
};

struct CrowdKind {
    std::string Name;
    std::string Components;
};

constexpr std::string_view CapsuleMesh = R"("Mesh":{"mesh_asset_path":"engine://primitives/capsule"})";
constexpr std::string_view SkinnedMesh =
    R"("Mesh":{"mesh_asset_path":"engine://models/ual_mannequin/mesh_0"},)"
    R"("SkinnedMesh":{"avatar_asset_path":"engine://models/ual_mannequin/avatar",)"
    R"("skeleton_asset_path":"engine://models/ual_mannequin/skeleton"},"Animator":{})";
constexpr std::string_view WalkClip =
    R"("AnimationClipPlayer":{"clip_asset_path":"engine://models/mpfb2_human/anim_WalkFast"})";
constexpr std::string_view Graph =
    R"("AnimationGraphPlayer":{"graph":"engine://animation_graphs/humanoid_blend_space.animgraph.json"})";
// The third-person sample's player tuning is close to the defaults, so the defaults stand in for it.
constexpr std::string_view FullBody =
    R"("CrouchPose":{},"FootLock":{},"FootPlacement":{},"LocomotionLean":{},"StrideWarping":{})";

[[nodiscard]] std::vector<CrowdKind> MakeKinds() {
    return {
        {"straight", std::format(R"("CrowdEnemy":{{"move":"Straight"}},{})", CapsuleMesh)},
        {"grid", std::format(R"("CrowdEnemy":{{"move":"Grid"}},{})", CapsuleMesh)},
        {"body",
         std::format(
             R"("CrowdEnemy":{{"move":"Body"}},"RigidBody":{{}},)"
             R"("LockedAxes":{{"lock_rotation_x":true,"lock_rotation_y":true,"lock_rotation_z":true}},)"
             R"("Collider":{{"shape":"Capsule","radius_m":0.35,"half_height_m":0.55,"local_offset_m":[0,0.9,0]}},{})",
             CapsuleMesh
         )},
        {"character",
         std::format(
             R"("CrowdEnemy":{{"move":"Character"}},"CharacterController":{{}},"CharacterMoveInput":{{}},{})",
             CapsuleMesh
         )},
        {"grid_clip", std::format(R"("CrowdEnemy":{{"move":"Grid"}},{},{})", SkinnedMesh, WalkClip)},
        {"grid_graph", std::format(R"("CrowdEnemy":{{"move":"Grid"}},{},{})", SkinnedMesh, Graph)},
        {"full",
         std::format(
             R"("CrowdEnemy":{{"move":"Character"}},"CharacterController":{{}},"CharacterMoveInput":{{}},{},{},{})",
             SkinnedMesh,
             Graph,
             FullBody
         )},
    };
}

[[nodiscard]] std::filesystem::path WriteGameContent() {
    const std::filesystem::path Root = std::filesystem::temp_directory_path() / "plana_crowd_perf";
    std::filesystem::create_directories(Root / "prefabs");
    for (const CrowdKind& Kind : MakeKinds()) {
        std::ofstream File(Root / "prefabs" / (Kind.Name + ".prefab.json"));
        File << std::format(
            R"({{"schema_version":5,"scene_name":"{0}","entities":[{{"name":"{0}","components":{{"Transform":{{}},{1}}}}}]}})",
            Kind.Name,
            Kind.Components
        );
    }
    return Root;
}

void SpawnStage(world::World& World) {
    const world::EntityId Ground = World.Spawn("Ground");
    World.AddOrReplace<world::TransformComponent>(
        Ground,
        world::TransformComponent{.Scale = core::Vec3{400.0f, 1.0f, 400.0f}}
    );
    physics::ColliderComponent Collider{};
    Collider.LocalOffsetM = core::Vec3{0.0f, -0.5f, 0.0f};
    World.AddOrReplace<physics::ColliderComponent>(Ground, Collider);
    World.AddOrReplace<world::MeshComponent>(Ground).MeshAssetPath = core::MeshPath("engine://primitives/plane");

    const world::EntityId Camera = World.Spawn("Camera");
    world::TransformComponent Eye{.Position = core::WorldPosition64{0.0, 40.0, 30.0}};
    Eye.SetLookAt(core::WorldPosition64{0.0, 0.0, 0.0});
    World.AddOrReplace<world::TransformComponent>(Camera, Eye);
    World.AddOrReplace<world::CameraComponent>(Camera);

    const world::EntityId Sun = World.Spawn("Sun");
    world::TransformComponent SunPose{.Position = core::WorldPosition64{30.0, 60.0, 20.0}};
    SunPose.SetLookAt(core::WorldPosition64{0.0, 0.0, 0.0});
    World.AddOrReplace<world::TransformComponent>(Sun, SunPose);
    World.AddOrReplace<world::DirectionalLightComponent>(Sun);
    World.AddOrReplace<world::EnvironmentComponent>(Sun);
}

void SpawnCrowd(world::World& World, const std::string& Kind, u32 Count, u32 FirstIndex) {
    const core::PrefabPath Prefab(std::format("game://prefabs/{}.prefab.json", Kind));
    for (u32 Index = FirstIndex; Index < FirstIndex + Count; ++Index) {
        // A sunflower disc: about one enemy per 1.8 square meters, whatever the count.
        const f64 Radius = 6.0 + 0.75 * std::sqrt(static_cast<f64>(Index));
        const f64 Angle = static_cast<f64>(Index) * 2.399963;
        (void)World.GetCommands().SpawnPrefab(
            Prefab,
            world::PrefabSpawnOptions{
                .Position = core::WorldPosition64{Radius * std::cos(Angle), 0.0, Radius * std::sin(Angle)},
                .Name = {},
                .RootSetters = {},
            }
        );
    }
}

[[nodiscard]] std::map<std::string, f64> ReadTotals(const runtime::Runtime& Engine) {
    std::map<std::string, f64> Totals;
    for (const runtime::SystemTimingInfo& Info : Engine.GetSystemsByTotalTime(1000)) {
        Totals[std::format("sys {}", Info.Name)] = Info.Timing.TotalMs;
    }
    for (const world::SystemStage Stage : world::StagesOf<world::SystemStage>) {
        Totals[std::format("stage {}", core::EnumName(Stage))] =
            Engine.GetStats().StageTimings[static_cast<usize>(Stage)].TotalMs;
    }
#if !defined(PLANA_ENABLE_TRACY)
    for (const core::ScopeSum* Sum = core::ScopeSum::Head.load(); Sum != nullptr; Sum = Sum->Next) {
        Totals[std::format("scope {}", Sum->Name)] += static_cast<f64>(Sum->TotalNs.load()) / 1.0e6;
    }
#endif
    return Totals;
}

void MeasureCrowd(const std::filesystem::path& GameContent, const std::string& Kind, u32 Count) {
    const bool Gpu = EnvOr("PLANA_CROWD_GPU", "0") == "1";
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-crowd-perf");
    CrowdModule Module;
    Config.GameModule = &Module;
    Config.GameContentRootDirectory = GameContent.string();
    if (EnvOr("PLANA_CROWD_REWIND", "0") == "0") {
        Config.InputRecording = runtime::InputRecordingMode::InputOnly;
    }
    if (const f64 FrameHz = std::stod(EnvOr("PLANA_CROWD_FRAME_HZ", "0")); FrameHz > 0.0) {
        Config.DeterministicFrameDeltaSec = 1.0 / FrameHz;
    }
    Config.EnableAudioDevice = false;
    if (Gpu) {
        Config.Graphics = runtime::GraphicsMode::Enabled;
        Config.EnableGpuValidation = false;
        Config.Window.Width = static_cast<u32>(std::stoul(EnvOr("PLANA_CROWD_WIDTH", "320")));
        Config.Window.Height = Config.Window.Width * 9u / 16u;
    }
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    if (EnvOr("PLANA_CROWD_NO_LOD", "0") == "1") {
        REQUIRE(Engine.PatchTuning("animation", core::Json{{"enable_lod_throttling", false}}).has_value());
    }
    world::World& World = Engine.GetWorld();
    SpawnStage(World);
    REQUIRE(Engine.StepFrames(2) == 2);

    const auto SpawnStart = Clock::now();
    SpawnCrowd(World, Kind, Count, 0);
    REQUIRE(Engine.StepFrames(1) == 1);
    const f64 SpawnMs = MsSince(SpawnStart);

    // Let assets load, bodies settle and the crowd close in; then measure up to 120 frames or 15 seconds.
    const auto WarmupStart = Clock::now();
    for (u32 Frame = 0; Frame < 90 && MsSince(WarmupStart) < 15'000.0; ++Frame) {
        REQUIRE(Engine.StepFrames(1) == 1);
    }
    u32 Alive = 0;
    World.Each<CrowdEnemyComponent>([&](world::EntityId, const CrowdEnemyComponent&) {
        ++Alive;
    });
    REQUIRE(Alive == Count);

    if (const u32 Loops = static_cast<u32>(std::stoul(EnvOr("PLANA_CROWD_EXTRACT", "0"))); Loops > 0) {
        const auto Start = Clock::now();
        for (u32 Loop = 0; Loop < Loops; ++Loop) {
            const render::RenderScene Scene = Engine.BuildWorldRenderScene({.WaitForAssets = false});
            REQUIRE(!Scene.Objects.empty());
        }
        PLANA_LOG_INFO("CROWD|{}|{}|extract_only|{:.3f}", Kind, Count, MsSince(Start) / Loops);
        Engine.Shutdown();
        return;
    }
    const std::map<std::string, f64> Before = ReadTotals(Engine);
    std::vector<f64> Frames;
    std::array<f64, 2> MsByTick{};
    std::array<u32, 2> FramesByTick{};
    const auto MeasureStart = Clock::now();
    while (Frames.size() < 120 && (Frames.size() < 3 || MsSince(MeasureStart) < 15'000.0)) {
        const auto FrameStart = Clock::now();
        REQUIRE(Engine.StepFrames(1) == 1);
        Frames.push_back(MsSince(FrameStart));
        const usize HasTick = Engine.GetStats().LastFrameTicks > 0u ? 1u : 0u;
        MsByTick[HasTick] += Frames.back();
        ++FramesByTick[HasTick];
    }
    const std::map<std::string, f64> After = ReadTotals(Engine);
    const auto FrameCount = static_cast<f64>(Frames.size());
    f64 Sum = 0.0;
    for (const f64 Ms : Frames) {
        Sum += Ms;
    }
    std::ranges::sort(Frames);
    PLANA_LOG_INFO(
        "CROWD|{}|{}|frame_without_tick|{:.3f}\nCROWD|{}|{}|frame_with_tick|{:.3f}",
        Kind,
        Count,
        MsByTick[0] / std::max(FramesByTick[0], 1u),
        Kind,
        Count,
        MsByTick[1] / std::max(FramesByTick[1], 1u)
    );

    // One wave of 500 more, then 500 gone in one tick.
    const auto WaveStart = Clock::now();
    SpawnCrowd(World, Kind, 500, Count);
    REQUIRE(Engine.StepFrames(1) == 1);
    const f64 WaveMs = MsSince(WaveStart);
    REQUIRE(Engine.StepFrames(1) == 1);
    std::vector<world::EntityId> Dying;
    World.Each<CrowdEnemyComponent>([&](world::EntityId Entity, const CrowdEnemyComponent&) {
        if (Dying.size() < 500) {
            Dying.push_back(Entity);
        }
    });
    const auto DieStart = Clock::now();
    for (const world::EntityId Entity : Dying) {
        World.GetCommands().Despawn(Entity);
    }
    REQUIRE(Engine.StepFrames(1) == 1);
    const f64 DieMs = MsSince(DieStart);

    f64 MinX = 1e9;
    f64 MaxX = -1e9;
    f64 MinY = 1e9;
    World.Each<CrowdEnemyComponent, world::TransformComponent>(
        [&](world::EntityId, const CrowdEnemyComponent&, const world::TransformComponent& Transform) {
            MinX = std::min(MinX, Transform.Position.X);
            MaxX = std::max(MaxX, Transform.Position.X);
            MinY = std::min(MinY, Transform.Position.Y);
        }
    );

    PLANA_LOG_INFO(
        "CROWD|{}|{}|frame|avg {:.3f}|median {:.3f}|max {:.3f}|frames {}|spawn_all {:.1f}|wave500_frame {:.2f}|"
        "die500_frame {:.2f}|x {:.1f}..{:.1f} miny {:.2f}",
        Kind,
        Count,
        Sum / FrameCount,
        Frames[Frames.size() / 2],
        Frames.back(),
        Frames.size(),
        SpawnMs,
        WaveMs,
        DieMs,
        MinX,
        MaxX,
        MinY
    );
    for (const auto& [Name, TotalMs] : After) {
        const auto Old = Before.find(Name);
        const f64 Ms = (TotalMs - (Old != Before.end() ? Old->second : 0.0)) / FrameCount;
        if (Ms >= 0.005) {
            PLANA_LOG_INFO("CROWD|{}|{}|{}|{:.4f}", Kind, Count, Name, Ms);
        }
    }
    if (Gpu) {
        const render::RenderFrameStats& Stats = Engine.TryGetRenderer()->GetLastFrameStats();
        PLANA_LOG_INFO(
            "CROWD|{}|{}|draw|draw_calls {}|instances {}|triangles {}",
            Kind,
            Count,
            Stats.DrawCalls,
            Stats.InstancesSubmitted,
            Stats.TrianglesSubmitted
        );
        PLANA_LOG_INFO(
            "CROWD|{}|{}|gpu|{}",
            Kind,
            Count,
            core::ToCompactJsonText(Engine.CapturePerformanceSnapshot()["gpu"])
        );
        if (const std::string Capture = EnvOr("PLANA_CROWD_CAPTURE", ""); !Capture.empty()) {
            render::ImageRgba8 Image;
            REQUIRE(Engine.RenderAndCaptureOffscreen(Image));
            std::ofstream File(std::format("{}_{}_{}.ppm", Capture, Kind, Count), std::ios::binary);
            File << std::format("P6\n{} {}\n255\n", Image.Width, Image.Height);
            for (usize At = 0; At + 3 < Image.Pixels.size(); At += 4) {
                File.write(reinterpret_cast<const char*>(&Image.Pixels[At]), 3);
            }
        }
    }
    Engine.Shutdown();
}

}  // namespace

TEST_CASE("Crowd timing by enemy kind and count", "[crowd][perf][.benchmark]") {
    const std::filesystem::path GameContent = WriteGameContent();
    std::vector<std::string> Kinds;
    for (const CrowdKind& Kind : MakeKinds()) {
        Kinds.push_back(Kind.Name);
    }
    if (const std::string Asked = EnvOr("PLANA_CROWD_KINDS", ""); !Asked.empty()) {
        Kinds = SplitList(Asked);
    }
    for (const std::string& Kind : Kinds) {
        for (const std::string& Count : SplitList(EnvOr("PLANA_CROWD_COUNTS", "500,1000,2000,4000"))) {
            MeasureCrowd(GameContent, Kind, static_cast<u32>(std::stoul(Count)));
        }
    }
}
