static const uint GiRayGroupSize = 32u;
static const uint GiMaxRaysPerProbe = 256u;
static const uint GiIrradianceTexels = 8u;
static const uint GiDistanceTexels = 16u;
static const uint GiMaxVolumes = 8u;
static const uint GiMaxProbes = 16384u;
static const uint GiMaxProbesPerAxis = 64u;
static const uint GiAtlasProbesPerRow = 128u;

[[vk::binding(1, 0)]] StructuredBuffer<GpuGiVolume> GiVolumeBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<float4> GiFloat4Buffers[];
[[vk::binding(1, 0)]] StructuredBuffer<float2> GiFloat2Buffers[];

float2 GiSignNotZero(float2 V) {
    return float2(V.x >= 0.0 ? 1.0 : -1.0, V.y >= 0.0 ? 1.0 : -1.0);
}

float2 GiOctEncode(float3 Direction) {
    float3 D = Direction / (abs(Direction.x) + abs(Direction.y) + abs(Direction.z));
    float2 P = D.xy;
    if (D.z < 0.0) {
        P = (1.0 - abs(P.yx)) * GiSignNotZero(P);
    }
    return P;
}

float3 GiOctDecode(float2 P) {
    float3 D = float3(P, 1.0 - abs(P.x) - abs(P.y));
    if (D.z < 0.0) {
        D.xy = (1.0 - abs(D.yx)) * GiSignNotZero(D.xy);
    }
    return normalize(D);
}

float3 GiTexelDirection(uint2 Texel, uint TexelCount) {
    return GiOctDecode((float2(Texel) + 0.5) / float(TexelCount) * 2.0 - 1.0);
}

uint2 GiWrapTexel(int2 Texel, int TexelCount) {
    bool OutX = Texel.x < 0 || Texel.x >= TexelCount;
    bool OutY = Texel.y < 0 || Texel.y >= TexelCount;
    if (OutX && OutY) {
        return uint2(Texel.x < 0 ? TexelCount - 1 : 0, Texel.y < 0 ? TexelCount - 1 : 0);
    }
    if (OutX) {
        return uint2(clamp(Texel.x, 0, TexelCount - 1), TexelCount - 1 - Texel.y);
    }
    if (OutY) {
        return uint2(TexelCount - 1 - Texel.x, clamp(Texel.y, 0, TexelCount - 1));
    }
    return uint2(Texel);
}

float3 GiRayDirection(uint RayIndex, uint RayCount, float4 Rotation) {
    const float GoldenAngle = 2.39996323;
    float Z = 1.0 - (2.0 * float(RayIndex) + 1.0) / float(RayCount);
    float Radius = sqrt(saturate(1.0 - Z * Z));
    float Phi = float(RayIndex) * GoldenAngle;
    float3 Direction = float3(Radius * cos(Phi), Radius * sin(Phi), Z);
    return Direction + 2.0 * cross(Rotation.xyz, cross(Rotation.xyz, Direction) + Rotation.w * Direction);
}

GpuGiVolume LoadGiVolume(GpuSceneGlobals Globals, uint VolumeIndex) {
    return GiVolumeBuffers[NonUniformResourceIndex(Globals.GiVolumeBufferBindless)][VolumeIndex];
}

bool FindGiProbe(GpuSceneGlobals Globals, uint Probe, out GpuGiVolume OutVolume, out uint3 OutGrid) {
    OutGrid = uint3(0u, 0u, 0u);
    for (uint VolumeIndex = 0u; VolumeIndex < Globals.GiVolumeCount; ++VolumeIndex) {
        OutVolume = LoadGiVolume(Globals, VolumeIndex);
        uint3 Counts = OutVolume.CountsAndFirst.xyz;
        uint First = OutVolume.CountsAndFirst.w;
        if (Probe >= First && Probe < First + Counts.x * Counts.y * Counts.z) {
            uint Local = Probe - First;
            OutGrid = uint3(Local % Counts.x, (Local / Counts.x) % Counts.y, Local / (Counts.x * Counts.y));
            return true;
        }
    }
    OutVolume = LoadGiVolume(Globals, 0u);
    return false;
}

