import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> GiFloat4WriteBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<float2> GiFloat2WriteBuffers[];

#include "ProbeGi.slang"

[[vk::push_constant]] ConstantBuffer<GiPushConstants> Push;

static const float GiBackFaceShare = 0.25;
static const float GiDistanceLobePower = 50.0;

groupshared float4 SharedRays[GiMaxRaysPerProbe];
groupshared float3 SharedDirections[GiMaxRaysPerProbe];

GpuSceneGlobals LoadGlobals() {
    return SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
}

float4 LoadRay(uint Slot, uint RayIndex) {
    return GiFloat4Buffers[NonUniformResourceIndex(Push.RayBufferBindless)][Slot * Push.RaysPerProbe + RayIndex];
}

void LoadSharedRays(uint Slot, uint ThreadIndex, uint ThreadCount) {
    for (uint RayIndex = ThreadIndex; RayIndex < Push.RaysPerProbe; RayIndex += ThreadCount) {
        SharedRays[RayIndex] = LoadRay(Slot, RayIndex);
        SharedDirections[RayIndex] = GiRayDirection(RayIndex, Push.RaysPerProbe, Push.RayRotation);
    }
    GroupMemoryBarrierWithGroupSync();
}

float MaxComponent(float3 Value) {
    return max(Value.x, max(Value.y, Value.z));
}

// The mean of a texel's last few updates and their variance over a longer time, packed into the alpha channel of its
// irradiance.
struct RecentLight {
    float Mean;
    float Variance;

    static RecentLight Unpack(float Packed) {
        const float2 Halves = unpackHalf2x16ToFloat(asuint(Packed));
        return RecentLight(Halves.x, Halves.y);
    }

    float Pack() {
        const float HalfMax = 65504.0;
        return asfloat(packHalf2x16(min(float2(Mean, Variance), HalfMax)));
    }

    [mutating]
    void Add(float Brightness) {
        const float MeanWeight = 0.15;
        const float VarianceWeight = 0.03;
        const float Before = Brightness - Mean;
        Mean += Before * MeanWeight;
        Variance = lerp(Variance, Before * (Brightness - Mean), VarianceWeight);
    }
};

