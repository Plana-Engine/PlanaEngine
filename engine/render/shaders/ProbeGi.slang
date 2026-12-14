// Realtime probe GI: shared probe layout, octahedral maps and the irradiance lookup of shaded surfaces.
//
// Textually included after PbrCommon is imported and SceneGlobalsBuffers is declared. A GI volume is a box of probes
// (GpuGiVolume, smallest boxes first). Each probe keeps three things, indexed by its probe index:
// - its irradiance (E / Pi, the same units as the IBL irradiance cube times IblIntensity) as a GiIrradianceTexels^2
//   octahedral map of float4 texels;
// - the distance to what it sees as a GiDistanceTexels^2 octahedral map of (mean, mean^2) float2 texels, which keeps
//   light from leaking through walls (Chebyshev visibility test);
// - its state float4: xyz = offset from its grid position (moved out of walls), w = 1 once it has been traced.
// ProbeGiTrace.slang traces the rays, ProbeGiUpdate.slang blends them into the maps. Method: Majercik et al. 2019,
// "Dynamic Diffuse Global Illumination with Ray-Traced Irradiance Fields".

static const uint GiRaysPerProbe = 128u;
static const uint GiIrradianceTexels = 8u;
static const uint GiDistanceTexels = 16u;
static const uint GiMaxVolumes = 8u;
static const uint GiMaxProbes = 16384u;
static const uint GiMaxProbesPerAxis = 64u;

[[vk::binding(1, 0)]] StructuredBuffer<GpuGiVolume> GiVolumeBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<float4> GiFloat4Buffers[];
[[vk::binding(1, 0)]] StructuredBuffer<float2> GiFloat2Buffers[];

float2 GiSignNotZero(float2 V) {
    return float2(V.x >= 0.0 ? 1.0 : -1.0, V.y >= 0.0 ? 1.0 : -1.0);
}

// Octahedral map coordinate in [-1, 1]^2 of a unit direction (+Z at the center, -Z at the four corners).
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

// Direction at the center of texel (x, y) of a TexelCount^2 octahedral map.
float3 GiTexelDirection(uint2 Texel, uint TexelCount) {
    return GiOctDecode((float2(Texel) + 0.5) / float(TexelCount) * 2.0 - 1.0);
}

// The texel a bilinear tap one texel past the map's border reads: the octahedral map folds onto itself at its
// edges, a column past the left or right edge mirrors top to bottom, a row past the top or bottom mirrors left to
// right, and a tap past a corner reads the opposite corner.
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

// Bilinear taps of a TexelCount^2 octahedral map toward Direction: texel indices (y * TexelCount + x) and weights.
void GiOctBilinearTaps(float3 Direction, uint TexelCount, out uint Indices[4], out float Weights[4]) {
    float2 Coordinate = (GiOctEncode(Direction) * 0.5 + 0.5) * float(TexelCount) - 0.5;
    int2 Base = int2(floor(Coordinate));
    float2 Fraction = Coordinate - float2(Base);
    for (uint Tap = 0u; Tap < 4u; ++Tap) {
        int2 Offset = int2(int(Tap & 1u), int(Tap >> 1u));
        uint2 Texel = GiWrapTexel(Base + Offset, int(TexelCount));
        Indices[Tap] = Texel.y * TexelCount + Texel.x;
        float2 Axis = float2(Offset.x == 0 ? 1.0 - Fraction.x : Fraction.x,
                             Offset.y == 0 ? 1.0 - Fraction.y : Fraction.y);
        Weights[Tap] = Axis.x * Axis.y;
    }
}

// Spherical Fibonacci direction RayIndex of GiRaysPerProbe, turned by the frame's rotation (quaternion xyzw).
float3 GiRayDirection(uint RayIndex, float4 Rotation) {
    const float GoldenAngle = 2.39996323;
    float Z = 1.0 - (2.0 * float(RayIndex) + 1.0) / float(GiRaysPerProbe);
    float Radius = sqrt(saturate(1.0 - Z * Z));
    float Phi = float(RayIndex) * GoldenAngle;
    float3 Direction = float3(Radius * cos(Phi), Radius * sin(Phi), Z);
    return Direction + 2.0 * cross(Rotation.xyz, cross(Rotation.xyz, Direction) + Rotation.w * Direction);
}

