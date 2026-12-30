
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

GpuGiGrid LoadGiGrid(GpuSceneGlobals Globals, uint GridIndex) {
    return Scene.GiGrids[GridIndex];
}

bool FindGiProbe(GpuSceneGlobals Globals, uint Probe, out GpuGiGrid OutGrid, out uint3 OutPlace) {
    OutPlace = uint3(0u, 0u, 0u);
    for (uint GridIndex = 0u; GridIndex < Globals.GiGridCount; ++GridIndex) {
        OutGrid = LoadGiGrid(Globals, GridIndex);
        uint3 Counts = OutGrid.CountsAndFirst.xyz;
        uint First = OutGrid.CountsAndFirst.w;
        if (Probe >= First && Probe < First + Counts.x * Counts.y * Counts.z) {
            uint Local = Probe - First;
            const uint3 Slot = uint3(Local % Counts.x, (Local / Counts.x) % Counts.y, Local / (Counts.x * Counts.y));
            OutPlace = (Slot + Counts - OutGrid.WrapAndAtlasRows.xyz) % Counts;
            return true;
        }
    }
    OutGrid = LoadGiGrid(Globals, 0u);
    return false;
}

uint GiProbeIndex(GpuGiGrid Grid, uint3 Place) {
    uint3 Counts = Grid.CountsAndFirst.xyz;
    const uint3 Slot = (Place + Grid.WrapAndAtlasRows.xyz) % Counts;
    return Grid.CountsAndFirst.w + Slot.x + Counts.x * (Slot.y + Counts.y * Slot.z);
}

float4 LoadGiProbeState(GpuSceneGlobals Globals, uint Probe) {
    return Lighting.GiProbeState[Probe];
}

// Nothing for a probe that just came in.
float4 GiProbeStateBefore(GpuSceneGlobals Globals, GpuGiProbeUpdate Update) {
    return Update.HistoryWeight < 0.0 ? float4(0.0, 0.0, 0.0, 0.0) : LoadGiProbeState(Globals, Update.Probe);
}

float3 GiProbePosition(GpuGiGrid Grid, uint3 Place, float4 State) {
    return Grid.OriginAndSpacing.xyz + float3(Place) * Grid.OriginAndSpacing.w + State.xyz;
}

float2 GiAtlasUv(GpuGiGrid Grid, uint Probe, float2 OctahedralUv, uint TexelCount) {
    const float TileSize = float(TexelCount + 2u);
    const float2 Tile = float2(float(Probe % GiAtlasProbesPerRow), float(Probe / GiAtlasProbesPerRow));
    const float2 InTile = (1.0 + OctahedralUv * float(TexelCount)) / TileSize;
    return (Tile + InTile) * float2(1.0 / float(GiAtlasProbesPerRow), 1.0 / float(Grid.WrapAndAtlasRows.w));
}

float2 GiOctahedralUv(float3 Direction) {
    return GiOctEncode(Direction) * 0.5 + 0.5;
}

float3 SampleGiProbeIrradiance(GpuSceneGlobals Globals, GpuGiGrid Grid, uint Probe, float2 OctahedralUv) {
    const float2 Uv = GiAtlasUv(Grid, Probe, OctahedralUv, GiIrradianceTexels);
    return Lighting.GiIrradianceAtlas.SampleLevel(Lighting.LinearClamp, Uv, 0.0).rgb;
}

float2 SampleGiProbeDistance(GpuSceneGlobals Globals, GpuGiGrid Grid, uint Probe, float3 Direction) {
    const float2 Uv = GiAtlasUv(Grid, Probe, GiOctahedralUv(Direction), GiDistanceTexels);
    return Lighting.GiDistanceAtlas.SampleLevel(Lighting.LinearClamp, Uv, 0.0).rg;
}

// The eye, or the start of a ray, that sees a surface.
struct GiViewer {
    float3 V; // toward it
    float Distance;
    float3 Normal; // of the surface that a ray starts on; 0 in the air
};

// Reads the probes a little in front of the surface, toward the viewer. Further back than a short ray is long comes
// the wall that it started on, so the rest of the way leads off that wall.
float3 GiLookupPoint(GpuGiGrid Grid, float SurfaceBias, float3 P, float3 N, GiViewer Viewer) {
    const float Bias = SurfaceBias * Grid.OriginAndSpacing.w;
    const float Back = min(0.8 * Bias, Viewer.Distance);
    return P + N * (0.3 * Bias) + Viewer.V * Back + Viewer.Normal * (0.8 * Bias - Back);
}

// How much of the light at a point a grid tells: 0 outside it, and 1 inside but for the edge that it fades over.
float GiGridShare(GpuGiGrid Grid, float3 LookupP) {
    const float3 Local = (LookupP - Grid.OriginAndSpacing.xyz) / Grid.OriginAndSpacing.w + 0.5;
    const float3 ToEdge = min(Local, float3(Grid.CountsAndFirst.xyz) - Local);
    return smoothstep(0.0, GiFadeCells, min(ToEdge.x, min(ToEdge.y, ToEdge.z)));
}

