// Glazed wall and floor tiles computed without any texture. One UV unit is one meter.
//
// custom_params of the material: x wetness, y dirt in the joints and on the glaze, z chips and cracks, each 0-1;
// w tile edge in meters, 0 for 0.15. base_color is the glaze. shader_params of an entity's MaterialOverride: x, y and z
// are added to the material's.

import SurfaceMaterial;

static const float DefaultTileM = 0.15;
static const float JointM = 0.003;
static const float BevelM = 0.0025;
static const float JointDepthM = 0.0012;

uint2 HashCell(int2 Cell) { // M. Jarzynski, M. Olano, "Hash Functions for GPU Rendering" (2020), pcg2d
    uint2 V = uint2(Cell) * 1664525u + 1013904223u;
    V.x += V.y * 1664525u;
    V.y += V.x * 1664525u;
    V ^= V >> 16u;
    V.x += V.y * 1664525u;
    V.y += V.x * 1664525u;
    return V ^ (V >> 16u);
}

float2 Random(int2 Cell) {
    return float2(HashCell(Cell)) / 4294967295.0;
}

float ValueNoise(float2 P) {
    const int2 Cell = int2(floor(P));
    const float2 F = frac(P);
    const float2 S = F * F * (3.0 - 2.0 * F);
    return lerp(lerp(Random(Cell).x, Random(Cell + int2(1, 0)).x, S.x),
                lerp(Random(Cell + int2(0, 1)).x, Random(Cell + int2(1, 1)).x, S.x), S.y);
}

// Octaves finer than a pixel fade to their mean instead of sparkling.
float Fbm(float2 P, int Octaves, float Footprint) {
    float Sum = 0.0;
    float Total = 0.0;
    float Amplitude = 0.5;
    for (int Octave = 0; Octave < Octaves; ++Octave) {
        const float Seen = saturate(1.5 - 2.0 * Footprint);
        Sum += Amplitude * lerp(0.5, (Seen > 0.0) ? ValueNoise(P) : 0.5, Seen);
        Total += Amplitude;
        Amplitude *= 0.5;
        Footprint *= 2.03;
        // Turned by 37 degrees, so that the grids of the octaves do not line up.
        P = float2(1.6212 * P.x - 1.2217 * P.y, 1.2217 * P.x + 1.6212 * P.y) + 17.3;
    }
    return Sum / Total;
}

// The distance to the crack between the two nearest scattered points.
float CrackDistance(float2 P) {
    const int2 Cell = int2(floor(P));
    float Nearest = 8.0;
    float Second = 8.0;
    [unroll]
    for (int Y = -1; Y <= 1; ++Y) {
        [unroll]
        for (int X = -1; X <= 1; ++X) {
            const int2 Neighbour = Cell + int2(X, Y);
            const float D = distance(P, float2(Neighbour) + Random(Neighbour));
            Second = min(Second, max(D, Nearest));
            Nearest = min(Nearest, D);
        }
    }
    return Second - Nearest;
}

float3 BumpNormal(float3 N, float3 P, float HeightM) { // as in LayeredSurface.slang
    const float3 Dx = ddx(P);
    const float3 Dy = ddy(P);
    const float3 AcrossX = cross(Dy, N);
    const float3 AcrossY = cross(N, Dx);
    const float Area = dot(Dx, AcrossX);
    const float3 Slope = sign(Area) * (ddx(HeightM) * AcrossX + ddy(HeightM) * AcrossY);
    return normalize(max(abs(Area), 1e-12) * N - Slope);
}

