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
    Gpu.Acceleration = core::Vec4{Emitter.AccelerationMps2, 0.0f};
    const u32 SizeKeyCount = std::min<u32>(Emitter.SizeKeyCount, RenderParticleCurveMaxKeys);
    const u32 ColorKeyCount = std::min<u32>(Emitter.ColorKeyCount, RenderParticleCurveMaxKeys);
    Gpu.SizeKeyCount = SizeKeyCount;
    Gpu.ColorKeyCount = ColorKeyCount;
    Gpu.Flags = (Emitter.Lit ? ParticleFlagLit : 0u) | (Emitter.Additive ? ParticleFlagAdditive : 0u) |
        (Emitter.Ribbon ? ParticleFlagRibbon : 0u) | (Emitter.MeshPath.empty() ? 0u : ParticleFlagMesh) |
        (Emitter.RefractionStrength > 0.0f ? ParticleFlagRefraction : 0u);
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
    u32 Dissolve = ParticleNoTexture;
    u32 Distortion = ParticleNoTexture;
    u32 Alpha = ParticleNoTexture;
};

void SetParticleMaterial(GpuParticleEmitter& Gpu, const RenderParticleEmitter& Emitter, ParticleMaskTextures Masks) {
    const u32 DissolveKeyCount =
        Masks.Dissolve == ParticleNoTexture ? 0u : std::min<u32>(Emitter.DissolveKeyCount, RenderParticleCurveMaxKeys);
    Gpu.DissolveMaskBindless = DissolveKeyCount > 0u ? Masks.Dissolve : ParticleNoTexture;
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
    const bool HasMaterial = Gpu.DissolveMaskBindless != ParticleNoTexture ||
        Gpu.DistortionMaskBindless != ParticleNoTexture || Gpu.AlphaMaskBindless != ParticleNoTexture ||
        Emitter.UvScrollPerSec != core::Vec2{0.0f, 0.0f};
    if (HasMaterial) {
        Gpu.Flags |= ParticleFlagMaterial;
    }
}

}  // namespace

void Renderer::ImplState::ReadParticleLiveCounts(u32 RingSlot) {
    ParticleGpuState& State = Particles;
    std::vector<u64>& Keys = State.StatsKeys[RingSlot];
    if (Keys.empty() || !State.Stats.Buffers[RingSlot].IsValid() ||
        (Keys.size() + 1u) * sizeof(u32) > State.Stats.CapacityBytes) {
        return;
    }
    const void* Mapped = RhiDevice.MapBuffer(State.Stats.Buffers[RingSlot]);
    if (Mapped == nullptr) {
        return;
    }
    std::vector<u32> Words(Keys.size() + 1u);
    std::memcpy(Words.data(), Mapped, Words.size() * sizeof(u32));
    RhiDevice.UnmapBuffer(State.Stats.Buffers[RingSlot]);
    State.LiveCounts.clear();
    for (usize Index = 0; Index < Keys.size(); ++Index) {
        State.LiveCounts.push_back(RenderParticleLiveCount{.Key = Keys[Index], .Live = Words[Index + 1u]});
    }
    Keys.clear();
}

bool Renderer::ImplState::EnsureParticleBuffers(u32 SlotCapacity, u32 SortCount) {
    ParticleGpuState& State = Particles;
    if (SlotCapacity > 0u && (SlotCapacity != State.Slots.GetCapacity() || !State.StateBuffer.IsValid())) {
        const usize StateBytes = static_cast<usize>(SlotCapacity) * sizeof(GpuParticleState);
        const usize SpriteBytes = static_cast<usize>(SlotCapacity) * sizeof(GpuParticle);
        if (!EnsureGpuStorageBuffer(State.StateBuffer, State.StateBindless, StateBytes, "ParticleState") ||
            !EnsureGpuStorageBuffer(State.DrawBuffer, State.DrawBindless, SpriteBytes, "ParticleSprites")) {
            State.Slots.Reset(0u);
            return false;
        }
        State.StateBufferState = rhi::ResourceState::Undefined;
        State.DrawBufferState = rhi::ResourceState::Undefined;
        State.Slots.Reset(SlotCapacity);
    }
    if (SortCount > State.SortCapacity || !State.SortKeyBuffer.IsValid()) {
        const u32 Capacity = std::max(SortCount, ParticleSortBlock);
        const usize Bytes = static_cast<usize>(Capacity) * 2u * sizeof(u32);
        if (!EnsureGpuStorageBuffer(State.SortKeyBuffer, State.SortKeyBindless, Bytes, "ParticleSortPairs")) {
            State.SortCapacity = 0;
            return false;
        }
        State.SortKeyBufferState = rhi::ResourceState::Undefined;
        State.SortCapacity = Capacity;
    }
    return true;
}

