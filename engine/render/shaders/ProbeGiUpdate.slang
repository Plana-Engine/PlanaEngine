// Realtime probe GI, steps 2 to 4: blend this frame's rays (ProbeGiTrace.slang) into the probes they were traced
// from, then move probes out of walls.
//
// 2. BlendIrradianceMain: one group per probe, one thread per irradiance texel. Each texel averages the rays'
//    radiance weighted by the cosine to its direction and keeps Hysteresis of its old value, less when the light
//    changed a lot (a light switched off fades out in a fraction of a second).
// 3. BlendDistanceMain: the same for the distance texels, with a sharp cosine lobe, storing mean and mean^2.
// 4. RelocateMain: one thread per probe. A probe most of whose rays hit back faces sits inside a wall: it moves
//    toward the nearest back face and stays off (state w = 0) until a later trace finds it outside. A probe too
//    close to a front face moves away from it. Offsets stay within 0.45 probe spacings of the grid point.

import PbrCommon;

[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> GiFloat4WriteBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<float2> GiFloat2WriteBuffers[];

#include "ProbeGi.slang"

[[vk::push_constant]] ConstantBuffer<GiPushConstants> Push;

// Share of a probe's rays that must hit back faces for it to count as inside a wall.
static const float GiBackFaceShare = 0.25;
// Sharpness of the distance texels' cosine lobe.
static const float GiDistanceLobePower = 50.0;
// Hysteresis when a texel's brightness changed by more than half: the probe follows within a few updates.
static const float GiFastHysteresis = 0.8;

groupshared float4 SharedRays[GiRaysPerProbe];
groupshared float3 SharedDirections[GiRaysPerProbe];

GpuSceneGlobals LoadGlobals() {
    return SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
}

float4 LoadRay(uint Slot, uint RayIndex) {
    return GiFloat4Buffers[NonUniformResourceIndex(Push.RayBufferBindless)][Slot * GiRaysPerProbe + RayIndex];
}

void LoadSharedRays(uint Slot, uint ThreadIndex, uint ThreadCount) {
    for (uint RayIndex = ThreadIndex; RayIndex < GiRaysPerProbe; RayIndex += ThreadCount) {
        SharedRays[RayIndex] = LoadRay(Slot, RayIndex);
        SharedDirections[RayIndex] = GiRayDirection(RayIndex, Push.RayRotation);
    }
    GroupMemoryBarrierWithGroupSync();
}

float MaxComponent(float3 Value) {
    return max(Value.x, max(Value.y, Value.z));
}

// Hysteresis of one irradiance texel: none before the probe's first update, less after a large change.
float IrradianceHysteresis(float4 State, float3 Old, float3 New) {
    if (State.w < 0.5) {
        return 0.0;
    }
    float OldBrightness = MaxComponent(Old);
    float NewBrightness = MaxComponent(New);
    if (abs(NewBrightness - OldBrightness) > 0.5 * max(OldBrightness, NewBrightness)) {
        return min(Push.Hysteresis, GiFastHysteresis);
    }
    return Push.Hysteresis;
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
    for (uint RayIndex = 0u; RayIndex < GiRaysPerProbe; ++RayIndex) {
        float4 Ray = SharedRays[RayIndex];
        float Weight = max(dot(TexelDirection, SharedDirections[RayIndex]), 0.0);
        if (Ray.w < 0.0 || Weight <= 0.0) {
            continue;
        }
        Sum += Ray.rgb * Weight;
        WeightSum += Weight;
    }
    float3 New = WeightSum > 0.0 ? Sum / WeightSum : float3(0.0, 0.0, 0.0);

    GpuSceneGlobals Globals = LoadGlobals();
    uint Probe = GiTracedProbe(Push, Slot);
    float4 State = LoadGiProbeState(Globals, Probe);
    uint Texel = Probe * GiIrradianceTexels * GiIrradianceTexels + LocalId.y * GiIrradianceTexels + LocalId.x;
    float3 Old = GiFloat4WriteBuffers[NonUniformResourceIndex(Globals.GiIrradianceBindless)][Texel].rgb;
    float Hysteresis = IrradianceHysteresis(State, Old, New);
    GiFloat4WriteBuffers[NonUniformResourceIndex(Globals.GiIrradianceBindless)][Texel] =
        float4(lerp(New, Old, Hysteresis), 1.0);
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
    // Distances past the probe's neighbors never decide a visibility test; clamping them keeps the variance small.
    float MaxDistance = 1.5 * length(Volume.Spacing.xyz);

    float3 TexelDirection = GiTexelDirection(LocalId.xy, GiDistanceTexels);
    float2 Sum = float2(0.0, 0.0);
    float WeightSum = 0.0;
    for (uint RayIndex = 0u; RayIndex < GiRaysPerProbe; ++RayIndex) {
        float Cosine = max(dot(TexelDirection, SharedDirections[RayIndex]), 0.0);
        if (Cosine <= 0.0) {
            continue;
        }
        float Weight = pow(Cosine, GiDistanceLobePower);
        float Distance = min(abs(SharedRays[RayIndex].w), MaxDistance);
        Sum += float2(Distance, Distance * Distance) * Weight;
        WeightSum += Weight;
    }
    float2 New = WeightSum > 0.0 ? Sum / WeightSum : float2(MaxDistance, MaxDistance * MaxDistance);

    float4 State = LoadGiProbeState(Globals, Probe);
    uint Texel = Probe * GiDistanceTexels * GiDistanceTexels + LocalId.y * GiDistanceTexels + LocalId.x;
    float2 Old = GiFloat2WriteBuffers[NonUniformResourceIndex(Globals.GiDistanceBindless)][Texel];
    float Hysteresis = State.w < 0.5 ? 0.0 : Push.Hysteresis;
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
    for (uint RayIndex = 0u; RayIndex < GiRaysPerProbe; ++RayIndex) {
        float Distance = LoadRay(Slot, RayIndex).w;
        float3 Direction = GiRayDirection(RayIndex, Push.RayRotation);
        if (Distance < 0.0) {
            ++BackFaceCount;
            // The trace stored a back face's distance as -0.2 times the real one.
            float BackDistance = -Distance * 5.0;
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
    bool InsideWall = float(BackFaceCount) > GiBackFaceShare * float(GiRaysPerProbe);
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
