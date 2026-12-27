#include "RendererState.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/render/ProceduralGeometry.h"

namespace plana::render {

namespace {

constexpr u64 ParticleMeshMaxInstances = 65536u;
constexpr u32 ParticleMaxSlotCapacity = 1u << 22u;
constexpr u32 ParticleSortBlock = 1024u;
constexpr u32 ParticleSimulateGroupSize = 64u;
constexpr u32 ParticleSortStepGroupSize = 256u;

[[nodiscard]] core::Vec3 NormalizedAxis(const core::Vec3& Axis) {
    const f32 LengthSquared = glm::dot(Axis, Axis);
    return LengthSquared > 1e-8f ? Axis / std::sqrt(LengthSquared) : core::Axis::Forward;
}

[[nodiscard]] GpuParticleEmitter MakeGpuParticleEmitter(
    const RenderParticleEmitter& Emitter,
    const core::WorldPosition64& Anchor,
    const core::WorldPosition64& CameraOrigin,
    u32 TextureBindless
) {
    GpuParticleEmitter Gpu{};
    Gpu.AnchorAndDrag = core::Vec4{Anchor.ToCameraRelative(CameraOrigin), std::max(Emitter.DragPerSec, 0.0f)};
    Gpu.SourceAndPull = core::Vec4{Emitter.Origin.ToCameraRelative(Anchor), Emitter.VortexPullMps2};
    Gpu.SourceAxisAndSwirl = core::Vec4{NormalizedAxis(Emitter.Axis), Emitter.VortexSwirlMps2};
    Gpu.SpawnRingAndEndRadius =
        core::Vec4{Emitter.SpawnRingRadiusM, Emitter.SpawnRingWidthM, std::max(Emitter.VortexEndRadiusM, 0.0f), 0.0f};
    Gpu.SpawnRadiusM = std::max(Emitter.SpawnSphereRadiusM, 0.0f);
    Gpu.ConeHalfAngleRadians = Emitter.ConeHalfAngleRadians;
    Gpu.ConeInnerHalfAngleRadians = Emitter.ConeInnerHalfAngleRadians;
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
        (Emitter.StandingHeightRatio > 0.0f ? ParticleFlagStanding : 0u) |
        (Emitter.FacesEffect ? ParticleFlagFacesEffect : 0u) |
        (Emitter.DissolveAligned ? ParticleFlagAlignedMask : 0u) |
        (Emitter.ShadesEffect ? ParticleFlagShadesEffect : 0u) |
        (Emitter.Ribbon || Emitter.SpawnsContinuously ? ParticleFlagSpawnsAlongPath : 0u);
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
        static_cast<f32>(Emitter.FlipbookSkipFrames),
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
    u32 Emission = InvalidBindlessIndex;
};

void SetParticleMaterial(GpuParticleEmitter& Gpu, const RenderParticleEmitter& Emitter, ParticleMaskTextures Masks) {
    const u32 DissolveKeyCount = Masks.Dissolve == InvalidBindlessIndex
        ? 0u
        : std::min<u32>(Emitter.DissolveKeyCount, RenderParticleCurveMaxKeys);
    Gpu.DissolveMaskBindless = DissolveKeyCount > 0u ? Masks.Dissolve : InvalidBindlessIndex;
    Gpu.DistortionMaskBindless = Masks.Distortion;
    Gpu.DissolveKeyCount = DissolveKeyCount;
    Gpu.AlphaMaskBindless = Masks.Alpha;
    Gpu.EmissionBindless = Masks.Emission;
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
        Gpu.EmissionBindless != InvalidBindlessIndex || Emitter.UvScrollPerSec != core::Vec2{0.0f, 0.0f};
    if (HasMaterial) {
        Gpu.Flags |= ParticleFlagMaterial;
    }
}

[[nodiscard]] constexpr u32 ParticleGroups(u32 ParticleCount) noexcept {
    return (ParticleCount + ParticleSimulateGroupSize - 1u) / ParticleSimulateGroupSize;
}

void WaitForStorageWrites(rhi::CommandList& PassCommand, rhi::BufferHandle Buffer) {
    PassCommand.BufferTransition(Buffer, rhi::ResourceState::StorageReadWrite, rhi::ResourceState::StorageReadWrite);
}

}  // namespace

void Renderer::ImplState::ReadParticleLiveCounts(u32 RingSlot) {
    ParticleGpuState& State = Particles;
    std::vector<u64>& Keys = State.StatsKeys[RingSlot];
    if (Keys.empty()) {
        return;
    }
    std::vector<u32> Words(Keys.size() + 1u);
    if (!RhiDevice.ReadMappedBuffer(State.Stats[RingSlot].GetHandle(), Words.data(), Words.size() * sizeof(u32))) {
        return;
    }
    State.LiveCounts.clear();
    for (usize Index = 0; Index < Keys.size(); ++Index) {
        State.LiveCounts.push_back(RenderParticleLiveCount{.Key = Keys[Index], .Live = Words[Index + 1u]});
    }
    Keys.clear();
}

bool Renderer::ImplState::EnsureParticleFrameBuffers() {
    ParticleGpuState& State = Particles;
    State.FrameSortCount = std::max(ParticleSortBlock, std::bit_ceil(State.FrameSlotCount));
    const usize SlotCapacity = State.StateArena.GetRanges().GetCapacity();
    return EnsureStorageBuffer(State.DrawBuffer, SlotCapacity * sizeof(GpuParticle), "ParticleSprites") &&
        EnsureStorageBuffer(State.SortKeyBuffer, usize{2} * State.FrameSortCount * sizeof(u32), "ParticleSortPairs") &&
        (!State.FrameHasRibbons ||
         EnsureStorageBuffer(
             State.RibbonBuffer,
             SlotCapacity * sizeof(GpuParticleRibbonSegment),
             "ParticleRibbonSegments"
         )) &&
        (!State.FrameHasSixWayLight ||
         EnsureStorageBuffer(State.PuffBuffer, SlotCapacity * sizeof(GpuParticlePuff), "ParticlePuffs"));
}

bool Renderer::ImplState::LayOutParticleSlots() {
    ParticleGpuState& State = Particles;
    std::map<u64, u32> Capacities;
    u64 Required = 0;
    for (const RenderParticleEmitter& Emitter : ActiveScene.ParticleEmitters) {
        const u32 Capacity = std::max(Emitter.MaxParticles, 1u);
        Capacities.emplace(Emitter.Key, Capacity);
        Required += Capacity;
    }
    if (Required > ParticleMaxSlotCapacity) {
        if (!std::exchange(State.ReportedNoRoom, true)) {
            PLANA_LOG_WARN("Particles need {} slots (most {}): none drawn", Required, ParticleMaxSlotCapacity);
        }
        return false;
    }
    std::erase_if(State.Ranges, [&](const auto& Entry) {
        const auto& [Key, Range] = Entry;
        const auto Wanted = Capacities.find(Key);
        const bool Keep = Wanted != Capacities.end() && Wanted->second == Range.Slots.Count;
        if (!Keep) {
            State.StateArena.Free(Range.Slots);
        }
        return !Keep;
    });
    if (!State.StateArena.GetBuffer().IsValid() && !State.StateArena.Create(RhiDevice)) {
        return false;
    }
    for (const RenderParticleEmitter& Emitter : ActiveScene.ParticleEmitters) {
        if (State.Ranges.contains(Emitter.Key)) {
            continue;
        }
        const std::optional<ArenaRange> Slots = State.StateArena.Allocate(RhiDevice, Capacities.at(Emitter.Key));
        if (!Slots.has_value()) {
            if (!std::exchange(State.ReportedNoRoom, true)) {
                PLANA_LOG_WARN("No GPU memory for {} particle slots: none drawn", Capacities.at(Emitter.Key));
            }
            return false;
        }
        State.Ranges.emplace(Emitter.Key, ParticleSlotRange{.Slots = *Slots, .Anchor = Emitter.Origin});
        State.PendingClears.push_back(*Slots);
    }
    State.ReportedNoRoom = false;
    return true;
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
        if (Emitter.MovesWithEffect) {
            Range.LastSpawnOrigin = Emitter.Origin;
            Range.Anchor = Emitter.Origin;
        }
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
                .Emission = ResolveParticleTexture(Emitter.EmissionTexturePath),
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
            State.RunSlotCounts[Run] += Range.Slots.Count;
        } else {
            State.FrameHasMeshes = true;
            if (Index < State.MeshInstances.size() && State.MeshInstances[Index].Particles == Range.Slots.Count) {
                Gpu.FirstMeshInstance = State.MeshInstances[Index].First;
                Gpu.InstancesPerParticle = State.MeshInstances[Index].PerParticle;
                Gpu.FirstRayInstance = State.MeshInstances[Index].FirstRayInstance;
            }
        }
        Gpu.SlotOffset = Range.Slots.Offset;
        Gpu.Capacity = Range.Slots.Count;
        const bool SameEffect = Index > 0u && ActiveScene.ParticleEmitters[Index - 1u].EffectKey == Emitter.EffectKey;
        Gpu.FirstEffectEmitter = SameEffect ? State.CpuEmitters.back().FirstEffectEmitter : static_cast<u32>(Index);
        State.CpuEmitters.push_back(Gpu);
        ++State.CpuEmitters[Gpu.FirstEffectEmitter].EffectEmitterCount;
        Keys.push_back(Emitter.Key);
        State.FrameMaxCapacity = std::max(State.FrameMaxCapacity, Range.Slots.Count);
        State.FrameSlotCount += Range.Slots.Count;
    }
    for (GpuParticleEmitter& Gpu : State.CpuEmitters) {
        Gpu.EffectEmitterCount = State.CpuEmitters[Gpu.FirstEffectEmitter].EffectEmitterCount;
    }
}

