module SurfaceMaterial;

import PbrCommon;

public struct SurfaceEvaluationInput {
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
