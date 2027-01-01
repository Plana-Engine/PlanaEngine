// Lights the surface a ray hits: probe rays and reflection rays share it. The including file sets SceneRayMask to the
// meshes its rays can hit.
#include "SceneRays.slang"
#include "SkyLight.slang"

float3 SampleIndirectIrradiance(GpuSceneGlobals Globals, float3 P, float3 N, GiViewer Viewer) {
    return BlendGiIrradiance(Globals, P, N, Viewer, SampleSkyIrradiance(Globals, N));
}

float3 EvaluateDirectIrradiance(GpuSceneGlobals Globals, float3 P, float3 N) {
    const float ShadowRayBias = 0.02;
    float3 Origin = P + N * ShadowRayBias;
    float3 Sum = float3(0.0, 0.0, 0.0);
    float3 SunL = normalize(Globals.DirectionToSunAndIntensity.xyz);
    float SunNdotL = dot(N, SunL);
    if (Globals.DirectionToSunAndIntensity.w > 0.0 && SunNdotL > 0.0 &&
        !TraceBlocker(Globals, Origin, SunL, GiMissDistance, SceneRayMask).hasValue) {
        Sum += Globals.SunColorAndIblIntensity.rgb * (Globals.DirectionToSunAndIntensity.w * SunNdotL);
    }
    for (uint LightIndex = Globals.FirstNearLight; LightIndex < Globals.LocalLightCount; ++LightIndex) {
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

// The mean colour of the materials that a layered material mixes: a hit is seen from too far for their detail.
float3 MixedLayerColor(GpuMaterialData Material, float4 Weights) {
    static const float SmallestMip = 16.0;
    static const float2 Uv = float2(0.5, 0.5);
    float3 Color = float3(0.0, 0.0, 0.0);
    float Total = 1e-4;
    for (uint Layer = 0u; Layer < 4u; ++Layer) {
        if (Weights[Layer] <= 0.0 || Material.LayerMaterials[Layer] == InvalidBindlessIndex) {
            continue;
        }
        const GpuMaterialData Mixed =
            Scene.Materials[Material.LayerMaterials[Layer]];
        Color += Weights[Layer] * Mixed.BaseColorFactor.rgb *
                 TableTexture(Mixed.AlbedoBindlessIndex).SampleLevel(Uv, SmallestMip).rgb;
        Total += Weights[Layer];
    }
    return Color / Total;
}

// Always true. Without this read before the others, Mesa's software driver (25.2, which CI draws with) crashes when
// rays drawn together read different textures: it keeps the address of the table for some of the rays only.
bool IsTableThere() {
    return Table.Textures[0].SampleLevel(Table.MaterialSampler, float2(0.0, 0.0), 0.0).a > 0.0;
}

// LightSourceShare is how much of the glow of a mesh the ray brings when a light already shines from that mesh.
// StartNormal is that of the surface which the ray starts on, or 0 in the air.
float3 ShadeHit(GpuSceneGlobals Globals, float3 RayDirection, float HitDistance, float3 StartNormal, float TextureLod,
                uint InstanceIndex, uint PrimitiveIndex, float2 Barycentrics, float LightSourceShare,
                out bool OutBackFace) {
    if (!IsTableThere()) {
        OutBackFace = false;
        return float3(0.0, 0.0, 0.0);
    }
    GpuInstanceData Instance = Scene.Instances[InstanceIndex];
    GpuMaterialData Material =
        Scene.Materials[Instance.MaterialIndex];

    const HitCorners Corners = FindHitCorners(Globals, Instance, PrimitiveIndex, Barycentrics);
    const uint3 Vertices = Corners.Vertices;
    const float3 Weights = Corners.Weights;

    float3 Local0 = Rays.Vertices[Vertices.x].GetPosition();
    float3 Local1 = Rays.Vertices[Vertices.y].GetPosition();
    float3 Local2 = Rays.Vertices[Vertices.z].GetPosition();
    float3 P0 = mul(Instance.CameraRelativeModel, float4(Local0, 1.0)).xyz;
    float3 P1 = mul(Instance.CameraRelativeModel, float4(Local1, 1.0)).xyz;
    float3 P2 = mul(Instance.CameraRelativeModel, float4(Local2, 1.0)).xyz;
    float3 ObjectNormal = DecodeOctahedralNormal(Rays.Vertices[Vertices.x].Normal) * Weights.x +
                          DecodeOctahedralNormal(Rays.Vertices[Vertices.y].Normal) * Weights.y +
                          DecodeOctahedralNormal(Rays.Vertices[Vertices.z].Normal) * Weights.z;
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
    float3 LocalHit = Local0 * Weights.x + Local1 * Weights.y + Local2 * Weights.z;
    float2 Uv = SurfaceUv(Material, HitUv(Globals, Corners), LocalHit, ObjectNormal, Instance.CameraRelativeModel)
                * Instance.UvScale;
    const float4 Tint = HitTint(Globals, Instance, Corners);
    float3 BaseColor = TableTexture(Material.AlbedoBindlessIndex)
                           .SampleLevel(Uv, TextureLod)
                           .rgb *
                       Material.BaseColorFactor.rgb * Tint.rgb;
    if (Material.LayerMaterials[0] != InvalidBindlessIndex) {
        BaseColor = MixedLayerColor(Material, Tint);
    }
    float3 Emissive = Material.EmissiveNitsAndNormalScale.xyz * Instance.EmissionScale * Globals.CameraExposure;
    // Most surfaces do not glow. Reading the texture only for those that do also avoids a crash of Mesa 25.2.8's
    // software driver, which this read caused after the one of the albedo.
    if (any(Emissive > 0.0)) {
        Emissive *= TableTexture(Material.EmissiveBindlessIndex)
                        .SampleLevel(Uv, TextureLod)
                        .rgb;
    }
    if ((Instance.Flags & InstanceFlagLightSource) != 0u) {
        Emissive *= LightSourceShare;
    }
    if (Material.ShadingModel == ShadingModelUnlit) {
        return BaseColor + Emissive;
    }
    const float MetallicTexture =
        TableTexture(Material.OrmBindlessIndex).SampleLevel(Uv, TextureLod).b;
    const float Metallic = saturate(MetallicTexture * Material.GetMetallicFactor());
    const float3 ReflectionColor = lerp(Material.DielectricSpecular.rgb, BaseColor, Metallic);
    const float3 DiffuseColor = BaseColor * (1.0 - Metallic) * (1.0 - Material.DielectricSpecular.rgb);
    const float3 Albedo = DiffuseColor + ReflectionColor * RoughSpecularShare;

    float3 V = -RayDirection;
    float3 Direct = EvaluateDirectIrradiance(Globals, HitP, GeomN);
    float3 Indirect = SampleIndirectIrradiance(Globals, HitP, GeomN, GiViewer(V, HitDistance, StartNormal));
    return Albedo * (Direct * (1.0 / Pi) + Indirect) + Emissive;
}