void Renderer::ImplState::BuildParticleSteps(bool Simulate) {
    ParticleGpuState& State = Particles;
    State.CpuSpawns.clear();
    State.FrameSteps.clear();
    const std::span<const RenderParticleStep> Steps = Simulate
        ? std::span<const RenderParticleStep>(ActiveScene.ParticleSteps)
        : std::span<const RenderParticleStep>{};
    for (const RenderParticleStep& Step : Steps) {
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
            const u32 Count = std::min(Spawn.Count, Range.Slots.Count);
            const core::WorldPosition64 PreviousOrigin = Range.HasSpawned ? Range.LastSpawnOrigin : Spawn.Origin;
            State.CpuSpawns.push_back(
                GpuParticleSpawn{
                    .Offset = core::Vec4{Spawn.Origin.ToCameraRelative(Range.Anchor), 0.0f},
                    .PreviousOffset = core::Vec4{PreviousOrigin.ToCameraRelative(Range.Anchor), 0.0f},
                    .Axis = core::Vec4{NormalizedAxis(Spawn.Axis), 0.0f},
                    .EmitterIndex = Range.EmitterIndex,
                    .FirstParticle = Range.NextParticle,
                    .Count = Count,
                    .Seed = Spawn.Seed,
                }
            );
            Range.LastSpawnOrigin = Spawn.Origin;
            Range.HasSpawned = true;
            Range.NextParticle = (Range.NextParticle + Count) % Range.Slots.Count;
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
        State.LiveCounts.clear();
    }
    if (!LayOutParticleSlots() || State.Ranges.empty()) {
        State.StatsKeys[RingSlot].clear();
        return true;
    }
    BuildParticleEmitters(Camera, RingSlot);
    BuildParticleSteps(Simulate);
    if (!EnsureParticleFrameBuffers()) {
        return false;
    }
    const usize StatsWords = 1u + State.CpuEmitters.size() + 2u * State.RunSlotCounts.size();
    if (!State.Emitters.Upload(RhiDevice, RingSlot, std::as_bytes(std::span(State.CpuEmitters))) ||
        !State.Spawns.Upload(RhiDevice, RingSlot, std::as_bytes(std::span(State.CpuSpawns))) ||
        !ClearStatsBuffer(State.Stats[RingSlot], StatsWords, "ParticleStats")) {
        return false;
    }
    State.FrameEmitterCount = static_cast<u32>(State.CpuEmitters.size());
    return true;
}