GpuGiVolume LoadGiVolume(GpuSceneGlobals Globals, uint VolumeIndex) {
    return GiVolumeBuffers[NonUniformResourceIndex(Globals.GiVolumeBufferBindless)][VolumeIndex];
}

// Volume and grid coordinate of a probe; false when no volume holds it.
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

// Camera-relative position of a probe: its grid point plus its offset out of walls.
float3 GiProbePosition(GpuGiVolume Volume, uint3 Grid, float4 State) {
    return Volume.Origin.xyz + float3(Grid) * Volume.Spacing.xyz + State.xyz;
}

float GiMinSpacing(GpuGiVolume Volume) {
    return min(Volume.Spacing.x, min(Volume.Spacing.y, Volume.Spacing.z));
}

float3 SampleGiProbeIrradiance(GpuSceneGlobals Globals, uint Probe, float3 Direction) {
    uint Indices[4];
    float Weights[4];
    GiOctBilinearTaps(Direction, GiIrradianceTexels, Indices, Weights);
    uint Base = Probe * GiIrradianceTexels * GiIrradianceTexels;
    float3 Sum = float3(0.0, 0.0, 0.0);
    for (uint Tap = 0u; Tap < 4u; ++Tap) {
        Sum += GiFloat4Buffers[NonUniformResourceIndex(Globals.GiIrradianceBindless)][Base + Indices[Tap]].rgb *
               Weights[Tap];
    }
    return Sum;
}

float2 SampleGiProbeDistance(GpuSceneGlobals Globals, uint Probe, float3 Direction) {
    uint Indices[4];
    float Weights[4];
    GiOctBilinearTaps(Direction, GiDistanceTexels, Indices, Weights);
    uint Base = Probe * GiDistanceTexels * GiDistanceTexels;
    float2 Sum = float2(0.0, 0.0);
    for (uint Tap = 0u; Tap < 4u; ++Tap) {
        Sum += GiFloat2Buffers[NonUniformResourceIndex(Globals.GiDistanceBindless)][Base + Indices[Tap]] * Weights[Tap];
    }
    return Sum;
}

// The lookup point of a surface point: moved off the surface toward the normal and the viewer, so a probe just behind
// a thin wall does not count and a wall face belongs to the room it faces.
float3 GiLookupPoint(GpuGiVolume Volume, float3 P, float3 N, float3 V) {
    const float SurfaceBias = 0.3;
    return P + (N * 0.2 + V * 0.8) * (SurfaceBias * GiMinSpacing(Volume));
}

// True when LookupP lies in the volume's box (its probe cells). No fade past the faces: the faces are usually walls,
// and a fade would hand the room behind the wall this room's light.
bool IsInGiVolume(GpuGiVolume Volume, float3 LookupP) {
    float3 Local = (LookupP - Volume.Origin.xyz) / Volume.Spacing.xyz + 0.5;
    return all(Local >= 0.0) && all(Local <= float3(Volume.CountsAndFirst.xyz));
}