bool Renderer::ImplState::EnsureParticleRibbonBuffer() {
    ParticleGpuState& State = Particles;
    const u32 Capacity = State.Slots.GetCapacity();
    if (!State.FrameHasRibbons || (Capacity == State.RibbonCapacity && State.RibbonBuffer.IsValid())) {
        return true;
    }
    const usize Bytes = static_cast<usize>(Capacity) * sizeof(GpuParticleRibbonSegment);
    if (!EnsureGpuStorageBuffer(State.RibbonBuffer, State.RibbonBindless, Bytes, "ParticleRibbonSegments")) {
        State.RibbonCapacity = 0;
        return false;
    }
    State.RibbonBufferState = rhi::ResourceState::Undefined;
    State.RibbonCapacity = Capacity;
    return true;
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
        return ParticleNoTexture;
    }
    const u32 Bindless = AssetCache.ResolveTexture(*Assets, TexturePath, true);
    return Bindless == rhi::Device::InvalidBindlessIndex ? ParticleNoTexture : Bindless;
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
    if (!EnsureParticleBuffers(0u, State.FrameSortCount) || !EnsureParticleRibbonBuffer()) {
        return false;
    }
    const usize EmitterBytes = State.CpuEmitters.size() * sizeof(GpuParticleEmitter);
    const usize SpawnBytes = State.CpuSpawns.size() * sizeof(GpuParticleSpawn);
    const usize StatsWords = 1u + State.CpuEmitters.size() + 2u * State.RunSlotCounts.size();
    const usize StatsBytes = StatsWords * sizeof(u32);
    const usize StatsCapacityBefore = State.Stats.CapacityBytes;
    if (!State.Emitters.Ensure(RhiDevice, EmitterBytes, "ParticleEmitters") ||
        !State.Spawns.Ensure(RhiDevice, SpawnBytes, "ParticleSpawns") ||
        !State.Stats.Ensure(RhiDevice, StatsBytes, "ParticleStats")) {
        return false;
    }
    if (State.Stats.CapacityBytes != StatsCapacityBefore) {
        for (u32 Slot = 0; Slot < FrameRingSlots; ++Slot) {
            if (Slot != RingSlot) {
                State.StatsKeys[Slot].clear();
            }
        }
    }
    State.Emitters.Upload(RhiDevice, RingSlot, State.CpuEmitters.data(), EmitterBytes);
    State.Spawns.Upload(RhiDevice, RingSlot, State.CpuSpawns.data(), SpawnBytes);
    const std::vector<u32> Zeros(StatsWords, 0u);
    State.Stats.Upload(RhiDevice, RingSlot, Zeros.data(), StatsBytes);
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