// 1 when the light changed for good: the recent mean then leaves the history by more than its noise. One rare ray that
// hits a small bright surface raises the noise as much, so it keeps its small share and the light does not flash.
float LightChange(RecentLight Recent, float3 Old) {
    const float Deviation = max(sqrt(Recent.Variance), 1e-4);
    return smoothstep(1.3, 2.3, abs(Recent.Mean - MaxComponent(Old)) / Deviation);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void BlendIrradianceMain(uint3 GroupId : SV_GroupID, uint3 LocalId : SV_GroupThreadID,
                         uint LocalIndex : SV_GroupIndex) {
    uint Slot = GroupId.y;
    if (Slot >= Push.ProbeCount) {
        return;
    }
    LoadSharedRays(Slot, LocalIndex, GiIrradianceTexels * GiIrradianceTexels);

    float3 TexelDirection = GiTexelDirection(LocalId.xy, GiIrradianceTexels);
    float3 Sum = float3(0.0, 0.0, 0.0);
    float WeightSum = 0.0;
    for (uint RayIndex = 0u; RayIndex < Push.RaysPerProbe; ++RayIndex) {
        float4 Ray = SharedRays[RayIndex];
        float Weight = max(dot(TexelDirection, SharedDirections[RayIndex]), 0.0);
        if (Ray.w < 0.0 || Weight <= 0.0) {
            continue;
        }
        Sum += Ray.rgb * Weight;
        WeightSum += Weight;
    }
    float3 New = WeightSum > 0.0 ? Sum / (WeightSum * Push.Exposure) : float3(0.0, 0.0, 0.0);

    GpuSceneGlobals Globals = LoadGlobals();
    uint Probe = GiTracedProbe(Push, Slot);
    float4 State = LoadGiProbeState(Globals, Probe);
    uint Texel = Probe * GiIrradianceTexels * GiIrradianceTexels + LocalId.y * GiIrradianceTexels + LocalId.x;
    const float4 Stored = GiFloat4WriteBuffers[NonUniformResourceIndex(Globals.GiIrradianceBindless)][Texel];
    RecentLight Recent = RecentLight(MaxComponent(New), 0.0);
    float Hysteresis = 0.0;
    if (State.w >= 0.5) {
        Recent = RecentLight.Unpack(Stored.a);
        Recent.Add(MaxComponent(New));
        const float Change = LightChange(Recent, Stored.rgb);
        Hysteresis = lerp(Push.HistoryWeight, min(Push.HistoryWeight, Push.FastHistoryWeight), Change);
        // The change itself was part of the variance; without it the probe follows the rest of the way as fast.
        Recent.Variance *= 1.0 - 0.6 * Change;
    }
    GiFloat4WriteBuffers[NonUniformResourceIndex(Globals.GiIrradianceBindless)][Texel] =
        float4(lerp(New, Stored.rgb, Hysteresis), Recent.Pack());
}

[shader("compute")]
[numthreads(16, 16, 1)]
void BlendDistanceMain(uint3 GroupId : SV_GroupID, uint3 LocalId : SV_GroupThreadID, uint LocalIndex : SV_GroupIndex) {
    uint Slot = GroupId.y;
    if (Slot >= Push.ProbeCount) {
        return;
    }
    LoadSharedRays(Slot, LocalIndex, GiDistanceTexels * GiDistanceTexels);

    GpuSceneGlobals Globals = LoadGlobals();
    uint Probe = GiTracedProbe(Push, Slot);
    GpuGiVolume Volume;
    uint3 Grid;
    FindGiProbe(Globals, Probe, Volume, Grid);
    float MaxDistance = 1.5 * length(Volume.Spacing.xyz);

    float3 TexelDirection = GiTexelDirection(LocalId.xy, GiDistanceTexels);
    float2 Sum = float2(0.0, 0.0);
    float WeightSum = 0.0;
    for (uint RayIndex = 0u; RayIndex < Push.RaysPerProbe; ++RayIndex) {
        float Cosine = max(dot(TexelDirection, SharedDirections[RayIndex]), 0.0);
        if (Cosine <= 0.0) {
            continue;
        }
        float Weight = pow(Cosine, GiDistanceLobePower);
        const float HitDistance = SharedRays[RayIndex].w;
        // A back face counts as much nearer, so that light does not leak through the wall it belongs to.
        const float OccluderDistance = HitDistance < 0.0 ? -0.2 * HitDistance : HitDistance;
        float Distance = min(OccluderDistance, MaxDistance);
        Sum += float2(Distance, Distance * Distance) * Weight;
        WeightSum += Weight;
    }
    float2 New = WeightSum > 0.0 ? Sum / WeightSum : float2(MaxDistance, MaxDistance * MaxDistance);

    float4 State = LoadGiProbeState(Globals, Probe);
    uint Texel = Probe * GiDistanceTexels * GiDistanceTexels + LocalId.y * GiDistanceTexels + LocalId.x;
    float2 Old = GiFloat2WriteBuffers[NonUniformResourceIndex(Globals.GiDistanceBindless)][Texel];
    float Hysteresis = State.w < 0.5 ? 0.0 : Push.HistoryWeight;
    GiFloat2WriteBuffers[NonUniformResourceIndex(Globals.GiDistanceBindless)][Texel] = lerp(New, Old, Hysteresis);
}

[shader("compute")]
[numthreads(32, 1, 1)]
void RelocateMain(uint3 ThreadId : SV_DispatchThreadID) {
    uint Slot = ThreadId.x;
    if (Slot >= Push.ProbeCount) {
        return;
    }
    GpuSceneGlobals Globals = LoadGlobals();
    uint Probe = GiTracedProbe(Push, Slot);
    GpuGiVolume Volume;
    uint3 Grid;
    if (!FindGiProbe(Globals, Probe, Volume, Grid)) {
        return;
    }

    uint BackFaceCount = 0u;
    float ClosestBackDistance = GiMissDistance;
    float3 ClosestBackDirection = float3(0.0, 0.0, 0.0);
    float ClosestFrontDistance = GiMissDistance;
    float3 ClosestFrontDirection = float3(0.0, 0.0, 0.0);
    for (uint RayIndex = 0u; RayIndex < Push.RaysPerProbe; ++RayIndex) {
        float Distance = LoadRay(Slot, RayIndex).w;
        float3 Direction = GiRayDirection(RayIndex, Push.RaysPerProbe, Push.RayRotation);
        if (Distance < 0.0) {
            ++BackFaceCount;
            float BackDistance = -Distance;
            if (BackDistance < ClosestBackDistance) {
                ClosestBackDistance = BackDistance;
                ClosestBackDirection = Direction;
            }
        } else if (Distance < ClosestFrontDistance) {
            ClosestFrontDistance = Distance;
            ClosestFrontDirection = Direction;
        }
    }

    float4 State = LoadGiProbeState(Globals, Probe);
    float3 Offset = State.xyz;
    float MinFrontDistance = 0.2 * GiMinSpacing(Volume);
    bool InsideWall = float(BackFaceCount) > GiBackFaceShare * float(Push.RaysPerProbe);
    if (InsideWall) {
        Offset += ClosestBackDirection * (ClosestBackDistance + 0.5 * MinFrontDistance);
    } else if (ClosestFrontDistance < MinFrontDistance) {
        Offset -= ClosestFrontDirection * (MinFrontDistance - ClosestFrontDistance);
    }
    float3 MaxOffset = 0.45 * Volume.Spacing.xyz;
    Offset = clamp(Offset, -MaxOffset, MaxOffset);
    GiFloat4WriteBuffers[NonUniformResourceIndex(Globals.GiProbeStateBindless)][Probe] =
        float4(Offset, InsideWall ? 0.0 : 1.0);
}