// Irradiance of one volume at camera-relative P with normal N, V toward the viewer: the 8 surrounding probes,
// weighted by trilinear distance, by whether the probe lies in front of the surface and by whether it can see the
// point (the probe's distance map). The lookup point moves off the surface toward the normal and the viewer, so a
// probe just behind a thin wall does not count. False when no probe there has been traced yet.
bool SampleGiVolumeIrradiance(GpuSceneGlobals Globals, GpuGiVolume Volume, float3 P, float3 BiasedP, float3 N,
                              out float3 OutIrradiance) {
    OutIrradiance = float3(0.0, 0.0, 0.0);
    int3 Counts = int3(Volume.CountsAndFirst.xyz);
    float3 GridPosition = clamp((BiasedP - Volume.Origin.xyz) / Volume.Spacing.xyz, float3(0.0, 0.0, 0.0),
                                float3(Counts - 1));
    int3 Base = min(int3(floor(GridPosition)), Counts - 2);
    float3 Alpha = GridPosition - float3(Base);
    float3 Sum = float3(0.0, 0.0, 0.0);
    float WeightSum = 0.0;
    for (uint Corner = 0u; Corner < 8u; ++Corner) {
        int3 Offset = int3(int(Corner & 1u), int((Corner >> 1u) & 1u), int((Corner >> 2u) & 1u));
        uint3 Grid = uint3(Base + Offset);
        uint Probe = GiProbeIndex(Volume, Grid);
        float4 State = LoadGiProbeState(Globals, Probe);
        if (State.w < 0.5) {
            continue;
        }
        float3 ProbePosition = GiProbePosition(Volume, Grid, State);
        float3 Trilinear = lerp(1.0 - Alpha, Alpha, float3(Offset));
        float Weight = Trilinear.x * Trilinear.y * Trilinear.z;

        // Smooth backface test: a probe behind the surface counts little.
        float3 ToProbe = normalize(ProbePosition - P);
        float Facing = (dot(ToProbe, N) + 1.0) * 0.5;
        float Visibility = Facing * Facing + 0.2;

        // Chebyshev test against the probe's distance map: can the probe see the lookup point?
        float3 FromProbe = BiasedP - ProbePosition;
        float Distance = length(FromProbe);
        float2 Moments = SampleGiProbeDistance(Globals, Probe, FromProbe / max(Distance, 1e-4));
        if (Distance > Moments.x) {
            float Variance = abs(Moments.y - Moments.x * Moments.x);
            float Excess = Distance - Moments.x;
            float Chebyshev = Variance / (Variance + Excess * Excess);
            Visibility *= max(Chebyshev * Chebyshev * Chebyshev, 0.05);
        }
        Visibility = max(Visibility, 1e-6);
        // Crush tiny weights, so a probe that barely sees the point does not tint it.
        const float CrushThreshold = 0.2;
        if (Visibility < CrushThreshold) {
            Visibility *= Visibility * Visibility / (CrushThreshold * CrushThreshold);
        }
        Weight *= Visibility;
        Sum += SampleGiProbeIrradiance(Globals, Probe, N) * Weight;
        WeightSum += Weight;
    }
    if (WeightSum <= 0.0) {
        return false;
    }
    OutIrradiance = Sum / WeightSum;
    return true;
}

// Probe GI irradiance at camera-relative P (E / Pi, scene units) from the first volume (smallest first) whose box
// holds the lookup point, and the share of the point it covers (1 or 0). The caller lights the rest (1 - OutCoverage)
// with the IBL and reflection probes.
float3 SampleGiIrradiance(GpuSceneGlobals Globals, float3 P, float3 N, float3 V, out float OutCoverage) {
    OutCoverage = 0.0;
    float3 Sum = float3(0.0, 0.0, 0.0);
    for (uint VolumeIndex = 0u; VolumeIndex < Globals.GiVolumeCount && OutCoverage < 0.999; ++VolumeIndex) {
        GpuGiVolume Volume = LoadGiVolume(Globals, VolumeIndex);
        float3 LookupP = GiLookupPoint(Volume, P, N, V);
        float Weight = 1.0 - OutCoverage;
        float3 Irradiance;
        if (!IsInGiVolume(Volume, LookupP) || !SampleGiVolumeIrradiance(Globals, Volume, P, LookupP, N, Irradiance)) {
            continue;
        }
        Sum += Irradiance * Weight;
        OutCoverage += Weight;
    }
    return Sum;
}

// Matches GiPushConstants in RendererGpuTypes.h (64 bytes): the push constants of every probe GI pass.
struct GiPushConstants {
    uint GlobalsBufferBindless;
    uint RayBufferBindless;      // float4 per ray: rgb = radiance, w = hit distance (negative = a back face)
    uint InstanceBufferBindless; // GpuInstanceData; a hit's instance custom index is its instance index
    uint VertexBufferBindless;   // vertex arena (48-byte static vertices) read as uint words
    uint IndexBufferBindless;    // index arena (u32)
    uint TotalProbes;
    uint FirstProbe;             // probes traced this frame: ProbeCount from FirstProbe on, wrapping at TotalProbes
    uint ProbeCount;
    float4 RayRotation;          // quaternion xyzw turning this frame's ray directions
    float Hysteresis;            // share of a probe's old light an update keeps once it has history
    uint Reserved0;
    uint Reserved1;
    uint Reserved2;
};

// Distance a ray that hits nothing records.
static const float GiMissDistance = 1.0e4;

// Probe index of the Slot-th probe traced this frame.
uint GiTracedProbe(GiPushConstants Constants, uint Slot) {
    return (Constants.FirstProbe + Slot) % max(Constants.TotalProbes, 1u);
}
