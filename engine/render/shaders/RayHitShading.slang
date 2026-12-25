// Lights the surface a ray hits: probe rays and reflection rays share it.
#include "SceneRays.slang"

float3 SampleSkyRadiance(GpuSceneGlobals Globals, float3 Direction) {
    float IblIntensity = Globals.SunColorAndIblIntensity.w;
    if (Globals.SkyCubeBindless != 0xFFFFFFFFu) {
        uint Width;
        uint Height;
        BindlessCubemaps[NonUniformResourceIndex(Globals.SkyCubeBindless)].GetDimensions(Width, Height);
        float SkyLod = log2(float(Width) / 32.0);
        float3 Sky =
            BindlessCubemaps[NonUniformResourceIndex(Globals.SkyCubeBindless)].SampleLevel(Direction, SkyLod).rgb;
        return min(Sky, float3(16.0, 16.0, 16.0)) * IblIntensity;
    }
    return Globals.SkyHorizonColor.rgb * (0.5 * IblIntensity);
}

float3 SampleIndirectIrradiance(GpuSceneGlobals Globals, float3 P, float3 N, float3 V, float SeenDistance) {
    float3 Ibl = Globals.SkyHorizonColor.rgb * 0.5;
    if (Globals.IrradianceCubeBindless != 0xFFFFFFFFu) {
        Ibl = BindlessCubemaps[NonUniformResourceIndex(Globals.IrradianceCubeBindless)].SampleLevel(N, 0.0).rgb;
    }
    return BlendGiIrradiance(Globals, P, N, V, SeenDistance, Ibl * Globals.SunColorAndIblIntensity.w);
}

float3 EvaluateDirectIrradiance(GpuSceneGlobals Globals, float3 P, float3 N) {
    const float ShadowRayBias = 0.02;
    float3 Origin = P + N * ShadowRayBias;
    float3 Sum = float3(0.0, 0.0, 0.0);
    float3 SunL = normalize(Globals.SunDirectionAndIntensity.xyz);
    float SunNdotL = dot(N, SunL);
    if (Globals.SunDirectionAndIntensity.w > 0.0 && SunNdotL > 0.0 &&
        !TraceBlocker(Globals, Origin, SunL, GiMissDistance, SceneRayMask).hasValue) {
        Sum += Globals.SunColorAndIblIntensity.rgb * (Globals.SunDirectionAndIntensity.w * SunNdotL);
    }
    for (uint LightIndex = 0u; LightIndex < Globals.LocalLightCount; ++LightIndex) {
        GpuLocalLight Light = LoadLocalLight(Globals, LightIndex);
        float3 L;
        float3 Radiance;
        if (!EvaluateLocalLight(Light, P, L, Radiance)) {
            continue;
        }
        float NdotL = dot(N, L);
        if (NdotL <= 0.0) {
            continue;
        }
        float LightDistance = length(Light.PositionAndRange.xyz - Origin);
        uint Mask = HasSourceMesh(Light) ? SceneRayMask & ~RayMaskLightSource : SceneRayMask;
        if (!TraceBlocker(Globals, Origin, L, max(LightDistance - ShadowRayBias, 0.0), Mask).hasValue) {
            Sum += Radiance * NdotL;
        }
    }
    return Sum;
}

// A hit is lit without highlights. In their place it scatters this share of its reflection colour, what a fully rough
// surface reflects (B. Karis, "Real Shading in Unreal Engine 4"). Without it metal would look black in a mirror, and
// everything else too dark and too colourful.
static const float RoughSpecularShare = 0.45;