ParticleSimulatePushConstants Renderer::ImplState::MakeParticleSimulatePush(const FrameState& F) const {
    const ParticleGpuState& State = Particles;
    const u32 RingSlot = F.RingSlot;
    ParticleSimulatePushConstants Push{};
    Push.EmitterBufferBindless = State.Emitters.Bindless[RingSlot];
    Push.StateBufferBindless = State.StateBindless;
    Push.DrawBufferBindless = State.DrawBindless;
    Push.SortKeyBufferBindless = State.SortKeyBindless;
    Push.StatsBufferBindless = State.Stats.Bindless[RingSlot];
    Push.EmitterCount = State.FrameEmitterCount;
    Push.SortCount = State.FrameSortCount;
    Push.GlobalsBufferBindless = FrameBuffers.GlobalsBindless[RingSlot];
    Push.RunCount = static_cast<u32>(State.RunSlotCounts.size());
    Push.RibbonBufferBindless = State.FrameHasRibbons ? State.RibbonBindless : rhi::Device::InvalidBindlessIndex;
    Push.DepthTextureBindless = ViewportCompositionMode ? Targets.ViewportDepthBindless : Targets.SceneDepthBindless;
    Push.InstanceBufferBindless = FrameBuffers.InstanceBindless[RingSlot];
    Push.CameraMoveX = State.FrameCameraMove.x;
    Push.CameraMoveY = State.FrameCameraMove.y;
    Push.CameraMoveZ = State.FrameCameraMove.z;
    Push.SpawnBufferBindless = State.Spawns.Bindless[RingSlot];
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
    for (usize Index = 0; Index < State.FrameSteps.size(); ++Index) {
        const ParticleGpuStep& Step = State.FrameSteps[Index];
        Push.DeltaSec = Step.DeltaSec;
        Push.FirstSpawn = Step.FirstSpawn;
        Push.LastStep = Index + 1u == State.FrameSteps.size() ? 1u : 0u;
        if (Index > 0u) {
            PassCommand.BufferTransition(State.StateBuffer, ReadWrite, ReadWrite);
        }
        if (Step.SpawnCount > 0u) {
            PassCommand.BindComputePipeline(Pipelines.ParticleSpawnPipeline);
            PassCommand.PushComputeConstants(Pipelines.ParticleSpawnPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(
                (Step.MaxSpawnedByOne + ParticleSimulateGroupSize - 1u) / ParticleSimulateGroupSize,
                Step.SpawnCount,
                1
            );
            PassCommand.BufferTransition(State.StateBuffer, ReadWrite, ReadWrite);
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
    const u32 RingSlot = F.RingSlot;
    F.RenderGraphParticleState = Graph.ImportBuffer("ParticleState", State.StateBuffer, State.StateBufferState);
    F.RenderGraphParticleSprites = Graph.ImportBuffer("ParticleSprites", State.DrawBuffer, State.DrawBufferState);
    F.RenderGraphParticleSortPairs =
        Graph.ImportBuffer("ParticleSortPairs", State.SortKeyBuffer, State.SortKeyBufferState);
    F.RenderGraphParticleStats =
        Graph.ImportBuffer("ParticleStats", State.Stats.Buffers[RingSlot], rhi::ResourceState::ShaderRead);
    F.RenderGraphParticleEmitters =
        Graph.ImportBuffer("ParticleEmitters", State.Emitters.Buffers[RingSlot], rhi::ResourceState::ShaderRead);
    F.RenderGraphParticleSpawns =
        Graph.ImportBuffer("ParticleSpawns", State.Spawns.Buffers[RingSlot], rhi::ResourceState::ShaderRead);
    F.RenderGraphParticleRibbons = State.FrameHasRibbons
        ? Graph.ImportBuffer("ParticleRibbonSegments", State.RibbonBuffer, State.RibbonBufferState)
        : RenderGraphBufferHandle{};

    const std::vector<std::array<u32, 2>> Clears = std::exchange(State.PendingClears, {});
    const u64 SortBytes = static_cast<u64>(State.FrameSortCount) * 2u * sizeof(u32);
    Graph.AddPass(
        "ParticleResetPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteBuffer(F.RenderGraphParticleSortPairs, rhi::ResourceState::TransferDestination);
            if (!Clears.empty()) {
                Builder.WriteBuffer(F.RenderGraphParticleState, rhi::ResourceState::TransferDestination);
            }
        },
        [Clears, SortBytes, StateBuffer = State.StateBuffer, SortBuffer = State.SortKeyBuffer](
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

    ParticleSimulatePushConstants Push = MakeParticleSimulatePush(F);
    Push.MeshPass = 1u;
    Graph.AddPass(
        "ParticleMeshPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(F.RenderGraphParticleEmitters, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphParticleSpawns, rhi::ResourceState::ShaderRead);
            Builder.WriteBuffer(F.RenderGraphParticleState, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(F.RenderGraphParticleStats, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(F.RenderGraphInstances, rhi::ResourceState::StorageReadWrite);
        },
        [this, Push](rhi::CommandList& PassCommand) {
            RecordParticleSteps(PassCommand, Push, Pipelines.ParticleMeshUpdatePipeline);
        }
    );
}

void Renderer::ImplState::AddParticleSimulatePass(FrameState& F) {
    ParticleGpuState& State = Particles;
    const u32 RingSlot = F.RingSlot;
    const RenderGraphBufferHandle RenderGraphState = F.RenderGraphParticleState;
    const RenderGraphBufferHandle RenderGraphEmitters = F.RenderGraphParticleEmitters;

    const ParticleSimulatePushConstants Push = MakeParticleSimulatePush(F);
    const u32 UpdateGroups = (State.FrameMaxCapacity + ParticleSimulateGroupSize - 1u) / ParticleSimulateGroupSize;
    Graph.AddPass(
        "ParticleSimulatePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(RenderGraphEmitters, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphParticleSpawns, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphGlobals, rhi::ResourceState::ShaderRead);
            Builder.ReadTexture(F.RenderGraphViewportDepth, rhi::ResourceState::ShaderRead);
            Builder.ReadTexture(F.RenderGraphShadowArray, rhi::ResourceState::ShaderRead);
            if (F.RenderGraphLocalShadowAtlas.IsValid()) {
                Builder.ReadTexture(F.RenderGraphLocalShadowAtlas, rhi::ResourceState::ShaderRead);
            }
            Builder.WriteBuffer(RenderGraphState, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(F.RenderGraphParticleSprites, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(F.RenderGraphParticleSortPairs, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(F.RenderGraphParticleStats, rhi::ResourceState::StorageReadWrite);
            if (F.RenderGraphParticleRibbons.IsValid()) {
                Builder.WriteBuffer(F.RenderGraphParticleRibbons, rhi::ResourceState::StorageReadWrite);
            }
        },
        [this,
         Push,
         UpdateGroups,
         StateBuffer = State.StateBuffer,
         SortBuffer = State.SortKeyBuffer,
         StatsBuffer = State.Stats.Buffers[RingSlot]](rhi::CommandList& PassCommand) {
            constexpr rhi::ResourceState ReadWrite = rhi::ResourceState::StorageReadWrite;
            RecordParticleSteps(PassCommand, Push, Pipelines.ParticleUpdatePipeline);
            PassCommand.BufferTransition(StatsBuffer, ReadWrite, ReadWrite);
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
    State.StateBufferState = rhi::ResourceState::StorageReadWrite;
    State.DrawBufferState = rhi::ResourceState::StorageReadWrite;
    State.SortKeyBufferState = rhi::ResourceState::StorageReadWrite;
    if (State.FrameHasRibbons) {
        State.RibbonBufferState = rhi::ResourceState::StorageReadWrite;
    }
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
    ParticlePushConstants Push{};
    Push.GlobalsBufferBindless = FrameBuffers.GlobalsBindless[RingSlot];
    Push.DrawBufferBindless = State.DrawBindless;
    Push.DepthTextureBindless = ViewportCompositionMode ? Targets.ViewportDepthBindless : Targets.SceneDepthBindless;
    Push.SlotCount = State.RunSlotCounts[Run];
    Push.SortKeyBufferBindless = State.SortKeyBindless;
    Push.StatsBufferBindless = State.Stats.Bindless[RingSlot];
    Push.RunCountWord = 1u + State.FrameEmitterCount + Run;
    Push.RunFirstWord = 1u + State.FrameEmitterCount + RunCount + Run;
    Push.CameraRight = core::Vec4{Right, 0.0f};
    Push.CameraUp = core::Vec4{Up, 0.0f};
    Push.CameraForward = core::Vec4{Forward, 0.0f};
    Push.RibbonBufferBindless = State.FrameHasRibbons ? State.RibbonBindless : rhi::Device::InvalidBindlessIndex;
    Push.EmitterBufferBindless = State.Emitters.Bindless[RingSlot];

    if (FirstParticlePass) {
        F.RenderGraphParticleReactive =
            Graph.ImportTexture("ParticleReactive", Targets.ParticleReactiveTexture, Targets.ParticleReactiveState);
        F.RenderGraphParticleRefractionShift = Graph.ImportTexture(
            "ParticleRefractionShift",
            Targets.ParticleRefractionShift,
            Targets.ParticleRefractionShiftState
        );
    }
    Graph.AddPass(
        "ParticlePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(F.RenderGraphHdrColor, false);
            Builder.WriteColor(F.RenderGraphParticleReactive, FirstParticlePass, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
            Builder.WriteColor(
                F.RenderGraphParticleRefractionShift,
                FirstParticlePass,
                core::Vec4{0.0f, 0.0f, 0.0f, 0.0f}
            );
            Builder.ReadTexture(F.RenderGraphViewportDepth, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphGlobals, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphParticleSprites, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphParticleSortPairs, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphParticleStats, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphParticleEmitters, rhi::ResourceState::ShaderRead);
            if (F.RenderGraphParticleRibbons.IsValid()) {
                Builder.ReadBuffer(F.RenderGraphParticleRibbons, rhi::ResourceState::ShaderRead);
            }
        },
        [this, Push, ViewW, ViewH](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, true);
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
    F.RenderGraphRefractedHdr =
        Graph.ImportTexture("RefractedHdrColor", Targets.RefractedHdrColor, Targets.RefractedHdrColorState);
    ParticleRefractionPushConstants Push{};
    Push.HdrTextureBindless = Targets.HdrSceneBindless;
    Push.ShiftTextureBindless = Targets.ParticleRefractionShiftBindless;
    Push.AspectScale = core::Vec2{static_cast<f32>(ViewH) / static_cast<f32>(std::max(ViewW, 1u)), 1.0f};
    Graph.AddPass(
        "ParticleRefractionPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(F.RenderGraphHdrColor, rhi::ResourceState::ShaderRead);
            Builder.ReadTexture(F.RenderGraphParticleRefractionShift, rhi::ResourceState::ShaderRead);
            Builder.WriteColor(F.RenderGraphRefractedHdr, false);
        },
        [this, Push, ViewW, ViewH](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
            PassCommand.BindGraphicsPipeline(Pipelines.ParticleRefractionPipeline);
            PassCommand.PushConstants(Pipelines.ParticleRefractionPipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
}

}  // namespace plana::render
