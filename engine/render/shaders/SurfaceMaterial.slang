module SurfaceMaterial;

import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];

// The waves that bodies make on water around the camera, in camera-relative meters.
public struct WaterRipples {
    public uint HeightBindless;
    public float2 Corner;

    public float Height(float2 PositionXz) {
        const float2 Uv = (PositionXz - Corner) / (WaterRippleCells * WaterRippleCellM);
        if (HeightBindless == 0xFFFFFFFFu || any(Uv < 0.0) || any(Uv > 1.0)) {
            return 0.0;
        }
        return BindlessTextures[NonUniformResourceIndex(HeightBindless)].SampleLevel(Uv, 0.0).r;
    }

    // How much the surface climbs along x and z.
    public float2 Slope(float2 PositionXz) {
        const float2 Step = float2(WaterRippleCellM, 0.0);
        return float2(
            Height(PositionXz + Step.xy) - Height(PositionXz - Step.xy),
            Height(PositionXz + Step.yx) - Height(PositionXz - Step.yx)
        ) / (2.0 * WaterRippleCellM);
    }
};

public struct SeaSurfacePoint {
    public float2 Slope; // how much the surface climbs along x and z of the world
    // Mean square of the slopes too small to see at this distance.
    public float HiddenSlope;
    public float Foam;
};

// The waves of the sea in the scene.
public struct SeaWaves {
    public uint3 PatchBindless;
    public float3 PatchSizesM;
    public float LevelY; // of the still water, camera-relative
    public float2 AxisX;

    float4 PatchWaves(uint Patch, float2 RestM) {
        return BindlessTextures[NonUniformResourceIndex(PatchBindless[Patch])].Sample(RestM / PatchSizesM[Patch]);
    }

    // RestM: Uv0 of the sea surface.
    public SeaSurfacePoint At(float2 RestM, float TimeSec) {
        SeaSurfacePoint Out;
        Out.Slope = float2(0.0, 0.0);
        Out.HiddenSlope = 0.0;
        Out.Foam = 0.0;
        if (any(PatchBindless == 0xFFFFFFFFu)) {
            return Out;
        }
        // Ripples too short to be worked out: the finest patch again, smaller, and pushed on because its waves would
        // run too slowly at that size.
        const float2 Ripples = PatchWaves(SeaPatchCount - 1u, RestM * 5.3 + float2(0.0, 1.6) * TimeSec).xy;
        float2 Slope = 0.6 * Ripples;
        for (uint Patch = 0u; Patch < SeaPatchCount; ++Patch) {
            const float4 Waves = PatchWaves(Patch, RestM);
            Slope += Waves.xy;
            Out.HiddenSlope += max(Waves.w - dot(Waves.xy, Waves.xy), 0.0);
            Out.Foam += Waves.z;
        }
        Out.Slope = Slope.x * AxisX + Slope.y * float2(-AxisX.y, AxisX.x);
        Out.Foam = saturate(Out.Foam);
        return Out;
    }
};

// The opaque scene behind a transparent surface, in camera-relative meters. An opaque surface has none.
public struct SceneBehind {
    public uint ColorBindless;
    public uint DepthBindless;
    public float CameraExposure;
    public float4x4 ViewProj;
    public float4x4 InverseViewProj;

    public bool Exists() {
        return ColorBindless != 0xFFFFFFFFu && DepthBindless != 0xFFFFFFFFu;
    }

    public float2 ScreenUv(float3 Position) {
        float4 Clip = mul(ViewProj, float4(Position, 1.0));
        return float2(Clip.x / Clip.w * 0.5 + 0.5, 0.5 - Clip.y / Clip.w * 0.5);
    }

    public float3 ColorNits(float2 Uv) {
        return BindlessTextures[NonUniformResourceIndex(ColorBindless)].SampleLevel(saturate(Uv), 0.0).rgb /
            CameraExposure;
    }

    public float3 Position(float2 Uv) {
        float Depth = BindlessTextures[NonUniformResourceIndex(DepthBindless)].SampleLevel(saturate(Uv), 0.0).r;
        float4 World = mul(InverseViewProj, float4(Uv.x * 2.0 - 1.0, 1.0 - Uv.y * 2.0, min(Depth, 0.999999), 1.0));
        return World.xyz / World.w;
    }
};

public struct SurfaceEvaluationInput {
    public WaterRipples Ripples;
    public SeaWaves Sea;
    public SceneBehind Behind;
    public float2 FragmentUv;
    public float3 CameraRelativePosition;
    public float3 WrappedWorldPosition;
    public float3 GeomNormal;
    public float3 ShadingNormal;
    public float3 ViewDirection;
    public float2 Uv0;
    public float2 Uv1;
    public float4 VertexColor;
    public float4 ShaderParams;
    public float4 BaseColor;
    public float3 EmissiveNits;
    public float Metallic;
    public float Roughness;
    public float Ao;
    // Reflectance seen head-on where the surface is not metal.
    public float3 DielectricF0;
    public float TimeSec;
    public GpuMaterialData Material;
};

public struct SurfaceEvaluationOutput {
    public float4 BaseColor;
    public float3 EmissiveNits;
    public float3 ShadingNormal;
    public float Metallic;
    public float Roughness;
    public float Ao;
    public float3 DielectricF0;
    // How little the temporal anti-aliasing may reuse of earlier frames where this surface is transparent: 0 for
    // still glass, 1 for a pattern that runs across the surface.
    public float Reactive;
};

public interface ISurfaceMaterial {
    SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input);
};

public struct DefaultSurfaceMaterial : ISurfaceMaterial {
    public __init() {}

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        SurfaceEvaluationOutput Out;
        Out.BaseColor = Input.BaseColor;
        Out.EmissiveNits = Input.EmissiveNits;
        Out.ShadingNormal = Input.ShadingNormal;
        Out.Metallic = Input.Metallic;
        Out.Roughness = Input.Roughness;
        Out.Ao = Input.Ao;
        Out.DielectricF0 = Input.DielectricF0;
        Out.Reactive = 0.0;
        return Out;
    }
};