// LightSourceShare is how much of the glow of a mesh the ray brings when a light already shines from that mesh.
float3 ShadeHit(GpuSceneGlobals Globals, float3 RayDirection, float HitDistance, float TextureLod,
                uint InstanceIndex, uint PrimitiveIndex, float2 Barycentrics, float LightSourceShare,
                out bool OutBackFace) {
    GpuInstanceData Instance = InstanceBuffers[NonUniformResourceIndex(Globals.InstanceBufferBindless)][InstanceIndex];
    GpuMaterialData Material =
        MaterialBuffers[NonUniformResourceIndex(Globals.MaterialBufferBindless)][Instance.MaterialIndex];

    uint FirstIndex = Instance.FirstIndex + PrimitiveIndex * 3u;
    uint3 Indices = uint3(LoadIndex(Globals, FirstIndex), LoadIndex(Globals, FirstIndex + 1u),
                          LoadIndex(Globals, FirstIndex + 2u));
    uint3 Vertices = uint3(int3(Indices) + Instance.BaseVertex);
    float3 Weights = float3(1.0 - Barycentrics.x - Barycentrics.y, Barycentrics.x, Barycentrics.y);

    float3 P0 = mul(Instance.CameraRelativeModel, float4(LoadVertexFloat3(Globals, Vertices.x, 0u), 1.0)).xyz;
    float3 P1 = mul(Instance.CameraRelativeModel, float4(LoadVertexFloat3(Globals, Vertices.y, 0u), 1.0)).xyz;
    float3 P2 = mul(Instance.CameraRelativeModel, float4(LoadVertexFloat3(Globals, Vertices.z, 0u), 1.0)).xyz;
    float3 ObjectNormal = LoadVertexFloat3(Globals, Vertices.x, 3u) * Weights.x +
                          LoadVertexFloat3(Globals, Vertices.y, 3u) * Weights.y +
                          LoadVertexFloat3(Globals, Vertices.z, 3u) * Weights.z;
    float3 N = normalize(mul(Instance.CameraRelativeModel, float4(ObjectNormal, 0.0)).xyz);
    float3 GeomN = cross(P1 - P0, P2 - P0);
    GeomN = dot(GeomN, GeomN) > 1e-20 ? normalize(GeomN) : N;
    if (dot(GeomN, N) < 0.0) {
        GeomN = -GeomN;
    }

    OutBackFace = dot(GeomN, RayDirection) > 0.0;
    if (OutBackFace) {
        if ((Instance.Flags & InstanceFlagDoubleSided) == 0u) {
            return float3(0.0, 0.0, 0.0);
        }
        OutBackFace = false;
        GeomN = -GeomN;
        N = -N;
    }

    float3 HitP = P0 * Weights.x + P1 * Weights.y + P2 * Weights.z;
    float2 MeshUv = LoadVertexUv(Globals, Vertices.x) * Weights.x + LoadVertexUv(Globals, Vertices.y) * Weights.y +
                    LoadVertexUv(Globals, Vertices.z) * Weights.z;
    float2 Uv = SurfaceUv(Globals, Material, MeshUv, HitP, GeomN) * Instance.UvScale;
    float3 BaseColor = BindlessTextures[NonUniformResourceIndex(Material.AlbedoBindlessIndex)]
                           .SampleLevel(Uv, TextureLod)
                           .rgb *
                       Material.BaseColorFactor.rgb * Instance.TintColor.rgb;
    float3 Emissive = BindlessTextures[NonUniformResourceIndex(Material.EmissiveBindlessIndex)]
                          .SampleLevel(Uv, TextureLod)
                          .rgb *
                      Material.EmissiveNitsAndNormalScale.xyz * Instance.EmissionScale * Globals.CameraExposure;
    if ((Instance.Flags & InstanceFlagLightSource) != 0u) {
        Emissive *= LightSourceShare;
    }
    if (Material.ShadingModel == ShadingModelUnlit) {
        return BaseColor + Emissive;
    }
    const float MetallicTexture =
        BindlessTextures[NonUniformResourceIndex(Material.OrmBindlessIndex)].SampleLevel(Uv, TextureLod).b;
    const float Metallic = saturate(MetallicTexture * Material.GetMetallicFactor());
    const float3 ReflectionColor = lerp(Material.DielectricSpecular.rgb, BaseColor, Metallic);
    const float3 DiffuseColor = BaseColor * (1.0 - Metallic) * (1.0 - Material.DielectricSpecular.rgb);
    const float3 Albedo = DiffuseColor + ReflectionColor * RoughSpecularShare;

    float3 V = -RayDirection;
    float3 Direct = EvaluateDirectIrradiance(Globals, HitP, GeomN);
    float3 Indirect = SampleIndirectIrradiance(Globals, HitP, GeomN, V, HitDistance);
    return Albedo * (Direct * (1.0 / Pi) + Indirect) + Emissive;
}
