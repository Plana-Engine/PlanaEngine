#include "RendererState.h"
#include "plana/render/ProceduralGeometry.h"

namespace plana::render {

namespace {

constexpr u32 ParticleMinSlotCapacity = 16384u;
constexpr u64 ParticleMeshMaxInstances = 65536u;
constexpr u32 ParticleMaxSlotCapacity = 1u << 22u;
constexpr u32 ParticleSortBlock = 1024u;
constexpr u32 ParticleSimulateGroupSize = 64u;
constexpr u32 ParticleSortStepGroupSize = 256u;

[[nodiscard]] GpuParticleEmitter MakeGpuParticleEmitter(
    const RenderParticleEmitter& Emitter,
    const core::WorldPosition64& Anchor,
    const core::WorldPosition64& CameraOrigin,
    u32 TextureBindless
) {
    GpuParticleEmitter Gpu{};
    Gpu.AnchorAndDrag = core::Vec4{Anchor.ToCameraRelative(CameraOrigin), std::max(Emitter.DragPerSec, 0.0f)};
    Gpu.SpawnRadiusM = std::max(Emitter.SpawnSphereRadiusM, 0.0f);
    Gpu.ConeHalfAngleRadians = Emitter.ConeHalfAngleRadians;
    Gpu.SpeedAndLifetime =
        core::Vec4{Emitter.SpeedMps.x, Emitter.SpeedMps.y, Emitter.LifetimeSec.x, Emitter.LifetimeSec.y};
    Gpu.SizeAndEmissive = core::Vec4{
        Emitter.SizeM.x,
        Emitter.SizeM.y,
        std::max(Emitter.EmissiveScale, 0.0f),
        std::max(Emitter.VelocityStretchSec, 0.0f),
    };
    Gpu.ColorMin = Emitter.ColorMin;
    Gpu.ColorMax = Emitter.ColorMax;
    Gpu.AccelerationAndTurbulence =
        core::Vec4{Emitter.AccelerationMps2, std::max(Emitter.TurbulenceStrengthMps2, 0.0f)};
    Gpu.TurbulenceScaleM = std::max(Emitter.TurbulenceScaleM, 0.01f);
    Gpu.StandingHeightRatio = std::max(Emitter.StandingHeightRatio, 0.0f);
    const u32 SizeKeyCount = std::min<u32>(Emitter.SizeKeyCount, RenderParticleCurveMaxKeys);
    const u32 ColorKeyCount = std::min<u32>(Emitter.ColorKeyCount, RenderParticleCurveMaxKeys);
    Gpu.SizeKeyCount = SizeKeyCount;
    Gpu.ColorKeyCount = ColorKeyCount;
    Gpu.Flags = (Emitter.Lit ? ParticleFlagLit : 0u) | (Emitter.Additive ? ParticleFlagAdditive : 0u) |
        (Emitter.Ribbon ? ParticleFlagRibbon : 0u) | (Emitter.MeshPath.empty() ? 0u : ParticleFlagMesh) |
        (Emitter.RefractionStrength > 0.0f ? ParticleFlagRefraction : 0u) |
        (Emitter.StandingHeightRatio > 0.0f ? ParticleFlagStanding : 0u);
    Gpu.SelfShadow = std::max(Emitter.SelfShadow, 0.0f);
    for (u32 Key = 0; Key < SizeKeyCount; ++Key) {
        const u32 Lane = (Key % 2u) * 2u;
        Gpu.SizeKeys[Key / 2u][static_cast<i32>(Lane)] = Emitter.SizeKeys[Key].x;
        Gpu.SizeKeys[Key / 2u][static_cast<i32>(Lane + 1u)] = Emitter.SizeKeys[Key].y;
    }
    for (u32 Key = 0; Key < ColorKeyCount; ++Key) {
        Gpu.ColorKeyLifeFractions[Key / 4u][static_cast<i32>(Key % 4u)] = Emitter.ColorKeyLifeFractions[Key];
        Gpu.ColorKeys[Key] = Emitter.ColorKeys[Key];
    }
    Gpu.Rotation = core::Vec4{
        Emitter.RotationRadians.x,
        Emitter.RotationRadians.y,
        Emitter.RotationSpeedRadiansPerSec.x,
        Emitter.RotationSpeedRadiansPerSec.y,
    };
    Gpu.Flipbook = core::Vec4{
        std::max(Emitter.FlipbookFramesPerSec, 0.0f),
        Emitter.FlipbookRandomStartFrame ? 1.0f : 0.0f,
        0.0f,
        0.0f
    };
    Gpu.TextureBindless = TextureBindless;
    Gpu.FlipbookColumns = std::clamp(Emitter.FlipbookColumns, 1u, 0xFFFFu);
    Gpu.FlipbookRows = std::clamp(Emitter.FlipbookRows, 1u, 0xFFFFu);
    if (Emitter.DepthCollision && Emitter.CollisionSurfaceThicknessM > 0.0f) {
        Gpu.DepthCollision = core::Vec4{
            std::clamp(Emitter.CollisionBounce, 0.0f, 1.0f),
            std::clamp(Emitter.CollisionFriction, 0.0f, 1.0f),
            std::clamp(Emitter.CollisionLifetimeLoss, 0.0f, 1.0f),
            Emitter.CollisionSurfaceThicknessM,
        };
    }
    return Gpu;
}

struct ParticleMaskTextures {
    u32 Dissolve = InvalidBindlessIndex;
    u32 Distortion = InvalidBindlessIndex;
    u32 Alpha = InvalidBindlessIndex;
};

void SetParticleMaterial(GpuParticleEmitter& Gpu, const RenderParticleEmitter& Emitter, ParticleMaskTextures Masks) {
    const u32 DissolveKeyCount = Masks.Dissolve == InvalidBindlessIndex
        ? 0u
        : std::min<u32>(Emitter.DissolveKeyCount, RenderParticleCurveMaxKeys);
    Gpu.DissolveMaskBindless = DissolveKeyCount > 0u ? Masks.Dissolve : InvalidBindlessIndex;
    Gpu.DistortionMaskBindless = Masks.Distortion;
    Gpu.DissolveKeyCount = DissolveKeyCount;
    Gpu.AlphaMaskBindless = Masks.Alpha;
    for (u32 Key = 0; Key < DissolveKeyCount; ++Key) {
        const u32 Lane = (Key % 2u) * 2u;
        Gpu.DissolveKeys[Key / 2u][static_cast<i32>(Lane)] = Emitter.DissolveKeys[Key].x;
        Gpu.DissolveKeys[Key / 2u][static_cast<i32>(Lane + 1u)] = Emitter.DissolveKeys[Key].y;
    }
    Gpu.DissolveEdge = core::Vec4{Emitter.DissolveEdgeRadiance, std::clamp(Emitter.DissolveEdgeWidth, 0.0f, 1.0f)};
    Gpu.UvMotion = core::Vec4{Emitter.UvScrollPerSec, Emitter.DistortionScrollPerSec};
    Gpu.Distortion = core::Vec4{
        std::clamp(Emitter.DistortionStrength, 0.0f, 1.0f),
        std::clamp(Emitter.RefractionStrength, 0.0f, 0.2f),
        0.0f,
        0.0f,
    };
    const bool HasMaterial = Gpu.DissolveMaskBindless != InvalidBindlessIndex ||
        Gpu.DistortionMaskBindless != InvalidBindlessIndex || Gpu.AlphaMaskBindless != InvalidBindlessIndex ||
        Emitter.UvScrollPerSec != core::Vec2{0.0f, 0.0f};
    if (HasMaterial) {
        Gpu.Flags |= ParticleFlagMaterial;
    }
}

}  // namespace

void Renderer::ImplState::ReadParticleLiveCounts(u32 RingSlot) {
    ParticleGpuState& State = Particles;
    std::vector<u64>& Keys = State.StatsKeys[RingSlot];
    if (Keys.empty()) {
        return;
    }
    std::vector<u32> Words(Keys.size() + 1u);
    if (!RhiDevice.ReadbackBufferData(State.Stats[RingSlot].GetHandle(), Words.data(), Words.size() * sizeof(u32))) {
        return;
    }
    State.LiveCounts.clear();
    for (usize Index = 0; Index < Keys.size(); ++Index) {
        State.LiveCounts.push_back(RenderParticleLiveCount{.Key = Keys[Index], .Live = Words[Index + 1u]});
    }
    Keys.clear();
}

bool Renderer::ImplState::EnsureParticleBuffers(u32 SlotCapacity, u32 SortCount) {
    ParticleGpuState& State = Particles;
    if (SlotCapacity > 0u && (SlotCapacity != State.Slots.GetCapacity() || !State.StateBuffer.IsValid())) {
        if (!EnsureStorageBuffer(State.StateBuffer, SlotCapacity * sizeof(GpuParticleState), "ParticleState") ||
            !EnsureStorageBuffer(State.DrawBuffer, SlotCapacity * sizeof(GpuParticle), "ParticleSprites")) {
            State.Slots.Reset(0u);
            return false;
        }
        State.Slots.Reset(SlotCapacity);
    }
    const usize SortBytes = usize{2} * std::max(SortCount, ParticleSortBlock) * sizeof(u32);
    if (!EnsureStorageBuffer(State.SortKeyBuffer, SortBytes, "ParticleSortPairs")) {
        return false;
    }
    return true;
}

bool Renderer::ImplState::EnsureParticleRibbonBuffer() {
    const usize Bytes = Particles.Slots.GetCapacity() * sizeof(GpuParticleRibbonSegment);
    return !Particles.FrameHasRibbons || EnsureStorageBuffer(Particles.RibbonBuffer, Bytes, "ParticleRibbonSegments");
}

bool Renderer::ImplState::EnsureParticlePuffBuffer() {
    const usize Bytes = Particles.Slots.GetCapacity() * sizeof(GpuParticlePuff);
    return !Particles.FrameHasSixWayLight || EnsureStorageBuffer(Particles.PuffBuffer, Bytes, "ParticlePuffs");
}

bool Renderer::ImplState::LayOutParticleSlots() {
    ParticleGpuState& State = Particles;
    const std::vector<RenderParticleEmitter>& Emitters = ActiveScene.ParticleEmitters;
    u64 Required = 0;
    for (const RenderParticleEmitter& Emitter : Emitters) {
        Required += std::max(Emitter.MaxParticles, 1u);
    }
    if (Required > ParticleMaxSlotCapacity) {
        PLANA_LOG_WARN("Particles need {} slots (most {}): none drawn", Required, ParticleMaxSlotCapacity);
        return false;
    }
    for (auto& [Key, Range] : State.Ranges) {
        Range.Seen = false;
    }
    for (const RenderParticleEmitter& Emitter : Emitters) {
        const auto Found = State.Ranges.find(Emitter.Key);
        if (Found != State.Ranges.end() && Found->second.Capacity == std::max(Emitter.MaxParticles, 1u)) {
            Found->second.Seen = true;
        }
    }
    for (auto Range = State.Ranges.begin(); Range != State.Ranges.end();) {
        if (Range->second.Seen) {
            ++Range;
            continue;
        }
        State.Slots.Free(Range->second.Offset, Range->second.Capacity);
        Range = State.Ranges.erase(Range);
    }
    const auto AddRanges = [&State, &Emitters]() {
        for (const RenderParticleEmitter& Emitter : Emitters) {
            if (State.Ranges.contains(Emitter.Key)) {
                continue;
            }
            const u32 Capacity = std::max(Emitter.MaxParticles, 1u);
            const std::optional<u32> Offset = State.Slots.Allocate(Capacity);
            if (!Offset.has_value()) {
                return false;
            }
            State.Ranges.emplace(
                Emitter.Key,
                ParticleSlotRange{.Offset = *Offset, .Capacity = Capacity, .Anchor = Emitter.Origin, .Seen = true}
            );
            State.PendingClears.push_back({*Offset, Capacity});
        }
        return true;
    };
    if (AddRanges()) {
        return true;
    }
    const u32 NewCapacity = std::max(
        {State.Slots.GetCapacity(),
         ParticleMinSlotCapacity,
         std::min(std::bit_ceil(static_cast<u32>(Required) * 2u), ParticleMaxSlotCapacity)}
    );
    State.Ranges.clear();
    State.PendingClears.clear();
    if (!EnsureParticleBuffers(NewCapacity, 0u)) {
        return false;
    }
    State.Slots.Reset(NewCapacity);
    return AddRanges();
}

u32 Renderer::ImplState::ResolveParticleTexture(const std::string& TexturePath) {
    if (TexturePath.empty() || Assets == nullptr) {
        return InvalidBindlessIndex;
    }
    return AssetCache.ResolveTexture(*Assets, TexturePath, true);
}

void Renderer::ImplState::BuildParticleEmitters(const CameraData& Camera, u32 RingSlot) {
    ParticleGpuState& State = Particles;
    State.CpuEmitters.clear();
    std::vector<u64>& Keys = State.StatsKeys[RingSlot];
    Keys.clear();
    State.FrameMaxCapacity = 0;
    State.FrameSlotCount = 0;
    State.FrameHasRibbons = false;
    State.FrameHasRefraction = false;
    State.FrameHasSixWayLight = false;
    State.FrameHasMeshes = false;
    std::ranges::fill(State.RunSlotCounts, 0u);
    for (usize Index = 0; Index < ActiveScene.ParticleEmitters.size(); ++Index) {
        const RenderParticleEmitter& Emitter = ActiveScene.ParticleEmitters[Index];
        ParticleSlotRange& Range = State.Ranges.at(Emitter.Key);
        Range.EmitterIndex = static_cast<u32>(Index);
        GpuParticleEmitter Gpu = MakeGpuParticleEmitter(
            Emitter,
            Range.Anchor,
            Camera.WorldOrigin,
            ResolveParticleTexture(Emitter.TexturePath)
        );
        SetParticleMaterial(
            Gpu,
            Emitter,
            {
                .Dissolve = ResolveParticleTexture(Emitter.DissolveTexturePath),
                .Distortion = ResolveParticleTexture(Emitter.DistortionTexturePath),
                .Alpha = ResolveParticleTexture(Emitter.AlphaMaskPath),
            }
        );
        Gpu.FlipbookMotionBindless = ResolveParticleTexture(Emitter.FlipbookMotionPath);
        Gpu.SixWayNegativeBindless = ResolveParticleTexture(Emitter.SixWayNegativePath);
        if (Gpu.SixWayNegativeBindless != InvalidBindlessIndex && Gpu.TextureBindless != InvalidBindlessIndex) {
            Gpu.Flags |= ParticleFlagSixWayLight;
            State.FrameHasSixWayLight = true;
        }
        const u32 Run = State.EmitterRuns[Index];
        Gpu.DrawRun = Run;
        State.FrameHasRibbons = State.FrameHasRibbons || Emitter.Ribbon;
        State.FrameHasRefraction = State.FrameHasRefraction || Emitter.RefractionStrength > 0.0f;
        if (Emitter.MeshPath.empty()) {
            State.RunSlotCounts[Run] += Range.Capacity;
        } else {
            State.FrameHasMeshes = true;
            if (Index < State.MeshInstances.size() && State.MeshInstances[Index].Particles == Range.Capacity) {
                Gpu.FirstMeshInstance = State.MeshInstances[Index].First;
                Gpu.InstancesPerParticle = State.MeshInstances[Index].PerParticle;
            }
        }
        Gpu.SlotOffset = Range.Offset;
        Gpu.Capacity = Range.Capacity;
        State.CpuEmitters.push_back(Gpu);
        Keys.push_back(Emitter.Key);
        State.FrameMaxCapacity = std::max(State.FrameMaxCapacity, Range.Capacity);
        State.FrameSlotCount += Range.Capacity;
    }
}

void Renderer::ImplState::BuildParticleSteps(bool Simulate) {
    ParticleGpuState& State = Particles;
    State.CpuSpawns.clear();
    State.FrameSteps.clear();
    for (const RenderParticleStep& Step : ActiveScene.ParticleSteps) {
        if (!Simulate) {
            break;
        }
        ParticleGpuStep& Gpu = State.FrameSteps.emplace_back(
            ParticleGpuStep{
                .DeltaSec = std::max(Step.DeltaSec, 0.0f),
                .FirstSpawn = static_cast<u32>(State.CpuSpawns.size()),
            }
        );
        for (const RenderParticleSpawn& Spawn : Step.Spawns) {
            const auto Found = State.Ranges.find(Spawn.EmitterKey);
            if (Found == State.Ranges.end() || Spawn.Count == 0u) {
                continue;
            }
            ParticleSlotRange& Range = Found->second;
            const u32 Count = std::min(Spawn.Count, Range.Capacity);
            const f32 AxisLengthSquared = glm::dot(Spawn.Axis, Spawn.Axis);
            const core::Vec3 Axis =
                (AxisLengthSquared > 1e-8f) ? Spawn.Axis / std::sqrt(AxisLengthSquared) : core::Axis::Forward;
            const core::WorldPosition64 PreviousOrigin = Range.HasSpawned ? Range.LastSpawnOrigin : Spawn.Origin;
            State.CpuSpawns.push_back(
                GpuParticleSpawn{
                    .Offset = core::Vec4{Spawn.Origin.ToCameraRelative(Range.Anchor), 0.0f},
                    .PreviousOffset = core::Vec4{PreviousOrigin.ToCameraRelative(Range.Anchor), 0.0f},
                    .Axis = core::Vec4{Axis, 0.0f},
                    .EmitterIndex = Range.EmitterIndex,
                    .FirstParticle = Range.NextParticle,
                    .Count = Count,
                    .Seed = Spawn.Seed,
                }
            );
            Range.LastSpawnOrigin = Spawn.Origin;
            Range.HasSpawned = true;
            Range.NextParticle = (Range.NextParticle + Count) % Range.Capacity;
            ++Gpu.SpawnCount;
            Gpu.MaxSpawnedByOne = std::max(Gpu.MaxSpawnedByOne, Count);
        }
    }
    if (State.FrameSteps.empty()) {
        State.FrameSteps.emplace_back();
    }
    for (const auto& [Key, Range] : State.Ranges) {
        State.CpuEmitters[Range.EmitterIndex].NextParticle = Range.NextParticle;
    }
}

bool Renderer::ImplState::PrepareParticles(const CameraData& Camera, u32 RingSlot) {
    ParticleGpuState& State = Particles;
    ReadParticleLiveCounts(RingSlot);
    State.FrameEmitterCount = 0;
    const bool Simulate = ActiveScene.ParticleFrame != State.LastSimulatedFrame;
    State.LastSimulatedFrame = ActiveScene.ParticleFrame;
    if (ActiveScene.ParticleEmitters.empty()) {
        State.Ranges.clear();
        State.Slots.Reset(State.Slots.GetCapacity());
        State.PendingClears.clear();
        State.LiveCounts.clear();
        return true;
    }
    if (!LayOutParticleSlots()) {
        State.StatsKeys[RingSlot].clear();
        return true;
    }
    BuildParticleEmitters(Camera, RingSlot);
    BuildParticleSteps(Simulate);
    State.FrameSortCount = std::max(ParticleSortBlock, std::bit_ceil(State.FrameSlotCount));
    if (!EnsureParticleBuffers(0u, State.FrameSortCount) || !EnsureParticleRibbonBuffer() ||
        !EnsureParticlePuffBuffer()) {
        return false;
    }
    const usize EmitterBytes = State.CpuEmitters.size() * sizeof(GpuParticleEmitter);
    const usize SpawnBytes = State.CpuSpawns.size() * sizeof(GpuParticleSpawn);
    const usize StatsWords = 1u + State.CpuEmitters.size() + 2u * State.RunSlotCounts.size();
    if (!State.Emitters.Ensure(RhiDevice, EmitterBytes, "ParticleEmitters") ||
        !State.Spawns.Ensure(RhiDevice, SpawnBytes, "ParticleSpawns") ||
        !ClearStatsBuffer(State.Stats[RingSlot], StatsWords, "ParticleStats")) {
        return false;
    }
    State.Emitters.Upload(RhiDevice, RingSlot, State.CpuEmitters.data(), EmitterBytes);
    State.Spawns.Upload(RhiDevice, RingSlot, State.CpuSpawns.data(), SpawnBytes);
    State.FrameEmitterCount = static_cast<u32>(State.CpuEmitters.size());
    return true;
}

void Renderer::ImplState::AppendParticleMeshInstances(FrameState& F) {
    ParticleGpuState& State = Particles;
    State.MeshInstances.assign(ActiveScene.ParticleEmitters.size(), ParticleMeshInstanceRange{});
    State.FrameCameraMove = ActiveScene.Camera.WorldOrigin.ToCameraRelative(
        CameraHistory.HasPreviousCamera ? CameraHistory.PreviousCameraOrigin : ActiveScene.Camera.WorldOrigin
    );
    std::vector<GpuSubmeshDrawSlice> Slices;
    for (usize Index = 0; Index < ActiveScene.ParticleEmitters.size(); ++Index) {
        const RenderParticleEmitter& Emitter = ActiveScene.ParticleEmitters[Index];
        if (Emitter.MeshPath.empty()) {
            continue;
        }
        Slices.clear();
        if (const std::optional<RenderMeshKind> Primitive = FindBuiltinMesh(Emitter.MeshPath)) {
            const bool Checker = Emitter.MaterialPath == BuiltinCheckerMaterialPath;
            GpuSubmeshDrawSlice Slice = AssetCache.GetProceduralSlice(*Primitive, Checker);
            if (!Checker && !Emitter.MaterialPath.empty() && Assets != nullptr) {
                Slice.MaterialIndex = AssetCache.ResolveMaterial(*Assets, Emitter.MaterialPath, false);
                Slice.DoubleSided = AssetCache.IsMaterialDoubleSided(Slice.MaterialIndex);
                Slice.AlphaBlend = AssetCache.IsMaterialAlphaBlend(Slice.MaterialIndex);
            }
            Slices.push_back(Slice);
        } else if (
            Assets == nullptr ||
            !AssetCache.ResolveCookedMesh(*Assets, Emitter.MeshPath, Emitter.MaterialPath, false, Slices)
        ) {
            continue;
        }
        std::erase_if(Slices, [](const GpuSubmeshDrawSlice& Slice) {
            return Slice.AlphaBlend || Slice.Lods[0].IndexCount == 0u;
        });
        const u32 Capacity = std::max(Emitter.MaxParticles, 1u);
        const u64 InstanceCount = static_cast<u64>(Capacity) * Slices.size();
        if (Slices.empty() || InstanceCount > ParticleMeshMaxInstances) {
            if (!Slices.empty()) {
                PLANA_LOG_WARN(
                    "Mesh particles of '{}' need {} instances (most {}): not drawn",
                    Emitter.MeshPath,
                    InstanceCount,
                    ParticleMeshMaxInstances
                );
            }
            continue;
        }
        State.MeshInstances[Index] = ParticleMeshInstanceRange{
            .First = static_cast<u32>(F.CpuInstances.size()),
            .PerParticle = static_cast<u32>(Slices.size()),
            .Particles = Capacity,
        };
        for (u32 Particle = 0; Particle < Capacity; ++Particle) {
            for (const GpuSubmeshDrawSlice& Slice : Slices) {
                u32 Flags = interop::InstanceFlagCastShadow | interop::InstanceFlagParticle;
                Flags |= (Slice.VertexFlags & interop::InstanceVertexFlagsMask) << interop::InstanceVertexFlagsShift;
                if (Slice.DoubleSided) {
                    Flags |= interop::InstanceFlagDoubleSided;
                }
                const GpuMaterialData* MaterialData = AssetCache.FindMaterialData(Slice.MaterialIndex);
                if (MaterialData != nullptr &&
                    MaterialData->ShadingModel == static_cast<u32>(asset::ShadingModelId::Toon)) {
                    Flags |= interop::InstanceFlagToon;
                }
                F.MainViewHasInstances[MainViewOf(Flags)] = true;
                GpuInstanceData Instance{};
                Instance.BoundingSphere = core::Vec4{Slice.LocalSphereCenter, Slice.LocalSphereRadius};
                Instance.FirstIndex = Slice.Lods[0].FirstIndex;
                Instance.IndexCount = Slice.Lods[0].IndexCount;
                Instance.BaseVertex = Slice.BaseVertex;
                Instance.MaterialIndex = Slice.MaterialIndex;
                Instance.Flags = Flags;
                Instance.ExtraVertexBase = Slice.ExtraVertexBase;
                F.CpuInstances.push_back(Instance);
            }
        }
    }
}

void Renderer::ImplState::HideIdleParticleMeshInstances(FrameState& F) {
    ParticleGpuState& State = Particles;
    if (State.FrameEmitterCount > 0u && Pipelines.ParticleMeshUpdatePipeline.IsValid()) {
        return;
    }
    for (const ParticleMeshInstanceRange& Range : State.MeshInstances) {
        const usize End = static_cast<usize>(Range.First) + static_cast<usize>(Range.PerParticle) * Range.Particles;
        for (usize Instance = Range.First; Instance < End && Instance < F.CpuInstances.size(); ++Instance) {
            F.CpuInstances[Instance].IndexCount = 0u;
        }
    }
}

ParticleSimulatePushConstants Renderer::ImplState::UseParticleStepBuffers(
    const FrameState& F,
    RenderGraph::PassBuilder& Builder
) {
    ParticleGpuState& State = Particles;
    ParticleSimulatePushConstants Push{};
    Push.EmitterBufferBindless = State.Emitters.Bindless[F.RingSlot];
    Push.SpawnBufferBindless = State.Spawns.Bindless[F.RingSlot];
    Push.GlobalsBufferBindless = FrameBuffers.GlobalsBindless[F.RingSlot];
    Push.StateBufferBindless = Builder.WriteBuffer(State.StateBuffer);
    Push.StatsBufferBindless = Builder.WriteBuffer(State.Stats[F.RingSlot]);
    Push.EmitterCount = State.FrameEmitterCount;
    Push.SortCount = State.FrameSortCount;
    Push.RunCount = static_cast<u32>(State.RunSlotCounts.size());
    Push.CameraMoveX = State.FrameCameraMove.x;
    Push.CameraMoveY = State.FrameCameraMove.y;
    Push.CameraMoveZ = State.FrameCameraMove.z;
    return Push;
}

void Renderer::ImplState::RecordParticleSteps(
    rhi::CommandList& PassCommand,
    ParticleSimulatePushConstants Push,
    rhi::ComputePipelineHandle UpdatePipeline
) const {
    constexpr rhi::ResourceState ReadWrite = rhi::ResourceState::StorageReadWrite;
    const ParticleGpuState& State = Particles;
    const u32 UpdateGroups = (State.FrameMaxCapacity + ParticleSimulateGroupSize - 1u) / ParticleSimulateGroupSize;
    Push.TimeSec = ActiveScene.ElapsedSec;
    for (const ParticleGpuStep& Step : State.FrameSteps) {
        Push.TimeSec -= Step.DeltaSec;
    }
    for (usize Index = 0; Index < State.FrameSteps.size(); ++Index) {
        const ParticleGpuStep& Step = State.FrameSteps[Index];
        Push.DeltaSec = Step.DeltaSec;
        Push.TimeSec += Step.DeltaSec;
        Push.FirstSpawn = Step.FirstSpawn;
        Push.LastStep = Index + 1u == State.FrameSteps.size() ? 1u : 0u;
        if (Index > 0u) {
            PassCommand.BufferTransition(State.StateBuffer.GetHandle(), ReadWrite, ReadWrite);
        }
        if (Step.SpawnCount > 0u) {
            PassCommand.BindComputePipeline(Pipelines.ParticleSpawnPipeline);
            PassCommand.PushComputeConstants(Pipelines.ParticleSpawnPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(
                (Step.MaxSpawnedByOne + ParticleSimulateGroupSize - 1u) / ParticleSimulateGroupSize,
                Step.SpawnCount,
                1
            );
            PassCommand.BufferTransition(State.StateBuffer.GetHandle(), ReadWrite, ReadWrite);
        }
        PassCommand.BindComputePipeline(UpdatePipeline);
        PassCommand.PushComputeConstants(UpdatePipeline, &Push, sizeof(Push), 0);
        PassCommand.Dispatch(UpdateGroups, Push.EmitterCount, 1);
    }
}

void Renderer::ImplState::AddParticleStepPasses(FrameState& F) {
    ParticleGpuState& State = Particles;
    if (State.FrameEmitterCount == 0u) {
        return;
    }
    const std::vector<std::array<u32, 2>> Clears = std::exchange(State.PendingClears, {});
    const u64 SortBytes = static_cast<u64>(State.FrameSortCount) * 2u * sizeof(u32);
    Graph.AddPass(
        "ParticleResetPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteBuffer(State.SortKeyBuffer, rhi::ResourceState::TransferDestination);
            if (!Clears.empty()) {
                Builder.WriteBuffer(State.StateBuffer, rhi::ResourceState::TransferDestination);
            }
        },
        [Clears, SortBytes, StateBuffer = State.StateBuffer.GetHandle(), SortBuffer = State.SortKeyBuffer.GetHandle()](
            rhi::CommandList& PassCommand
        ) {
            PassCommand.FillBufferU32(SortBuffer, 0, SortBytes, 0xFFFFFFFFu);
            for (const std::array<u32, 2>& Clear : Clears) {
                PassCommand.FillBufferU32(
                    StateBuffer,
                    static_cast<u64>(Clear[0]) * sizeof(GpuParticleState),
                    static_cast<u64>(Clear[1]) * sizeof(GpuParticleState),
                    0u
                );
            }
        }
    );
    if (!State.FrameHasMeshes || !Pipelines.ParticleMeshUpdatePipeline.IsValid()) {
        return;
    }

    Graph.AddPass(
        "ParticleMeshPass",
        [&](RenderGraph::PassBuilder& Builder) {
            ParticleSimulatePushConstants Push = UseParticleStepBuffers(F, Builder);
            Push.InstanceBufferBindless = Builder.WriteBuffer(FrameBuffers.InstanceBuffers[F.RingSlot]);
            Push.MeshPass = 1u;
            return Push;
        },
        [this](rhi::CommandList& PassCommand, const ParticleSimulatePushConstants& Push) {
            RecordParticleSteps(PassCommand, Push, Pipelines.ParticleMeshUpdatePipeline);
        }
    );
}

void Renderer::ImplState::AddParticleSimulatePass(FrameState& F) {
    ParticleGpuState& State = Particles;
    const u32 UpdateGroups = (State.FrameMaxCapacity + ParticleSimulateGroupSize - 1u) / ParticleSimulateGroupSize;
    Graph.AddPass(
        "ParticleSimulatePass",
        [&](RenderGraph::PassBuilder& Builder) {
            ParticleSimulatePushConstants Push = UseParticleStepBuffers(F, Builder);
            Push.DepthTextureBindless = Builder.ReadTexture(*F.ViewportDepth);
            Builder.ReadTexture(Shadows.ShadowArray);
            if (F.LocalShadowAtlas != nullptr) {
                Builder.ReadTexture(*F.LocalShadowAtlas);
            }
            Push.DrawBufferBindless = Builder.WriteBuffer(State.DrawBuffer);
            Push.SortKeyBufferBindless = Builder.WriteBuffer(State.SortKeyBuffer);
            if (State.FrameHasRibbons) {
                Push.RibbonBufferBindless = Builder.WriteBuffer(State.RibbonBuffer);
            }
            if (State.FrameHasSixWayLight) {
                Push.PuffBufferBindless = Builder.WriteBuffer(State.PuffBuffer);
            }
            return Push;
        },
        [this,
         UpdateGroups,
         StateBuffer = State.StateBuffer.GetHandle(),
         DrawBuffer = State.DrawBuffer.GetHandle(),
         PuffBuffer = State.PuffBuffer.GetHandle(),
         SortBuffer = State.SortKeyBuffer.GetHandle(),
         StatsBuffer = State.Stats[F.RingSlot].GetHandle()](
            rhi::CommandList& PassCommand,
            const ParticleSimulatePushConstants& Push
        ) {
            constexpr rhi::ResourceState ReadWrite = rhi::ResourceState::StorageReadWrite;
            RecordParticleSteps(PassCommand, Push, Pipelines.ParticleUpdatePipeline);
            PassCommand.BufferTransition(StatsBuffer, ReadWrite, ReadWrite);
            if (Push.PuffBufferBindless != rhi::Device::InvalidBindlessIndex) {
                PassCommand.BufferTransition(DrawBuffer, ReadWrite, ReadWrite);
                PassCommand.BufferTransition(PuffBuffer, ReadWrite, ReadWrite);
                PassCommand.BindComputePipeline(Pipelines.ParticleSixWayLightPipeline);
                PassCommand.PushComputeConstants(Pipelines.ParticleSixWayLightPipeline, &Push, sizeof(Push), 0);
                PassCommand.Dispatch(UpdateGroups, Push.EmitterCount, 1);
            }
            if (Push.RibbonBufferBindless != rhi::Device::InvalidBindlessIndex) {
                PassCommand.BufferTransition(StateBuffer, ReadWrite, ReadWrite);
                PassCommand.BindComputePipeline(Pipelines.ParticleRibbonPipeline);
                PassCommand.PushComputeConstants(Pipelines.ParticleRibbonPipeline, &Push, sizeof(Push), 0);
                PassCommand.Dispatch(UpdateGroups, Push.EmitterCount, 1);
                PassCommand.BufferTransition(StatsBuffer, ReadWrite, ReadWrite);
            }
            PassCommand.BindComputePipeline(Pipelines.ParticleRunRangesPipeline);
            PassCommand.PushComputeConstants(Pipelines.ParticleRunRangesPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(1, 1, 1);

            const u32 Blocks = Push.SortCount / ParticleSortBlock;
            PassCommand.BufferTransition(SortBuffer, ReadWrite, ReadWrite);
            PassCommand.BindComputePipeline(Pipelines.ParticleSortLocalPipeline);
            PassCommand.PushComputeConstants(Pipelines.ParticleSortLocalPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(Blocks, 1, 1);
            ParticleSimulatePushConstants StepPush = Push;
            for (u32 BlockSize = ParticleSortBlock * 2u; BlockSize <= Push.SortCount; BlockSize <<= 1u) {
                StepPush.SortBlockSize = BlockSize;
                for (u32 Distance = BlockSize / 2u; Distance >= ParticleSortBlock; Distance >>= 1u) {
                    StepPush.SortCompareDistance = Distance;
                    PassCommand.BufferTransition(SortBuffer, ReadWrite, ReadWrite);
                    PassCommand.BindComputePipeline(Pipelines.ParticleSortStepPipeline);
                    PassCommand
                        .PushComputeConstants(Pipelines.ParticleSortStepPipeline, &StepPush, sizeof(StepPush), 0);
                    PassCommand.Dispatch(
                        (Push.SortCount / 2u + ParticleSortStepGroupSize - 1u) / ParticleSortStepGroupSize,
                        1,
                        1
                    );
                }
                PassCommand.BufferTransition(SortBuffer, ReadWrite, ReadWrite);
                PassCommand.BindComputePipeline(Pipelines.ParticleSortMergePipeline);
                PassCommand.PushComputeConstants(Pipelines.ParticleSortMergePipeline, &StepPush, sizeof(StepPush), 0);
                PassCommand.Dispatch(Blocks, 1, 1);
            }
        }
    );
}

void Renderer::ImplState::AddParticleDrawPass(FrameState& F, u32 Run, bool FirstParticlePass) {
    ParticleGpuState& State = Particles;
    const u32 RingSlot = F.RingSlot;
    const u32 ViewW = F.ViewW;
    const u32 ViewH = F.ViewH;

    const core::Vec3 Forward = glm::normalize(F.Camera.Forward);
    const core::Vec3 Right = glm::normalize(glm::cross(Forward, F.Camera.Up));
    const core::Vec3 Up = glm::cross(Right, Forward);
    const u32 RunCount = static_cast<u32>(State.RunSlotCounts.size());
    if (FirstParticlePass) {
        F.ParticleReactive = &Targets.ParticleReactive;
    }
    Graph.AddPass(
        "ParticlePass",
        [&](RenderGraph::PassBuilder& Builder) {
            ParticlePushConstants Push{};
            Push.GlobalsBufferBindless = FrameBuffers.GlobalsBindless[RingSlot];
            Push.DrawBufferBindless = Builder.ReadBuffer(State.DrawBuffer);
            Push.SlotCount = State.RunSlotCounts[Run];
            Push.SortKeyBufferBindless = Builder.ReadBuffer(State.SortKeyBuffer);
            Push.StatsBufferBindless = Builder.ReadBuffer(State.Stats[RingSlot]);
            Push.RunCountWord = 1u + State.FrameEmitterCount + Run;
            Push.RunFirstWord = 1u + State.FrameEmitterCount + RunCount + Run;
            Push.CameraRight = core::Vec4{Right, 0.0f};
            Push.CameraUp = core::Vec4{Up, 0.0f};
            Push.CameraForward = core::Vec4{Forward, 0.0f};
            if (State.FrameHasRibbons) {
                Push.RibbonBufferBindless = Builder.ReadBuffer(State.RibbonBuffer);
            }
            Push.EmitterBufferBindless = State.Emitters.Bindless[RingSlot];
            Builder.WriteOverColor(Targets.HdrSceneColor);
            if (FirstParticlePass) {
                Builder.WriteClearedColor(*F.ParticleReactive, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
                Builder.WriteClearedColor(Targets.ParticleRefractionShift, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
            } else {
                Builder.WriteOverColor(*F.ParticleReactive);
                Builder.WriteOverColor(Targets.ParticleRefractionShift);
            }
            Push.DepthTextureBindless = Builder.ReadTexture(*F.ViewportDepth);
            if (VolumetricFog.FogActive) {
                Builder.ReadBuffer(VolumetricFog.FogIntegrated);
            }
            return Push;
        },
        [this, ViewW, ViewH](rhi::CommandList& PassCommand, const ParticlePushConstants& Push) {
            PassCommand.SetSceneViewport(ViewW, ViewH);
            PassCommand.BindGraphicsPipeline(Pipelines.ParticlePipeline);
            PassCommand.PushConstants(Pipelines.ParticlePipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(Push.SlotCount * 6u, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
}

void Renderer::ImplState::AddParticleRefractionPass(FrameState& F) {
    const u32 ViewW = F.ViewW;
    const u32 ViewH = F.ViewH;
    Graph.AddPass(
        "ParticleRefractionPass",
        [&](RenderGraph::PassBuilder& Builder) {
            ParticleRefractionPushConstants Push{};
            Push.HdrTextureBindless = Builder.ReadTexture(Targets.HdrSceneColor);
            Push.ShiftTextureBindless = Builder.ReadTexture(Targets.ParticleRefractionShift);
            Push.AspectScale = core::Vec2{static_cast<f32>(ViewH) / static_cast<f32>(std::max(ViewW, 1u)), 1.0f};
            Builder.WriteOverColor(Targets.RefractedHdrColor);
            return Push;
        },
        [this, ViewW, ViewH](rhi::CommandList& PassCommand, const ParticleRefractionPushConstants& Push) {
            PassCommand.SetFullscreenViewport(ViewW, ViewH);
            PassCommand.BindGraphicsPipeline(Pipelines.ParticleRefractionPipeline);
            PassCommand.PushConstants(Pipelines.ParticleRefractionPipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
    F.ResolvedHdr = &Targets.RefractedHdrColor;
}

}  // namespace plana::render
