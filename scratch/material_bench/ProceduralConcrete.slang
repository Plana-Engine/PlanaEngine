// Concrete computed without any texture, to compare with the scan. One UV unit is one meter.

import SurfaceMaterial;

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

static const float PanelM = 1.35;

struct Sampled { float HeightM; float3 Color; float Roughness; float Ao; };

Sampled Evaluate(float2 P, float Footprint) {
    const float Broad = Fbm(P * 1.4 + 3.0, 5, Footprint * 1.4);
    const float2 Warp = float2(Fbm(P * 3.0, 3, Footprint * 3.0), Fbm(P * 3.0 + 40.0, 3, Footprint * 3.0));
    const float Cloud = Fbm(P * float2(5.0, 2.2) + Warp * 2.0, 6, Footprint * 5.0);
    const float Grain = Fbm(P * 220.0, 4, Footprint * 220.0);
    // Air bubbles left by the formwork: ragged, in swarms, many tiny ones and few of 5 mm.
    const float Swarm = smoothstep(0.42, 0.72, Fbm(P * float2(3.1, 2.3) + 70.0, 4, Footprint * 3.0));
    const float2 Ragged = float2(ValueNoise(P * 310.0), ValueNoise(P * 310.0 + 9.0)) - 0.5;
    float Pore = 0.0;
    [unroll]
    for (int Size = 0; Size < 3; ++Size) {
        const float Scale = 38.0 * pow(2.45, float(Size));
        const float2 Q = P * Scale + Ragged * 0.35;
        const int2 Cell = int2(floor(Q));
        const float2 R = Random(Cell + Size * 71);
        const float2 R2 = Random(Cell + int2(19, 7) + Size * 71);
        const float Radius = 0.05 + 0.2 * R2.y * R2.y * R2.y;
        const float D = length((frac(Q) - (0.3 + 0.4 * R)) * lerp(float2(1.0, 1.0), float2(0.6, 1.5), R2.x));
        const float Edge = max(Footprint * Scale, 0.05);
        const float Chance = (0.02 + 0.3 * Swarm) * lerp(0.35, 1.0, float(Size) * 0.5);
        Pore = max(Pore, step(R.y, Chance) * saturate(Radius / Edge) * (1.0 - smoothstep(Radius - Edge, Radius + Edge, D)));
    }
    // Skin of the cement torn off with the formwork.
    const float Torn = smoothstep(0.6, 0.66, Fbm(P * float2(7.0, 11.0) + Warp * 3.0 + 31.0, 6, Footprint * 11.0)) * Swarm;
    const float2 Panel = abs(frac(P / PanelM) - 0.5) * PanelM;
    const float SeamM = 0.5 * PanelM - max(Panel.x, Panel.y) + (Cloud - 0.5) * 0.004;
    const float Seam = lerp(0.35, 1.0, Warp.x) * (1.0 - smoothstep(0.002, 0.002 + max(Footprint, 0.0025), SeamM));
    const float2 Hole = frac(P / (0.5 * PanelM)) - 0.5;
    const float Tie = 1.0 - smoothstep(0.011, 0.011 + max(Footprint, 0.002), length(Hole) * 0.5 * PanelM);
    Sampled S;
    S.HeightM = 0.0011 * Cloud + 0.00035 * Grain - 0.0014 * Pore - 0.0007 * Torn * (0.5 + Grain) - 0.0022 * Seam - 0.006 * Tie;
    const float2 PanelChance = Random(int2(floor(P / PanelM + 0.5)));
    float Value = lerp(0.17, 0.39, smoothstep(0.25, 0.75, 0.6 * Cloud + 0.4 * Broad)) * lerp(0.93, 1.07, PanelChance.x);
    Value *= lerp(0.88, 1.1, Grain);
    S.Color = Value * lerp(float3(1.0, 0.95, 0.84), float3(1.0, 0.98, 0.92), Broad);
    S.Color *= (1.0 - 0.5 * Pore) * lerp(1.0, 0.72 + 0.4 * Grain, Torn) * (1.0 - 0.5 * Seam) * (1.0 - 0.75 * Tie);
    const float Rusty = smoothstep(0.56, 0.75, Fbm(P * float2(9.0, 1.1) + 8.0, 5, Footprint * 9.0));
    S.Color = lerp(S.Color, S.Color * float3(0.86, 0.68, 0.5), Rusty * 0.22);
    S.Roughness = lerp(0.68, 0.9, Cloud) + 0.08 * Grain;
    S.Ao = 1.0 - 0.6 * max(max(Pore, Seam), Tie);
    return S;
}

public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        const float2 P = Input.Uv0;
        const float Footprint = max(length(ddx(P)), length(ddy(P)));
        const Sampled S = Evaluate(P, Footprint);
        const float3 Dx = ddx(Input.WrappedWorldPosition);
        const float3 Dy = ddy(Input.WrappedWorldPosition);
        const float3 AcrossX = cross(Dy, Input.ShadingNormal);
        const float3 AcrossY = cross(Input.ShadingNormal, Dx);
        const float Area = dot(Dx, AcrossX);
        const float3 Slope = sign(Area) * (ddx(S.HeightM) * AcrossX + ddy(S.HeightM) * AcrossY);
        SurfaceEvaluationOutput Out;
        Out.BaseColor = float4(saturate(S.Color * Input.VertexColor.rgb), 1.0);
        Out.Emissive = Input.Emissive;
        Out.ShadingNormal = normalize(max(abs(Area), 1e-12) * Input.ShadingNormal - Slope);
        Out.Metallic = 0.0;
        Out.Roughness = S.Roughness;
        Out.Ao = S.Ao;
        return Out;
    }
};