public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        const float3 Amounts = saturate(Input.Material.CustomParams.xyz + Input.ShaderParams.xyz);
        const float TileM = (Input.Material.CustomParams.w > 0.0) ? Input.Material.CustomParams.w : DefaultTileM;
        const float2 PlaneM = Input.Uv0;
        const float FootprintM = max(length(ddx(PlaneM)), length(ddy(PlaneM)));
        const int2 Tile = int2(floor(PlaneM / TileM));
        const float2 InTileM = (PlaneM / TileM - float2(Tile)) * TileM;
        const float2 Chance = Random(Tile);
        const float2 MoreChance = Random(Tile + int2(57, 113));

        // Hand-pressed edges are not quite straight.
        const float Wobble = (Fbm(PlaneM * 60.0, 2, FootprintM * 60.0) - 0.5) * 0.0008;
        const float2 ToEdge = min(InTileM, TileM - InTileM);
        const float2 Rounded = max(0.006 - (ToEdge - 0.5 * JointM), 0.0);
        const float EdgeM = 0.006 - length(Rounded) + min(max(ToEdge.x, ToEdge.y) - 0.5 * JointM - 0.006, 0.0) + Wobble;
        const float Blur = max(FootprintM * 0.7, 0.0002);
        const float OnTile = smoothstep(-Blur, Blur, EdgeM);

        const float Broad = Fbm(PlaneM * 2.3, 4, FootprintM * 2.3);
        const float Fine = Fbm(PlaneM * 90.0, 3, FootprintM * 90.0);

        // Some tiles have come off the wall and left their mortar.
        const float Missing = step(MoreChance.y, 0.12 * Amounts.z) * OnTile;
        float Broken = 0.0;
        float Crack = 0.0;
        if (Amounts.z > 0.0) {
            const float NearEdge = saturate(1.0 - EdgeM / 0.012);
            const float ChipNoise = Fbm(PlaneM * 38.0 + Chance * 9.0, 3, FootprintM * 38.0);
            Broken = smoothstep(0.0, 0.03, 0.6 * ChipNoise + 0.6 * NearEdge - lerp(1.0, 0.82, Amounts.z)) * OnTile;
            if (MoreChance.x < Amounts.z * 0.4) {
                const float2 Bent = PlaneM + 0.012 * float2(Fbm(PlaneM * 25.0, 3, FootprintM * 25.0),
                                                            Fbm(PlaneM * 25.0 + 31.0, 3, FootprintM * 25.0));
                const float CrackM = CrackDistance(Bent * 9.0 + Chance * 40.0) / 9.0;
                Crack = (1.0 - smoothstep(0.0003, 0.0003 + max(FootprintM, 0.0006), CrackM)) * OnTile *
                        saturate(0.0008 / FootprintM);
            }
        }

        const float Bevel = saturate(EdgeM / BevelM);
        const float GlazeHeightM = JointDepthM * (1.0 - (1.0 - Bevel) * (1.0 - Bevel)) + 0.00005 * Fine +
                                   0.0009 * (Fbm(PlaneM * 9.0 + Chance * 20.0, 2, FootprintM * 9.0) - 0.5);
        const float Tilt = dot((InTileM / TileM - 0.5), (Chance - 0.5)) * TileM * 0.02;
        const float HeightM = lerp(0.0002 * Fine, GlazeHeightM + Tilt - 0.0008 * Broken - 0.0003 * Crack, OnTile);
        const float MortarM = -0.005 + 0.0016 * Fbm(PlaneM * float2(14.0, 60.0), 4, FootprintM * 60.0);
        const float SurfaceM = lerp(HeightM, MortarM, Missing);
        const float Relief = saturate(1.5 - FootprintM / 0.002);

        const float3 Glaze = Input.BaseColor.rgb * lerp(0.95, 1.03, Chance.x) *
                             lerp(float3(1.0, 1.0, 1.0), float3(1.03, 1.0, 0.94), MoreChance.y) *
                             lerp(0.96, 1.04, Broad);
        const float3 Clay = float3(0.42, 0.3, 0.21) * lerp(0.75, 1.2, Fine);
        const float3 Joint = float3(0.42, 0.4, 0.37) * lerp(0.7, 1.15, Fine);

        float3 Color = lerp(Joint, lerp(lerp(Glaze, Clay, Broken), Glaze * 0.12, Crack), OnTile);
        float Roughness = lerp(0.9, lerp(lerp(0.07, 0.16, Broad), 0.88, max(Broken, Crack)), OnTile);

        Color = lerp(Color, float3(0.27, 0.25, 0.22) * lerp(0.6, 1.25, Broad), Missing);
        Roughness = lerp(Roughness, 0.95, Missing);

        const float3 DirtColor = float3(0.085, 0.064, 0.042) * lerp(0.7, 1.3, Fine);
        const float Corner = saturate(1.0 - EdgeM / 0.03);
        float Grime = 0.0;
        if (Amounts.y > 0.0) {
            // Runs down the wall and stays longest beside the joints.
            const float Smear = Fbm(PlaneM * float2(11.0, 1.7) + 5.0, 5, FootprintM * 11.0);
            Grime = saturate(1.3 * (Amounts.y * 1.5 - 1.35 + 0.35 * Broad + 0.8 * Smear + 0.12 * Fine +
                                    0.45 * Corner * Corner));
        }
        const float InJoint = (1.0 - OnTile) * saturate(Amounts.y * 1.6 * (0.55 + Broad));
        Color = lerp(Color, DirtColor, max(0.7 * Grime, 0.85 * InJoint));
        Roughness = lerp(Roughness, 0.75, Grime);

        const float Dry = 1.0 - Amounts.x * (1.0 - OnTile);
        Color *= lerp(0.45, 1.0, Dry);
        const float Film = Amounts.x * smoothstep(0.35, 0.6, Broad + 0.35 * Amounts.x);
        Roughness = lerp(Roughness, 0.05, Film);

        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        Out.BaseColor = float4(saturate(Color), 1.0);
        Out.ShadingNormal = BumpNormal(Input.ShadingNormal, Input.WrappedWorldPosition,
                                       SurfaceM * Relief * lerp(1.0, 0.45, Film));
        Out.Metallic = 0.0;
        Out.Roughness = Roughness;
        Out.Ao = lerp(0.7, 1.0, OnTile) * lerp(1.0, 0.75, Missing);
        return Out;
    }
};