// How surely nothing stands between a probe and a point (Chebyshev's inequality on the distances the probe has seen).
float GiProbeSeesPoint(GpuSceneGlobals Globals, GpuGiGrid Grid, uint Probe, float3 ProbePosition, float3 P) {
    const float3 FromProbe = P - ProbePosition;
    const float Distance = length(FromProbe);
    if (Distance < 1e-4) {
        return 1.0;
    }
    const float2 Moments = SampleGiProbeDistance(Globals, Grid, Probe, FromProbe / Distance);
    if (Distance <= Moments.x) {
        return 1.0;
    }
    const float Variance = abs(Moments.y - Moments.x * Moments.x);
    const float Excess = Distance - Moments.x;
    const float Chebyshev = Variance / (Variance + Excess * Excess);
    return max(Chebyshev * Chebyshev * Chebyshev, 1e-4);
}

// Small weights shrink further, so that a hidden probe counts only where no other is left: the sky behind a wall is
// hundreds of times brighter than the room.
float GiShrinkSmallWeight(float Weight) {
    return Weight * Weight * Weight;
}

// The eight probes around a point.
struct GiCell {
    uint3 Base;
    float3 Alpha;
};

GiCell FindGiCell(GpuGiGrid Grid, float3 P) {
    const int3 Counts = int3(Grid.CountsAndFirst.xyz);
    const float3 GridPosition =
        clamp((P - Grid.OriginAndSpacing.xyz) / Grid.OriginAndSpacing.w, float3(0.0, 0.0, 0.0), float3(Counts - 1));
    const int3 Base = min(int3(floor(GridPosition)), Counts - 2);
    GiCell Cell;
    Cell.Base = uint3(Base);
    Cell.Alpha = GridPosition - float3(Base);
    return Cell;
}

// What the probes know about a surface: the light that falls on it, and how bright it is around the direction that the
// surface reflects. Both are 0 outside every grid and where no probe knows anything yet.
struct GiLight {
    float3 Irradiance;
    float ReflectedLuminance;
    float OutsideShare; // of the light outside all grids, which the caller knows

    bool IsInGrid() {
        return OutsideShare < 1.0;
    }

    [mutating]
    void Add(GiLight Other, float Share) {
        Irradiance += Other.Irradiance * Share;
        ReflectedLuminance += Other.ReflectedLuminance * Share;
    }
};

bool SampleGiGridLight(GpuSceneGlobals Globals, GpuGiGrid Grid, float3 P, float3 BiasedP, float3 N,
                       float3 Reflected, inout GiLight Light) {
    const GiCell Cell = FindGiCell(Grid, BiasedP);
    float3 Sum = float3(0.0, 0.0, 0.0);
    float3 ReflectedSum = float3(0.0, 0.0, 0.0);
    float WeightSum = 0.0;
    const float2 IrradianceUv = GiOctahedralUv(N);
    const float2 ReflectedUv = GiOctahedralUv(Reflected);
    for (uint Corner = 0u; Corner < 8u; ++Corner) {
        const uint3 Offset = uint3(Corner & 1u, (Corner >> 1u) & 1u, (Corner >> 2u) & 1u);
        const uint3 Place = Cell.Base + Offset;
        uint Probe = GiProbeIndex(Grid, Place);
        float4 State = LoadGiProbeState(Globals, Probe);
        if (State.w < 0.5) {
            continue;
        }
        float3 ProbePosition = GiProbePosition(Grid, Place, State);
        float3 Trilinear = lerp(1.0 - Cell.Alpha, Cell.Alpha, float3(Offset));
        float Weight = Trilinear.x * Trilinear.y * Trilinear.z;

        // A probe that just came in can stand right on a wall, and its rays then end where it stands.
        const float3 ToProbe = ProbePosition - P;
        const float Facing = 0.5 + 0.5 * dot(ToProbe, N) / max(length(ToProbe), 1e-4);
        const float Visibility = Facing * Facing + 0.05;
        Weight *= GiShrinkSmallWeight(Visibility * GiProbeSeesPoint(Globals, Grid, Probe, ProbePosition, BiasedP));
        Sum += SampleGiProbeIrradiance(Globals, Grid, Probe, IrradianceUv) * Weight;
        ReflectedSum += SampleGiProbeIrradiance(Globals, Grid, Probe, ReflectedUv) * Weight;
        WeightSum += Weight;
    }
    if (WeightSum <= 0.0) {
        return false;
    }
    Light.Irradiance = Sum / WeightSum;
    Light.ReflectedLuminance = Luminance(ReflectedSum / WeightSum);
    return true;
}

