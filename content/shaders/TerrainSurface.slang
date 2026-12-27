// Up to four ground materials mixed over a terrain. The engine makes its material: custom_texture holds how much of
// each layer lies where, custom_params the size of one repeat of each layer in meters.
//
// The layers lie in world space, from above on flat ground and from the side on slopes. The alpha of a layer's base
// color is its height, 0 low to 1 high: where two layers meet, the higher parts of one stick out of the other.

import GpuTypes;
import SurfaceMaterial;

// The engine's texture table; a surface shader cannot see the declaration in PbrLit.slang.
[[vk::binding(0, 0)]] Sampler2D SurfaceTextures[];

static const uint LayerCount = 4u;
static const float LeastWeight = 1.0 / 255.0;
// How far below the highest layer another one still shows, in the units of the height.
static const float BlendDepth = 0.35;
// Between these steepnesses (the normal's y) the ground changes from seen from above to seen from the side.
static const float FlatNormalY = 0.82;
static const float SteepNormalY = 0.68;

// Where a pixel lies in a texture, and how fast that changes across the screen.
struct Projection {
    float2 PositionM;
    float2 Dx;
    float2 Dy;
    float3 AxisU;
    float3 AxisV; // up in the picture
};

struct Ground {
    float3 Color;
    float3 N;
    float Height;
    float Metallic;
    float Roughness;
    float Ao;
    float3 DielectricF0;

    static Ground Nothing() {
        return {float3(0.0), float3(0.0), 0.0, 0.0, 0.0, 0.0, float3(0.0)};
    }

    [mutating] void Add(Ground Other, float Weight) {
        Color += Other.Color * Weight;
        N += Other.N * Weight;
        Height += Other.Height * Weight;
        Metallic += Other.Metallic * Weight;
        Roughness += Other.Roughness * Weight;
        Ao += Other.Ao * Weight;
        DielectricF0 += Other.DielectricF0 * Weight;
    }
};

uint HashCell(uint2 Cell) { // M. Jarzynski, M. Olano, "Hash Functions for GPU Rendering" (2020), pcg2d
    uint2 V = Cell * 1664525u + 1013904223u;
    V.x += V.y * 1664525u;
    V.y += V.x * 1664525u;
    V ^= V >> 16u;
    V.x += V.y * 1664525u;
    return V.x ^ (V.x >> 16u);
}

// Smooth noise from 0 to 1. CellM divides the 1024 m after which the wrapped position repeats.
float ValueNoise(float2 PositionM, float CellM) {
    const uint Cells = uint(1024.0 / CellM);
    const float2 P = PositionM / CellM;
    const uint2 Cell = uint2(int2(floor(P)) + int(Cells) * 4);
    const float2 F = frac(P);
    const float2 S = F * F * (3.0 - 2.0 * F);
    float4 Corners;
    [unroll]
    for (uint Corner = 0u; Corner < 4u; ++Corner) {
        Corners[Corner] = float(HashCell((Cell + uint2(Corner & 1u, Corner >> 1u)) % Cells) >> 8u) / 16777215.0;
    }
    return lerp(lerp(Corners.x, Corners.y, S.x), lerp(Corners.z, Corners.w, S.x), S.y);
}

float4 SampleTexture(uint Texture, Projection P, float TileM) {
    return SurfaceTextures[NonUniformResourceIndex(Texture)].SampleGrad(P.PositionM / TileM, P.Dx / TileM,
                                                                         P.Dy / TileM);
}

Ground SampleGround(GpuMaterialData Layer, Projection P, float TileM, float3 GeomN) {
    const float4 Color = SampleTexture(Layer.AlbedoBindlessIndex, P, TileM);
    const float3 Orm = SampleTexture(Layer.OrmBindlessIndex, P, TileM).rgb;
    const float2 Tilt = (SampleTexture(Layer.NormalBindlessIndex, P, TileM).xy * 2.0 - 1.0) *
                        Layer.EmissiveNitsAndNormalScale.w;
    const float3 Along = P.AxisU * Tilt.x + P.AxisV * Tilt.y;
    Ground Found;
    Found.Color = Color.rgb * Layer.BaseColorFactor.rgb;
    Found.Height = Color.a;
    Found.N = normalize(GeomN * sqrt(saturate(1.0 - dot(Tilt, Tilt))) + Along - GeomN * dot(Along, GeomN));
    Found.Metallic = saturate(Orm.b * Layer.PbrFactors.x);
    Found.Roughness = Orm.g * Layer.PbrFactors.y;
    Found.Ao = lerp(1.0, Orm.r, saturate(Layer.PbrFactors.z));
    Found.DielectricF0 = Layer.DielectricSpecular.rgb;
    return Found;
}