std::vector<GpuSubmeshDrawSlice> Renderer::ImplState::ResolveParticleMeshSlices(const RenderParticleEmitter& Emitter) {
    std::vector<GpuSubmeshDrawSlice> Slices;
    if (const std::optional<RenderMeshKind> Primitive = FindBuiltinMesh(Emitter.MeshPath)) {
        const bool Checker = Emitter.MaterialPath == asset::BuiltinCheckerMaterialPath;
        Slices.push_back(ResolveProceduralSlice(
            *Primitive,
            Checker,
            Checker ? std::string_view{} : Emitter.MaterialPath,
            MeshWinding::AsCooked,
            false
        ));
    } else if (Assets != nullptr) {
        std::ranges::copy(
            AssetCache.ResolveCookedMesh(
                *Assets,
                core::StringId::FromText(Emitter.MeshPath),
                core::StringId::FromText(Emitter.MaterialPath),
                MeshWinding::AsCooked,
                false
            ),
            std::back_inserter(Slices)
        );
    }
    std::erase_if(Slices, [](const GpuSubmeshDrawSlice& Slice) {
        return Slice.AlphaBlend || Slice.Lods[0].IndexCount == 0u;
    });
    return Slices;
}

GpuInstanceData Renderer::ImplState::MakeParticleMeshInstance(const GpuSubmeshDrawSlice& Slice) const {
    u32 Flags = InstanceFlagCastShadow | InstanceFlagParticle;
    Flags |= (Slice.VertexFlags & InstanceVertexFlagsMask) << InstanceVertexFlagsShift;
    Flags |= Slice.DoubleSided ? InstanceFlagDoubleSided : 0u;
    const GpuMaterialData* Material = AssetCache.FindMaterialData(Slice.MaterialIndex);
    if (Material != nullptr && Material->ShadingModel == static_cast<u32>(asset::ShadingModelId::Toon)) {
        Flags |= InstanceFlagToon;
    }
    if (AssetCache.IsMaterialAlphaMask(Slice.MaterialIndex)) {
        Flags |= InstanceFlagCasterNeedsFragment | InstanceFlagAlphaMask;
    }
    GpuInstanceData Instance{};
    Instance.BoundingSphere = core::Vec4{Slice.LocalSphereCenter, Slice.LocalSphereRadius};
    Instance.FirstIndex = Slice.Lods[0].FirstIndex;
    Instance.IndexCount = Slice.Lods[0].IndexCount;
    Instance.BaseVertex = Slice.BaseVertex;
    Instance.MaterialIndex = Slice.MaterialIndex;
    Instance.Flags = Flags;
    Instance.ExtraVertexBase = Slice.ExtraVertexBase;
    return Instance;
}

