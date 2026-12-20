module SurfaceMaterial;

import PbrCommon;

public struct SurfaceEvaluationInput {
    public float3 CameraRelativePosition;
    // The world position wrapped to WorldPatternPeriodM per axis: for world-space patterns that repeat at a divisor
    // of the period. Positions and distances use CameraRelativePosition.
    public float3 WrappedWorldPosition;
    public float3 GeomNormal;
    public float3 ShadingNormal;
    public float3 ViewDirection;
    public float2 Uv0;
    public float2 Uv1;
    public float4 VertexColor;
    public float4 ShaderParams;
    public float4 BaseColor;
    public float3 Emissive;
    public float Metallic;
    public float Roughness;
    public float Ao;
    public float TimeSec;
    public GpuMaterialData Material;
};

public struct SurfaceEvaluationOutput {
    public float4 BaseColor;
    public float3 Emissive;
    public float3 ShadingNormal;
    public float Metallic;
    public float Roughness;
    public float Ao;
};

public interface ISurfaceMaterial {
    SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input);
};

public struct DefaultSurfaceMaterial : ISurfaceMaterial {
    public __init() {}

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        SurfaceEvaluationOutput Out;
        Out.BaseColor = Input.BaseColor;
        Out.Emissive = Input.Emissive;
        Out.ShadingNormal = Input.ShadingNormal;
        Out.Metallic = Input.Metallic;
        Out.Roughness = Input.Roughness;
        Out.Ao = Input.Ao;
        return Out;
    }
};
