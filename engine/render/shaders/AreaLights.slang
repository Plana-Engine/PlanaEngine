// Rectangular lights, after "Real-Time Polygonal-Light Shading with Linearly Transformed Cosines" (Heitz, Dupuy, Hill,
// Neubelt, SIGGRAPH 2016). scripts/content/fit_area_light_table.py makes the table.
static const float AreaLightTableSize = 64.0;

// The highlight is a lobe that scales with F0 plus a lobe that scales with F90, each a cosine lobe turned by a matrix.
struct SpecularLobes {
    float3x3 F0ToCosine;
    float3x3 F90ToCosine;
    float2 Energy;
};

struct RectCorners {
    float3 Points[4];
};

RectCorners CornersFrom(GpuLocalLight Light, float3 P) {
    float3 Center = Light.PositionAndRange.xyz - P;
    float3 Right = Light.CookieRightAndTexture.xyz * Light.RectSizeAndSource.x;
    float3 Up = cross(Light.CookieRightAndTexture.xyz, Light.DirectionAndCosOuter.xyz) * Light.RectSizeAndSource.y;
    RectCorners Corners;
    Corners.Points = { Center - Right - Up, Center + Right - Up, Center + Right + Up, Center - Right + Up };
    return Corners;
}

// The angle between two directions times the axis it turns around. The angle over its sine is a rational fit by Stephen
// Hill ("Real-Time Area Lighting: a Journey from Research to Production", SIGGRAPH 2016 course).
float3 EdgeArc(float3 From, float3 To) {
    float Cosine = dot(From, To);
    float X = abs(Cosine);
    float Fit = (0.8543985 + (0.4965155 + 0.0145206 * X) * X) / (3.4175940 + (4.1616724 + X) * X);
    float AngleOverSine = Cosine > 0.0 ? Fit : 0.5 * rsqrt(max(1.0 - Cosine * Cosine, 1e-7)) - Fit;
    return cross(From, To) * (AngleOverSine * 2.0 * Pi);
}

// The share of a cosine lobe around +Z that a rectangle covers.
float CoveredCosine(RectCorners Corners, float3x3 WorldToCosine) {
    float3 Points[4];
    [unroll]
    for (uint Index = 0u; Index < 4u; ++Index) {
        Points[Index] = normalize(mul(WorldToCosine, Corners.Points[Index]));
    }
    float4 Heights = float4(Points[0].z, Points[1].z, Points[2].z, Points[3].z);
    if (all(Heights <= 0.0)) {
        return 0.0;
    }
    float Sum = 0.0;
    if (all(Heights > 0.0)) {
        Sum = EdgeArc(Points[0], Points[1]).z + EdgeArc(Points[1], Points[2]).z + EdgeArc(Points[2], Points[3]).z +
              EdgeArc(Points[3], Points[0]).z;
        return abs(Sum) * (0.5 / Pi);
    }
    // Cuts off what is below the horizon; the arc along the horizon that closes the cut lies at no height and adds its
    // whole angle.
    float3 Leaving = float3(0.0, 0.0, 0.0);
    float3 Entering = float3(0.0, 0.0, 0.0);
    [unroll]
    for (uint Edge = 0u; Edge < 4u; ++Edge) {
        float3 From = Points[Edge];
        float3 To = Points[(Edge + 1u) & 3u];
        if (From.z <= 0.0 && To.z <= 0.0) {
            continue;
        }
        if (From.z <= 0.0) {
            From = normalize(lerp(From, To, From.z / (From.z - To.z)));
            Entering = From;
        } else if (To.z <= 0.0) {
            To = normalize(lerp(From, To, From.z / (From.z - To.z)));
            Leaving = To;
        }
        Sum += EdgeArc(From, To).z;
    }
    Sum += EdgeArc(Leaving, Entering).z;
    return abs(Sum) * (0.5 / Pi);
}

bool IsRectLit(GpuLocalLight Light, float3 P) {
    return Light.RectSizeAndSource.z > 1.5 || dot(P - Light.PositionAndRange.xyz, Light.DirectionAndCosOuter.xyz) > 0.0;
}

// Whether any part of the rectangle is on the side a surface faces.
bool IsRectAboveHorizon(GpuLocalLight Light, float3 P, float3 N) {
    float3 Up = cross(Light.CookieRightAndTexture.xyz, Light.DirectionAndCosOuter.xyz);
    float2 Reach = abs(float2(dot(Light.CookieRightAndTexture.xyz, N), dot(Up, N)));
    return dot(Light.PositionAndRange.xyz - P, N) + dot(Reach, Light.RectSizeAndSource.xy) > 0.0;
}

// Direction and size of the light a rectangle of unit luminance sends to a point in the air.
float3 RectVectorIrradiance(GpuLocalLight Light, float3 P) {
    if (!IsRectLit(Light, P)) {
        return float3(0.0, 0.0, 0.0);
    }
    const RectCorners Corners = CornersFrom(Light, P);
    float3 A = normalize(Corners.Points[0]);
    float3 B = normalize(Corners.Points[1]);
    float3 C = normalize(Corners.Points[2]);
    float3 D = normalize(Corners.Points[3]);
    float3 Sum = (EdgeArc(A, B) + EdgeArc(B, C) + EdgeArc(C, D) + EdgeArc(D, A)) * 0.5;
    return dot(Sum, A + B + C + D) < 0.0 ? -Sum : Sum;
}