// The same picture turned and a little smaller, so that its repeats do not line up with the first ones. The numbers
// keep it whole where the wrapped position repeats.
Projection Turned(Projection P) {
    const float2x2 Turn = float2x2(0.75, -1.0, 1.0, 0.75);
    Projection Out;
    Out.PositionM = mul(Turn, P.PositionM) + 0.37;
    Out.Dx = mul(Turn, P.Dx);
    Out.Dy = mul(Turn, P.Dy);
    Out.AxisU = 0.6 * P.AxisU + 0.8 * P.AxisV;
    Out.AxisV = 0.6 * P.AxisV - 0.8 * P.AxisU;
    return Out;
}

Ground SampleWithoutRepeats(GpuMaterialData Layer, Projection P, float TileM, float3 GeomN, float TurnedShare) {
    Ground Sum = Ground::Nothing();
    if (TurnedShare < 1.0) {
        Sum.Add(SampleGround(Layer, P, TileM, GeomN), 1.0 - TurnedShare);
    }
    if (TurnedShare > 0.0) {
        Sum.Add(SampleGround(Layer, Turned(P), TileM, GeomN), TurnedShare);
    }
    return Sum;
}

Projection Project(float3 P, float3 Dx, float3 Dy, float3 AxisU, float3 AxisV) {
    // A texture's v runs down.
    Projection Out;
    Out.PositionM = float2(dot(P, AxisU), -dot(P, AxisV));
    Out.Dx = float2(dot(Dx, AxisU), -dot(Dx, AxisV));
    Out.Dy = float2(dot(Dy, AxisU), -dot(Dy, AxisV));
    Out.AxisU = AxisU;
    Out.AxisV = AxisV;
    return Out;
}

public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        const float3 P = Input.WrappedWorldPosition;
        // The camera-relative position keeps its digits where the wrapped one jumps.
        const float3 Dx = ddx(Input.CameraRelativePosition);
        const float3 Dy = ddy(Input.CameraRelativePosition);
        const float3 N = Input.GeomNormal;
        const float4 Weights =
            SurfaceTextures[NonUniformResourceIndex(Input.Material.CustomBindlessIndex)].Sample(Input.Uv0);

        const float3 Up = float3(0.0, 1.0, 0.0);
        const Projection FromAbove = Project(P, Dx, Dy, float3(1.0, 0.0, 0.0), float3(0.0, 0.0, -1.0));
        const Projection FromSide =
            Project(P, Dx, Dy, abs(N.x) > abs(N.z) ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0), Up);
        const float SideShare = 1.0 - smoothstep(SteepNormalY, FlatNormalY, N.y);

        const float Broad = ValueNoise(P.xz, 32.0);
        const float Patches = 0.65 * ValueNoise(P.xz, 8.0) + 0.35 * ValueNoise(P.xz + 3.7, 2.0);
        const float TurnedShare = smoothstep(0.44, 0.56, Patches);

        Ground Layers[LayerCount];
        float4 Heights = float4(-1.0, -1.0, -1.0, -1.0);
        for (uint Index = 0u; Index < LayerCount; ++Index) {
            Layers[Index] = Ground::Nothing();
            if (Weights[Index] <= LeastWeight || Input.Material.LayerMaterials[Index] == InvalidBindlessIndex) {
                continue;
            }
            const GpuMaterialData Layer = LoadLayerMaterial(Input, Index);
            const float TileM = Input.Material.CustomParams[Index];
            if (SideShare < 1.0) {
                Layers[Index].Add(SampleWithoutRepeats(Layer, FromAbove, TileM, N, TurnedShare), 1.0 - SideShare);
            }
            if (SideShare > 0.0) {
                Layers[Index].Add(SampleWithoutRepeats(Layer, FromSide, TileM, N, TurnedShare), SideShare);
            }
            Heights[Index] = Weights[Index] * (1.0 + Layers[Index].Height);
        }
        const float Highest = max(max(Heights.x, Heights.y), max(Heights.z, Heights.w));
        const float4 Shares = max(Heights - Highest + BlendDepth, 0.0) * step(0.0, Heights);
        Ground Mixed = Ground::Nothing();
        for (uint Index = 0u; Index < LayerCount; ++Index) {
            if (Shares[Index] > 0.0) {
                Mixed.Add(Layers[Index], Shares[Index] / dot(Shares, float4(1.0, 1.0, 1.0, 1.0)));
            }
        }

        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        if (Highest < 0.0) {
            return Out;
        }
        Out.BaseColor = float4(saturate(Mixed.Color * lerp(0.85, 1.15, 0.6 * Broad + 0.4 * Patches)), 1.0);
        Out.ShadingNormal = normalize(Mixed.N);
        Out.Metallic = Mixed.Metallic;
        Out.Roughness = Mixed.Roughness;
        Out.Ao = Mixed.Ao;
        Out.DielectricF0 = Mixed.DielectricF0;
        return Out;
    }
};