void Renderer::ImplState::AppendParticleMeshInstances(FrameState& F) {
    ParticleGpuState& State = Particles;
    State.MeshInstances.assign(ActiveScene.ParticleEmitters.size(), ParticleMeshInstanceRange{});
    State.FrameCameraMove = F.Camera.WorldOrigin.ToCameraRelative(F.PreviousCameraOrigin);
    u32 RayInstanceCount = 0;
    for (usize Index = 0; Index < ActiveScene.ParticleEmitters.size(); ++Index) {
        const RenderParticleEmitter& Emitter = ActiveScene.ParticleEmitters[Index];
        if (Emitter.MeshPath.empty()) {
            continue;
        }
        std::vector<GpuInstanceData> OneParticle;
        for (const GpuSubmeshDrawSlice& Slice : ResolveParticleMeshSlices(Emitter)) {
            OneParticle.push_back(MakeParticleMeshInstance(Slice));
        }
        if (OneParticle.empty()) {
            continue;
        }
        const u32 Capacity = std::max(Emitter.MaxParticles, 1u);
        const u64 InstanceCount = static_cast<u64>(Capacity) * OneParticle.size();
        if (InstanceCount > ParticleMeshMaxInstances) {
            PLANA_LOG_WARN(
                "Mesh particles of '{}' need {} instances (most {}): not drawn",
                Emitter.MeshPath,
                InstanceCount,
                ParticleMeshMaxInstances
            );
            continue;
        }
        State.MeshInstances[Index] = ParticleMeshInstanceRange{
            .FirstRayInstance = RayInstanceCount,
            .First = static_cast<u32>(F.CpuInstances.size()),
            .PerParticle = static_cast<u32>(OneParticle.size()),
            .Particles = Capacity,
        };
        RayInstanceCount += Capacity;
        for (const GpuInstanceData& Instance : OneParticle) {
            F.MainBucketHasInstances[MainBucketOf(Instance.Flags)] = true;
        }
        for (u32 Particle = 0; Particle < Capacity; ++Particle) {
            F.CpuInstances.insert(F.CpuInstances.end(), OneParticle.begin(), OneParticle.end());
        }
    }
}