float3x3 MakeViewFrame(float3 N, float3 V) {
    float3 Across = V - N * dot(N, V);
    float LengthSquared = dot(Across, Across);
    if (LengthSquared < 1e-6) {
        Across = abs(N.y) < 0.9 ? cross(N, float3(0.0, 1.0, 0.0)) : cross(N, float3(1.0, 0.0, 0.0));
        LengthSquared = dot(Across, Across);
    }
    Across *= rsqrt(LengthSquared);
    return float3x3(Across, cross(N, Across), N);
}

float4 SampleAreaLightTable(uint TableBindless, float2 Texel, float Table) {
    float2 Uv = float2((Texel.x / AreaLightTableSize + Table) / 3.0, Texel.y / AreaLightTableSize);
    return BindlessTextures[NonUniformResourceIndex(TableBindless)].SampleLevel(Uv, 0.0);
}

SpecularLobes LoadSpecularLobes(uint TableBindless, float NdotV, float Roughness) {
    float2 Texel = float2(Roughness, sqrt(1.0 - saturate(NdotV))) * (AreaLightTableSize - 1.0) + 0.5;
    float4 F0 = SampleAreaLightTable(TableBindless, Texel, 0.0);
    float4 F90 = SampleAreaLightTable(TableBindless, Texel, 1.0);
    SpecularLobes Lobes;
    Lobes.F0ToCosine = float3x3(F0.x, 0.0, F0.y, 0.0, 1.0, 0.0, F0.z, 0.0, F0.w);
    Lobes.F90ToCosine = float3x3(F90.x, 0.0, F90.y, 0.0, 1.0, 0.0, F90.z, 0.0, F90.w);
    Lobes.Energy = SampleAreaLightTable(TableBindless, Texel, 2.0).rg;
    return Lobes;
}

float3 CoveredSpecular(uint TableBindless, RectCorners Corners, float3x3 Frame, float NdotV, float Roughness, float3 F0,
                       float F90) {
    SpecularLobes Lobes = LoadSpecularLobes(TableBindless, NdotV, Roughness);
    return F0 * (Lobes.Energy.x * CoveredCosine(Corners, mul(Lobes.F0ToCosine, Frame))) +
           F90 * (Lobes.Energy.y * CoveredCosine(Corners, mul(Lobes.F90ToCosine, Frame)));
}

struct RectReflection {
    float3 Diffuse;
    float3 Specular;
};

// The middle of the part of a rectangle above the surface, with the corners below it lifted onto its plane.
float3 DirectionToRectAbove(RectCorners Corners, float3 GeomN) {
    float3 Sum = float3(0.0, 0.0, 0.0);
    [unroll]
    for (uint Corner = 0u; Corner < 4u; ++Corner) {
        const float3 ToCorner = Corners.Points[Corner];
        Sum += ToCorner + GeomN * max(-dot(ToCorner, GeomN), 0.0);
    }
    return Sum * rsqrt(max(dot(Sum, Sum), 1e-8));
}

RectReflection EvaluateRectLightPbr(uint TableBindless, GpuLocalLight Light, float3 P, PbrSurface Surface) {
    RectReflection Result;
    Result.Diffuse = 0.0;
    Result.Specular = 0.0;
    const RectCorners Corners = CornersFrom(Light, P);
    float3 L = normalize(Light.PositionAndRange.xyz - P);
    float3x3 Frame = MakeViewFrame(Surface.N, Surface.V);
    const float Covered = CoveredCosine(Corners, Frame);
    if (Covered <= 0.0) {
        return Result;
    }
    const float BumpShadowing =
        EvaluateBumpShadowing(Surface, DirectionToRectAbove(Corners, Surface.GeomN));
    float3 F = FresnelSchlick(saturate(dot(Surface.V, normalize(Surface.V + L))), Surface.F0, Surface.F90);
    Result.Diffuse = (1.0 - F) * Surface.DiffuseAlbedo * (Covered * BumpShadowing);
    Result.Specular = CoveredSpecular(TableBindless, Corners, Frame, Surface.NdotV, Surface.Roughness, Surface.F0,
                                      Surface.F90) *
                      (Surface.EnergyCompensation * (Surface.HighlightShare * BumpShadowing));
    if (Surface.ClearcoatFactor > 0.0) {
        float3 Coat = CoveredSpecular(TableBindless, Corners, MakeViewFrame(Surface.GeomN, Surface.V),
                                      Surface.ClearcoatNdotV, Surface.ClearcoatRoughness, float3(0.04, 0.04, 0.04),
                                      1.0);
        const float Through = 1.0 - ClearcoatFresnel(Surface.ClearcoatNdotV, Surface.ClearcoatFactor);
        Result.Diffuse *= Through;
        Result.Specular =
            Result.Specular * Through + Coat * (Surface.ClearcoatFactor * Surface.ClearcoatHighlightShare);
    }
    return Result;
}
