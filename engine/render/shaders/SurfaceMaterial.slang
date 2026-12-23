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

public struct SurfaceEvaluationInput {
    public WaterRipples Ripples;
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
        return Out;
    }
};