void Renderer::ImplState::HideIdleParticleMeshInstances(FrameState& F) {
    ParticleGpuState& State = Particles;
    if (State.FrameEmitterCount > 0u) {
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
    Push.EmitterBufferBindless = State.Emitters.GetBindlessIndex(F.RingSlot);
    Push.SpawnBufferBindless = State.Spawns.GetBindlessIndex(F.RingSlot);
    Push.GlobalsBufferBindless = FrameBuffers.Globals.GetBindlessIndex(F.RingSlot);
    Push.StateBufferBindless = Builder.WriteBuffer(State.StateArena.GetBuffer());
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
    const ParticleGpuState& State = Particles;
    const rhi::BufferHandle StateBuffer = State.StateArena.GetBuffer().GetHandle();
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
            WaitForStorageWrites(PassCommand, StateBuffer);
        }
        if (Step.SpawnCount > 0u) {
            const core::UVec3 Groups{ParticleGroups(Step.MaxSpawnedByOne), Step.SpawnCount, 1u};
            DispatchCompute(PassCommand, Pipelines.ParticleSpawnPipeline, Groups, Push);
            WaitForStorageWrites(PassCommand, StateBuffer);
        }
        const core::UVec3 Groups{ParticleGroups(State.FrameMaxCapacity), Push.EmitterCount, 1u};
        DispatchCompute(PassCommand, UpdatePipeline, Groups, Push);
    }
}

void Renderer::ImplState::AddParticleStepPasses(FrameState& F) {
    ParticleGpuState& State = Particles;
    if (State.FrameEmitterCount == 0u) {
        return;
    }
    const std::vector<ArenaRange> Clears = std::exchange(State.PendingClears, {});
    const u64 SortBytes = static_cast<u64>(State.FrameSortCount) * 2u * sizeof(u32);
    Graph.AddPass(
        "ParticleResetPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteBuffer(State.SortKeyBuffer, rhi::ResourceState::TransferDestination);
            if (!Clears.empty()) {
                Builder.WriteBuffer(State.StateArena.GetBuffer(), rhi::ResourceState::TransferDestination);
            }
        },
        [Clears,
         SortBytes,
         StateBuffer = State.StateArena.GetBuffer().GetHandle(),
         SortBuffer = State.SortKeyBuffer.GetHandle()](rhi::CommandList& PassCommand) {
            PassCommand.FillBufferU32(SortBuffer, 0, SortBytes, 0xFFFFFFFFu);
            for (const ArenaRange Clear : Clears) {
                PassCommand.FillBufferU32(
                    StateBuffer,
                    static_cast<u64>(Clear.Offset) * sizeof(GpuParticleState),
                    static_cast<u64>(Clear.Count) * sizeof(GpuParticleState),
                    0u
                );
            }
        }
    );
    if (!State.FrameHasMeshes) {
        return;
    }

    Graph.AddPass(
        "ParticleMeshPass",
        [&](RenderGraph::PassBuilder& Builder) {
            ParticleSimulatePushConstants Push = UseParticleStepBuffers(F, Builder);
            Push.InstanceBufferBindless = Builder.WriteBuffer(FrameBuffers.InstanceBuffers[F.RingSlot]);
            Push.MeshPass = 1u;
            Push.RayInstancesBindless = RayScene.Active ? RhiDevice.GetInstanceBufferBindlessIndex(RayScene.TopLevel)
                                                        : rhi::Device::InvalidBindlessIndex;
            return Push;
        },
        [this](rhi::CommandList& PassCommand, const ParticleSimulatePushConstants& Push) {
            RecordParticleSteps(PassCommand, Push, Pipelines.ParticleMeshUpdatePipeline);
        }
    );
}