uint GiProbeIndex(GpuGiVolume Volume, uint3 Grid) {
    uint3 Counts = Volume.CountsAndFirst.xyz;
    return Volume.CountsAndFirst.w + Grid.x + Counts.x * (Grid.y + Counts.y * Grid.z);
}

float4 LoadGiProbeState(GpuSceneGlobals Globals, uint Probe) {
    return GiFloat4Buffers[NonUniformResourceIndex(Globals.GiProbeStateBindless)][Probe];
}

float3 GiProbePosition(GpuGiVolume Volume, uint3 Grid, float4 State) {
    return Volume.Origin.xyz + float3(Grid) * Volume.Spacing.xyz + State.xyz;
}

float GiMinSpacing(GpuGiVolume Volume) {
    return min(Volume.Spacing.x, min(Volume.Spacing.y, Volume.Spacing.z));
}

float2 GiAtlasUv(GpuGiVolume Volume, uint Probe, float2 OctahedralUv, uint TexelCount) {
    const float TileSize = float(TexelCount + 2u);
    const float2 Tile = float2(float(Probe % GiAtlasProbesPerRow), float(Probe / GiAtlasProbesPerRow));
    const float2 InTile = (1.0 + OctahedralUv * float(TexelCount)) / TileSize;
    return (Tile + InTile) * float2(1.0 / float(GiAtlasProbesPerRow), Volume.Origin.w);
}

float2 GiOctahedralUv(float3 Direction) {
    return GiOctEncode(Direction) * 0.5 + 0.5;
}

float3 SampleGiProbeIrradiance(GpuSceneGlobals Globals, GpuGiVolume Volume, uint Probe, float2 OctahedralUv) {
    const float2 Uv = GiAtlasUv(Volume, Probe, OctahedralUv, GiIrradianceTexels);
    return BindlessTextures[NonUniformResourceIndex(Globals.GiIrradianceAtlasBindless)].SampleLevel(Uv, 0.0).rgb;
}

float2 SampleGiProbeDistance(GpuSceneGlobals Globals, GpuGiVolume Volume, uint Probe, float3 Direction) {
    const float2 Uv = GiAtlasUv(Volume, Probe, GiOctahedralUv(Direction), GiDistanceTexels);
    return BindlessTextures[NonUniformResourceIndex(Globals.GiDistanceAtlasBindless)].SampleLevel(Uv, 0.0).rg;
}

// Reads the probes a little in front of the surface, towards the eye or the start of the ray that sees it. That lies
// `SeenDistance` away: further back along a short ray is the other side of the wall that the ray started on.
float3 GiLookupPoint(GpuGiVolume Volume, float SurfaceBias, float3 P, float3 N, float3 V, float SeenDistance) {
    const float Bias = SurfaceBias * GiMinSpacing(Volume);
    return P + N * (0.2 * Bias) + V * min(0.8 * Bias, SeenDistance);
}

bool IsInGiVolume(GpuGiVolume Volume, float3 LookupP) {
    float3 Local = (LookupP - Volume.Origin.xyz) / Volume.Spacing.xyz + 0.5;
    return all(Local >= 0.0) && all(Local <= float3(Volume.CountsAndFirst.xyz));
}

// How surely nothing stands between a probe and a point (Chebyshev's inequality on the distances the probe has seen).
float GiProbeSeesPoint(GpuSceneGlobals Globals, GpuGiVolume Volume, uint Probe, float3 ProbePosition, float3 P) {
    const float3 FromProbe = P - ProbePosition;
    const float Distance = length(FromProbe);
    const float2 Moments = SampleGiProbeDistance(Globals, Volume, Probe, FromProbe / max(Distance, 1e-4));
    if (Distance <= Moments.x) {
        return 1.0;
    }
    const float Variance = abs(Moments.y - Moments.x * Moments.x);
    const float Excess = Distance - Moments.x;
    const float Chebyshev = Variance / (Variance + Excess * Excess);
    return max(Chebyshev * Chebyshev * Chebyshev, 0.05);
}

// Small weights shrink further, so that a hidden probe counts only where no other is left.
float GiCrushSmallWeight(float Weight) {
    const float CrushThreshold = 0.2;
    const float Limited = max(Weight, 1e-6);
    return Limited < CrushThreshold ? Limited * Limited * Limited / (CrushThreshold * CrushThreshold) : Limited;
}