// Inside the grids only the probes tell the light. Where they know nothing yet it is dark: the sky is hundreds of times
// brighter than a room, and light that enters the probes once takes many seconds to fade.
GiLight SampleGiLight(GpuSceneGlobals Globals, float3 P, float3 N, float3 Reflected, GiViewer Viewer) {
    GiLight Light = GiLight(float3(0.0, 0.0, 0.0), 0.0, 1.0);
    bool IsUnknown = false;
    for (uint GridIndex = 0u; GridIndex < Globals.GiGridCount; ++GridIndex) {
        const GpuGiGrid Grid = LoadGiGrid(Globals, GridIndex);
        const float3 LookupP = GiLookupPoint(Grid, Globals.GiSurfaceBiasFraction, P, N, Viewer);
        const float Share = GiGridShare(Grid, LookupP);
        if (Share <= 0.0) {
            continue;
        }
        GiLight Known = GiLight(float3(0.0, 0.0, 0.0), 0.0, 0.0);
        if (!SampleGiGridLight(Globals, Grid, P, LookupP, N, Reflected, Known)) {
            IsUnknown = true;
            continue;
        }
        Light.Add(Known, Light.OutsideShare * Share);
        Light.OutsideShare *= 1.0 - Share;
        if (Light.OutsideShare <= 0.0) {
            return Light;
        }
    }
    if (IsUnknown) {
        const float KnownShare = 1.0 - Light.OutsideShare;
        if (KnownShare > 0.0) {
            Light.Irradiance /= KnownShare;
            Light.ReflectedLuminance /= KnownShare;
        }
        Light.OutsideShare = 0.0;
    }
    return Light;
}

float3 BlendGiIrradiance(GpuSceneGlobals Globals, float3 P, float3 N, GiViewer Viewer, float3 IrradianceOutside) {
    const GiLight Light = SampleGiLight(Globals, P, N, N, Viewer);
    return Light.Irradiance + IrradianceOutside * Light.OutsideShare;
}

// The light that reaches a point in the air from all around, on average. The alpha is how surely the probes see the
// point; the color is already multiplied by it.
float4 SampleGiGridInAir(GpuSceneGlobals Globals, GpuGiGrid Grid, float3 P) {
    const GiCell Cell = FindGiCell(Grid, P);
    const float2 FromAbove = GiOctahedralUv(float3(0.0, 1.0, 0.0));
    const float2 FromBelow = GiOctahedralUv(float3(0.0, -1.0, 0.0));
    float4 Sum = float4(0.0, 0.0, 0.0, 0.0);
    for (uint Corner = 0u; Corner < 8u; ++Corner) {
        const uint3 Offset = uint3(Corner & 1u, (Corner >> 1u) & 1u, (Corner >> 2u) & 1u);
        const uint3 Place = Cell.Base + Offset;
        const uint Probe = GiProbeIndex(Grid, Place);
        const float4 State = LoadGiProbeState(Globals, Probe);
        const float3 Trilinear = lerp(1.0 - Cell.Alpha, Cell.Alpha, float3(Offset));
        const float Share = Trilinear.x * Trilinear.y * Trilinear.z;
        if (State.w < 0.5 || Share <= 0.0) {
            continue;
        }
        const float Weight = Share * GiShrinkSmallWeight(GiProbeSeesPoint(
                                         Globals, Grid, Probe, GiProbePosition(Grid, Place, State), P));
        const float3 Light = 0.5 * (SampleGiProbeIrradiance(Globals, Grid, Probe, FromAbove) +
                                    SampleGiProbeIrradiance(Globals, Grid, Probe, FromBelow));
        Sum += float4(Light, 1.0) * Weight;
    }
    return Sum;
}

// What the probes know about the light that reaches a point in the air from all around.
struct GiLightInAir {
    float3 Light;
    float OutsideShare; // of the light outside all grids, which the caller knows
};

GiLightInAir SampleGiLightInAir(GpuSceneGlobals Globals, float3 P) {
    GiLightInAir Air;
    Air.Light = float3(0.0, 0.0, 0.0);
    Air.OutsideShare = 1.0;
    bool IsUnknown = false;
    for (uint GridIndex = 0u; GridIndex < Globals.GiGridCount && Air.OutsideShare > 0.0; ++GridIndex) {
        const GpuGiGrid Grid = LoadGiGrid(Globals, GridIndex);
        const float Share = GiGridShare(Grid, P);
        if (Share <= 0.0) {
            continue;
        }
        const float4 Seen = SampleGiGridInAir(Globals, Grid, P);
        if (Seen.a <= 0.0) {
            IsUnknown = true;
            continue;
        }
        Air.Light += Seen.rgb / Seen.a * (Air.OutsideShare * Share);
        Air.OutsideShare *= 1.0 - Share;
    }
    if (IsUnknown) {
        Air.Light /= max(1.0 - Air.OutsideShare, 1e-4);
        Air.OutsideShare = 0.0;
    }
    return Air;
}

static const float GiMissDistance = 1.0e4;