void Renderer::ImplState::AddParticleSimulatePass(FrameState& F) {
    ParticleGpuState& State = Particles;
    Graph.AddPass(
        "ParticleSimulatePass",
        [&](RenderGraph::PassBuilder& Builder) {
            ParticleSimulatePushConstants Push = UseParticleStepBuffers(F, Builder);
            Push.DepthTextureBindless = Builder.ReadTexture(*F.ViewportDepth);
            ReadShadowMaps(F, Builder);
            ReadSkyCover(Builder);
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
        [this, &F](rhi::CommandList& PassCommand, const ParticleSimulatePushConstants& Push) {
            RecordParticleSteps(PassCommand, Push, Pipelines.ParticleUpdatePipeline);
            const rhi::BufferHandle StatsBuffer = Particles.Stats[F.RingSlot].GetHandle();
            WaitForStorageWrites(PassCommand, StatsBuffer);
            const core::UVec3 Groups{ParticleGroups(Particles.FrameMaxCapacity), Push.EmitterCount, 1u};
            if (Push.PuffBufferBindless != rhi::Device::InvalidBindlessIndex) {
                WaitForStorageWrites(PassCommand, Particles.DrawBuffer.GetHandle());
                WaitForStorageWrites(PassCommand, Particles.PuffBuffer.GetHandle());
                DispatchCompute(PassCommand, Pipelines.ParticleSixWayLightPipeline, Groups, Push);
            }
            if (Push.RibbonBufferBindless != rhi::Device::InvalidBindlessIndex) {
                WaitForStorageWrites(PassCommand, Particles.StateArena.GetBuffer().GetHandle());
                DispatchCompute(PassCommand, Pipelines.ParticleRibbonPipeline, Groups, Push);
                WaitForStorageWrites(PassCommand, StatsBuffer);
            }
            DispatchCompute(PassCommand, Pipelines.ParticleRunRangesPipeline, core::UVec3{1u, 1u, 1u}, Push);
            RecordParticleSort(PassCommand, Push);
        }
    );
}

// Bitonic sort: each block is sorted inside one group, then blocks of twice the size are merged until one is left.
void Renderer::ImplState::RecordParticleSort(rhi::CommandList& PassCommand, ParticleSimulatePushConstants Push) const {
    const rhi::BufferHandle SortBuffer = Particles.SortKeyBuffer.GetHandle();
    const core::UVec3 BlockGroups{Push.SortCount / ParticleSortBlock, 1u, 1u};
    const core::UVec3 StepGroups{
        (Push.SortCount / 2u + ParticleSortStepGroupSize - 1u) / ParticleSortStepGroupSize,
        1u,
        1u,
    };
    WaitForStorageWrites(PassCommand, SortBuffer);
    DispatchCompute(PassCommand, Pipelines.ParticleSortLocalPipeline, BlockGroups, Push);
    for (u32 BlockSize = ParticleSortBlock * 2u; BlockSize <= Push.SortCount; BlockSize <<= 1u) {
        Push.SortBlockSize = BlockSize;
        for (u32 Distance = BlockSize / 2u; Distance >= ParticleSortBlock; Distance >>= 1u) {
            Push.SortCompareDistance = Distance;
            WaitForStorageWrites(PassCommand, SortBuffer);
            DispatchCompute(PassCommand, Pipelines.ParticleSortStepPipeline, StepGroups, Push);
        }
        WaitForStorageWrites(PassCommand, SortBuffer);
        DispatchCompute(PassCommand, Pipelines.ParticleSortMergePipeline, BlockGroups, Push);
    }
}

void Renderer::ImplState::AddParticleDrawPass(FrameState& F, u32 Run, bool FirstParticlePass) {
    ParticleGpuState& State = Particles;

    const core::Vec3 Forward = glm::normalize(F.Camera.Forward);
    const core::Vec3 Right = glm::normalize(glm::cross(Forward, F.Camera.Up));
    const core::Vec3 Up = glm::cross(Right, Forward);
    const u32 RunCount = static_cast<u32>(State.RunSlotCounts.size());
    Graph.AddPass(
        "ParticlePass",
        [&](RenderGraph::PassBuilder& Builder) {
            ParticlePushConstants Push{};
            Push.GlobalsBufferBindless = FrameBuffers.Globals.GetBindlessIndex(F.RingSlot);
            Push.DrawBufferBindless = Builder.ReadBuffer(State.DrawBuffer);
            Push.SlotCount = State.RunSlotCounts[Run];
            Push.SortKeyBufferBindless = Builder.ReadBuffer(State.SortKeyBuffer);
            Push.StatsBufferBindless = Builder.ReadBuffer(State.Stats[F.RingSlot]);
            Push.RunCountWord = 1u + State.FrameEmitterCount + Run;
            Push.RunFirstWord = 1u + State.FrameEmitterCount + RunCount + Run;
            Push.CameraRight = core::Vec4{Right, 0.0f};
            Push.CameraUp = core::Vec4{Up, 0.0f};
            Push.CameraForward = core::Vec4{Forward, 0.0f};
            if (State.FrameHasRibbons) {
                Push.RibbonBufferBindless = Builder.ReadBuffer(State.RibbonBuffer);
            }
            Push.EmitterBufferBindless = State.Emitters.GetBindlessIndex(F.RingSlot);
            Builder.WriteOverColor(Targets.HdrSceneColor);
            WriteReactive(F, Builder);
            if (FirstParticlePass) {
                Builder.WriteClearedColor(Targets.ParticleRefractionShift, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
            } else {
                Builder.WriteOverColor(Targets.ParticleRefractionShift);
            }
            Push.DepthTextureBindless = Builder.ReadTexture(*F.ViewportDepth);
            if (VolumetricFog.FogActive) {
                Builder.ReadBuffer(VolumetricFog.FogIntegrated);
            }
            return Push;
        },
        [this, &F](rhi::CommandList& PassCommand, const ParticlePushConstants& Push) {
            PassCommand.SetSceneViewport(F.ViewW, F.ViewH);
            PassCommand.BindGraphicsPipeline(Pipelines.ParticlePipeline);
            PassCommand.PushConstants(Pipelines.ParticlePipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(Push.SlotCount * 6u, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
}

void Renderer::ImplState::AddParticleRefractionPass(FrameState& F) {
    AddFullscreenPass(
        "ParticleRefractionPass",
        Pipelines.ParticleRefractionPipeline,
        F.ViewW,
        F.ViewH,
        [&](RenderGraph::PassBuilder& Builder) {
            ParticleRefractionPushConstants Push{};
            Push.HdrTextureBindless = Builder.ReadTexture(Targets.HdrSceneColor);
            Push.ShiftTextureBindless = Builder.ReadTexture(Targets.ParticleRefractionShift);
            Push.AspectScale = core::Vec2{static_cast<f32>(F.ViewH) / static_cast<f32>(std::max(F.ViewW, 1u)), 1.0f};
            Builder.WriteOverColor(Targets.RefractedHdrColor);
            return Push;
        }
    );
    F.ResolvedHdr = &Targets.RefractedHdrColor;
}

}  // namespace plana::render