// The eight probes around a point.
struct GiCell {
    uint3 Base;
    float3 Alpha;
};

GiCell FindGiCell(GpuGiVolume Volume, float3 P) {
    const int3 Counts = int3(Volume.CountsAndFirst.xyz);
    const float3 GridPosition =
        clamp((P - Volume.Origin.xyz) / Volume.Spacing.xyz, float3(0.0, 0.0, 0.0), float3(Counts - 1));
    const int3 Base = min(int3(floor(GridPosition)), Counts - 2);
    GiCell Cell;
    Cell.Base = uint3(Base);
    Cell.Alpha = GridPosition - float3(Base);
    return Cell;
}

static const float3 GiLuminanceWeights = float3(0.2126, 0.7152, 0.0722);

// What the probes know about a surface: the light that falls on it, and how bright it is around the direction that the
// surface reflects. Both are 0 outside every volume and where no probe knows anything yet.
struct GiLight {
    bool InVolume;
    float3 Irradiance;
    float ReflectedLuminance;
};

bool SampleGiVolumeLight(GpuSceneGlobals Globals, GpuGiVolume Volume, float3 P, float3 BiasedP, float3 N,
                         float3 Reflected, inout GiLight Light) {
    const GiCell Cell = FindGiCell(Volume, BiasedP);
    float3 Sum = float3(0.0, 0.0, 0.0);
    float3 ReflectedSum = float3(0.0, 0.0, 0.0);
    float WeightSum = 0.0;
    const float2 IrradianceUv = GiOctahedralUv(N);
    const float2 ReflectedUv = GiOctahedralUv(Reflected);
    for (uint Corner = 0u; Corner < 8u; ++Corner) {
        const uint3 Offset = uint3(Corner & 1u, (Corner >> 1u) & 1u, (Corner >> 2u) & 1u);
        const uint3 Grid = Cell.Base + Offset;
        uint Probe = GiProbeIndex(Volume, Grid);
        float4 State = LoadGiProbeState(Globals, Probe);
        if (State.w < 0.5) {
            continue;
        }
        float3 ProbePosition = GiProbePosition(Volume, Grid, State);
        float3 Trilinear = lerp(1.0 - Cell.Alpha, Cell.Alpha, float3(Offset));
        float Weight = Trilinear.x * Trilinear.y * Trilinear.z;

        float3 ToProbe = normalize(ProbePosition - P);
        float Facing = (dot(ToProbe, N) + 1.0) * 0.5;
        const float Visibility = Facing * Facing + 0.2;
        Weight *= GiCrushSmallWeight(Visibility * GiProbeSeesPoint(Globals, Volume, Probe, ProbePosition, BiasedP));
        Sum += SampleGiProbeIrradiance(Globals, Volume, Probe, IrradianceUv) * Weight;
        ReflectedSum += SampleGiProbeIrradiance(Globals, Volume, Probe, ReflectedUv) * Weight;
        WeightSum += Weight;
    }
    if (WeightSum <= 0.0) {
        return false;
    }
    Light.Irradiance = Sum / WeightSum;
    Light.ReflectedLuminance = dot(ReflectedSum / WeightSum, GiLuminanceWeights);
    return true;
}

// Inside a volume only its probes tell the light. Where they know nothing yet it is dark: the sky is hundreds of times
// brighter than a room, and light that enters the probes once takes many seconds to fade.
GiLight SampleGiLight(GpuSceneGlobals Globals, float3 P, float3 N, float3 Reflected, float3 V, float SeenDistance) {
    GiLight Light;
    Light.InVolume = false;
    Light.Irradiance = float3(0.0, 0.0, 0.0);
    Light.ReflectedLuminance = 0.0;
    for (uint VolumeIndex = 0u; VolumeIndex < Globals.GiVolumeCount; ++VolumeIndex) {
        const GpuGiVolume Volume = LoadGiVolume(Globals, VolumeIndex);
        const float3 LookupP = GiLookupPoint(Volume, Globals.GiSurfaceBiasFraction, P, N, V, SeenDistance);
        if (!IsInGiVolume(Volume, LookupP)) {
            continue;
        }
        Light.InVolume = true;
        if (SampleGiVolumeLight(Globals, Volume, P, LookupP, N, Reflected, Light)) {
            break;
        }
    }
    return Light;
}

