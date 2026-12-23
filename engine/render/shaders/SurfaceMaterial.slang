module SurfaceMaterial;

import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];

public float4 SampleMaterialTexture(uint Bindless, float2 Uv) {
    return BindlessTextures[NonUniformResourceIndex(Bindless)].Sample(Uv);
}

// The opaque scene behind a transparent surface, in camera-relative meters. An opaque surface has none.
public struct SceneBehind {
    public uint ColorBindless;
    public uint DepthBindless;
    public float4x4 ViewProj;
    public float4x4 InverseViewProj;

    public bool Exists() {
        return ColorBindless != 0xFFFFFFFFu && DepthBindless != 0xFFFFFFFFu;
    }

    public float2 ScreenUv(float3 Position) {
        float4 Clip = mul(ViewProj, float4(Position, 1.0));
        return float2(Clip.x / Clip.w * 0.5 + 0.5, 0.5 - Clip.y / Clip.w * 0.5);
    }

    public float3 Color(float2 Uv) {
        return BindlessTextures[NonUniformResourceIndex(ColorBindless)].SampleLevel(saturate(Uv), 0.0).rgb;
    }

    public float3 Position(float2 Uv) {
        float Depth = BindlessTextures[NonUniformResourceIndex(DepthBindless)].SampleLevel(saturate(Uv), 0.0).r;
        float4 World = mul(InverseViewProj, float4(Uv.x * 2.0 - 1.0, 1.0 - Uv.y * 2.0, min(Depth, 0.999999), 1.0));
        return World.xyz / World.w;
    }
};

public struct SurfaceEvaluationInput {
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
        Out.Emissive = Input.Emissive;
        Out.ShadingNormal = Input.ShadingNormal;
        Out.Metallic = Input.Metallic;
        Out.Roughness = Input.Roughness;
        Out.Ao = Input.Ao;
        Out.Reactive = 0.0;
        return Out;
    }
};
