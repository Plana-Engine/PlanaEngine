// Where a mesh stands in a frame: which of its copies a vertex belongs to and how the wind bends it. Every pass that
// draws a mesh goes through here, so its shadow and its depth move with it.
module MeshPlacement;

import PbrCommon;

// The last part of the distance a copy is seen at, over which it shrinks away.
static const float CopyShrinkShare = 0.2;

// Wave vectors of the gusts, in waves per world pattern period so that the pattern meets itself again there.
static const float2 GustWaves[4] = { float2(17.0, 5.0), float2(-9.0, 27.0), float2(37.0, -31.0), float2(43.0, 58.0) };
static const float2 PlantPhaseWaves = float2(311.0, -173.0);
static const float SwayHz = 0.7;
static const float SwayShare = 0.25;
static const float FlutterHz = 3.7;
static const float FlutterRadiansPerM = 11.0;
static const float FlutterFullHeightM = 0.3;
// The wind that the material's bend and flutter are given for.
static const float ReferenceWindMps = 10.0;

float4x4 CopyMatrix(GpuMeshCopy Copy, float Scale) {
    const float3 V = Copy.RotationAndVisibleM.xyz;
    const float W = sqrt(saturate(1.0 - dot(V, V)));
    const float3 P = Copy.PositionAndScale.xyz;
    return float4x4(
        Scale * (1.0 - 2.0 * (V.y * V.y + V.z * V.z)), Scale * 2.0 * (V.x * V.y - W * V.z),
        Scale * 2.0 * (V.x * V.z + W * V.y), P.x,
        Scale * 2.0 * (V.x * V.y + W * V.z), Scale * (1.0 - 2.0 * (V.x * V.x + V.z * V.z)),
        Scale * 2.0 * (V.y * V.z - W * V.x), P.y,
        Scale * 2.0 * (V.x * V.z - W * V.y), Scale * 2.0 * (V.y * V.z + W * V.x),
        Scale * (1.0 - 2.0 * (V.x * V.x + V.y * V.y)), P.z,
        0.0, 0.0, 0.0, 1.0);
}

// Where a mesh is rooted in the ground, now and in the frame before.
public struct MeshRoot {
    public float3 Position;
    public float3 PreviousPosition;
};

public MeshRoot RootOf(GpuInstanceData Instance) {
    const float4 Origin = float4(0.0, 0.0, 0.0, 1.0);
    return { mul(Instance.CameraRelativeModel, Origin).xyz, mul(Instance.PreviousCameraRelativeModel, Origin).xyz };
}

// Moves the instance to one of its copies.
public MeshRoot PlaceCopy(inout GpuInstanceData Instance, GpuMeshCopy Copy) {
    const float3 Root = mul(Instance.CameraRelativeModel, float4(Copy.PositionAndScale.xyz, 1.0)).xyz;
    const float Seen = saturate((1.0 - length(Root) / max(Copy.RotationAndVisibleM.w, 1e-3)) / CopyShrinkShare);
    const float4x4 Placed = CopyMatrix(Copy, Copy.PositionAndScale.w * Seen);
    Instance.CameraRelativeModel = mul(Instance.CameraRelativeModel, Placed);
    Instance.PreviousCameraRelativeModel = mul(Instance.PreviousCameraRelativeModel, Placed);
    const MeshRoot Rooted = RootOf(Instance);
    Instance.CameraRelativeModel = mul(Instance.CameraRelativeModel, Instance.CopyLocalModel);
    Instance.PreviousCameraRelativeModel = mul(Instance.PreviousCameraRelativeModel, Instance.CopyLocalModel);
    return Rooted;
}

public struct WindMoment {
    public float2 VelocityMps;
    public float Gustiness;
    public float2 TravelM;
    public float TimeSec;
};

public WindMoment CurrentWind(GpuSceneGlobals Globals) {
    return { Globals.WindVelocityMps, Globals.WindGustStrength, Globals.WindTravelM.xy, Globals.WindSec.x };
}

public WindMoment PreviousWind(GpuSceneGlobals Globals) {
    return { Globals.WindVelocityMps, Globals.WindGustStrength, Globals.WindTravelM.zw, Globals.WindSec.y };
}

float WavePhase(float2 Waves, float2 WrappedXzM) {
    return dot(Waves, WrappedXzM) * (2.0 * Pi / float(WorldPatternPeriodM));
}

// How the wind takes hold of one plant.
public struct WindHold {
    float2 Push;
    float LeafPhase;
};

public WindHold HoldPlantInWind(GpuSceneGlobals Globals, WindMoment Wind, float3 CameraRelativeRoot) {
    const float2 RootXz = CameraRelativeRoot.xz + Globals.PatternOriginAndTime.xz;
    float Gust = 0.0;
    [unroll]
    for (uint Wave = 0u; Wave < 4u; ++Wave) {
        Gust += 0.25 * sin(WavePhase(GustWaves[Wave], RootXz - Wind.TravelM) + float(Wave));
    }
    const float PlantPhase = WavePhase(PlantPhaseWaves, RootXz);
    const float Sway = SwayShare * sin(2.0 * Pi * SwayHz * Wind.TimeSec + PlantPhase);
    WindHold Hold;
    Hold.Push = Wind.VelocityMps / ReferenceWindMps * max(1.0 + Wind.Gustiness * Gust + Sway, 0.0);
    Hold.LeafPhase = 2.0 * Pi * FlutterHz * Wind.TimeSec + PlantPhase;
    return Hold;
}

public bool MovesInWind(GpuMaterialData Material) {
    return Material.WindBend > 0.0 || Material.WindFlutterM > 0.0;
}

// Bends a mesh over from its root, further the higher up, and lets its leaves tremble.
public float3 BendInWind(float3 Position, float3 Root, float3 Normal, GpuMaterialData Material, WindHold Hold) {
    const float3 Upright = Position - Root;
    const float Height = max(Upright.y, 0.0);
    float3 Bent = Upright;
    Bent.xz += Hold.Push * (Material.WindBend * Height * Height);
    Bent *= length(Upright) / max(length(Bent), 1e-5);
    const float LeafPhase = Hold.LeafPhase + FlutterRadiansPerM * dot(Upright, float3(1.0, 0.7, 1.3));
    const float Flutter = Material.WindFlutterM * length(Hold.Push) * saturate(Height / FlutterFullHeightM);
    return Root + Bent + Normal * (Flutter * sin(LeafPhase));
}