float3 BlendGiIrradiance(GpuSceneGlobals Globals, float3 P, float3 N, float3 V, float SeenDistance,
                         float3 IrradianceOutsideVolumes) {
    const GiLight Light = SampleGiLight(Globals, P, N, N, V, SeenDistance);
    return Light.InVolume ? Light.Irradiance : IrradianceOutsideVolumes;
}

// The light that reaches a point in the air from all around, on average. The alpha is how surely the probes see the
// point; the color is already multiplied by it.
float4 SampleGiVolumeInAir(GpuSceneGlobals Globals, GpuGiVolume Volume, float3 P) {
    const GiCell Cell = FindGiCell(Volume, P);
    const float2 FromAbove = GiOctahedralUv(float3(0.0, 1.0, 0.0));
    const float2 FromBelow = GiOctahedralUv(float3(0.0, -1.0, 0.0));
    float4 Sum = float4(0.0, 0.0, 0.0, 0.0);
    for (uint Corner = 0u; Corner < 8u; ++Corner) {
        const uint3 Offset = uint3(Corner & 1u, (Corner >> 1u) & 1u, (Corner >> 2u) & 1u);
        const uint3 Grid = Cell.Base + Offset;
        const uint Probe = GiProbeIndex(Volume, Grid);
        const float4 State = LoadGiProbeState(Globals, Probe);
        const float3 Trilinear = lerp(1.0 - Cell.Alpha, Cell.Alpha, float3(Offset));
        const float Share = Trilinear.x * Trilinear.y * Trilinear.z;
        if (State.w < 0.5 || Share <= 0.0) {
            continue;
        }
        const float Weight = Share * GiCrushSmallWeight(GiProbeSeesPoint(
                                         Globals, Volume, Probe, GiProbePosition(Volume, Grid, State), P));
        const float3 Light = 0.5 * (SampleGiProbeIrradiance(Globals, Volume, Probe, FromAbove) +
                                    SampleGiProbeIrradiance(Globals, Volume, Probe, FromBelow));
        Sum += float4(Light, 1.0) * Weight;
    }
    return Sum;
}

// What the probes know about the light that reaches a point in the air from all around.
struct GiLightInAir {
    float3 Light;
    float OutsideShare; // of the light outside all volumes, which the caller knows
};

// Inside a volume only its probes tell the light of the air, as for a surface. Air has no wall that hides where a
// volume ends, so its light fades out over one more cell, as far as the outer probes see.
GiLightInAir SampleGiLightInAir(GpuSceneGlobals Globals, float3 P) {
    GiLightInAir Air;
    Air.Light = float3(0.0, 0.0, 0.0);
    Air.OutsideShare = 1.0;
    bool InVolume = false;
    for (uint VolumeIndex = 0u; VolumeIndex < Globals.GiVolumeCount; ++VolumeIndex) {
        const GpuGiVolume Volume = LoadGiVolume(Globals, VolumeIndex);
        const float3 Local = (P - Volume.Origin.xyz) / Volume.Spacing.xyz + 0.5;
        const float3 Beyond = max(-Local, Local - float3(Volume.CountsAndFirst.xyz));
        const float CellsOutside = max(max(Beyond.x, Beyond.y), Beyond.z);
        if (CellsOutside >= 1.0) {
            continue;
        }
        const float4 Seen = SampleGiVolumeInAir(Globals, Volume, P);
        if (CellsOutside > 0.0) {
            const float Fade = Air.OutsideShare * (1.0 - CellsOutside);
            Air.Light += Seen.rgb * Fade;
            Air.OutsideShare -= Seen.a * Fade;
            continue;
        }
        InVolume = true;
        if (Seen.a > 0.0) {
            Air.Light += Seen.rgb * (Air.OutsideShare / Seen.a);
            break;
        }
    }
    if (InVolume) {
        Air.OutsideShare = 0.0;
    }
    return Air;
}

static const float GiMissDistance = 1.0e4;

uint GiTracedProbe(GiPushConstants Constants, uint Slot) {
    return (Constants.FirstProbe + Slot) % max(Constants.TotalProbes, 1u);
}
