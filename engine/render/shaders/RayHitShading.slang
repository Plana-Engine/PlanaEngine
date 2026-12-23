// Lights the surface a ray hits: probe rays and reflection rays share it. The including file sets SceneRayMask to the
// meshes its rays can hit.
static const uint StaticVertexWords = 12u;

uint LoadVertexWord(GpuSceneGlobals Globals, uint Vertex, uint Word) {
    const uint Index = Vertex * StaticVertexWords + Word;
    return GiUintBuffers[NonUniformResourceIndex(Globals.VertexBufferBindless)][Index];
}

float3 LoadVertexFloat3(GpuSceneGlobals Globals, uint Vertex, uint Word) {
    return asfloat(uint3(LoadVertexWord(Globals, Vertex, Word), LoadVertexWord(Globals, Vertex, Word + 1u),
                         LoadVertexWord(Globals, Vertex, Word + 2u)));
}

float2 LoadVertexUv(GpuSceneGlobals Globals, uint Vertex) {
    return asfloat(uint2(LoadVertexWord(Globals, Vertex, 10u), LoadVertexWord(Globals, Vertex, 11u)));
}

uint LoadIndex(GpuSceneGlobals Globals, uint Index) {
    return GiUintBuffers[NonUniformResourceIndex(Globals.IndexBufferBindless)][Index];
}

// The corners of the triangle a ray hit and how much each one counts at the hit.
struct HitCorners {
    uint3 Vertices;
    uint3 ExtraVertices;
    float3 Weights;
};

HitCorners FindHitCorners(GpuSceneGlobals Globals, GpuInstanceData Instance, uint PrimitiveIndex,
                          float2 Barycentrics) {
    const uint FirstIndex = Instance.FirstIndex + PrimitiveIndex * 3u;
    const uint3 Indices = uint3(LoadIndex(Globals, FirstIndex), LoadIndex(Globals, FirstIndex + 1u),
                                LoadIndex(Globals, FirstIndex + 2u));
    HitCorners Corners;
    Corners.Vertices = uint3(int3(Indices) + Instance.BaseVertex);
    Corners.ExtraVertices = Indices + Instance.ExtraVertexBase;
    Corners.Weights = float3(1.0 - Barycentrics.x - Barycentrics.y, Barycentrics.x, Barycentrics.y);
    return Corners;
}

float2 HitUv(GpuSceneGlobals Globals, HitCorners Corners) {
    return LoadVertexUv(Globals, Corners.Vertices.x) * Corners.Weights.x +
           LoadVertexUv(Globals, Corners.Vertices.y) * Corners.Weights.y +
           LoadVertexUv(Globals, Corners.Vertices.z) * Corners.Weights.z;
}

float4 LoadVertexColor(GpuSceneGlobals Globals, uint ExtraVertex) {
    return UnpackRgba8Unorm(
        ExtraVertexBuffers[NonUniformResourceIndex(Globals.ExtraVertexBufferBindless)][ExtraVertex].Color0Rgba8);
}

// The colour that a drawn picture multiplies the material with.
float4 HitTint(GpuSceneGlobals Globals, GpuInstanceData Instance, HitCorners Corners) {
    const uint ExtraColorFlags = InstanceFlagHasExtra | InstanceFlagColor0;
    if ((Instance.Flags & ExtraColorFlags) != ExtraColorFlags) {
        return Instance.TintColor;
    }
    return Instance.TintColor * (LoadVertexColor(Globals, Corners.ExtraVertices.x) * Corners.Weights.x +
                                 LoadVertexColor(Globals, Corners.ExtraVertices.y) * Corners.Weights.y +
                                 LoadVertexColor(Globals, Corners.ExtraVertices.z) * Corners.Weights.z);
}

// Whether a ray stops at a triangle of a cut-out material, by the same test as in the shadow maps.
bool IsSolidAt(GpuSceneGlobals Globals, uint InstanceIndex, uint PrimitiveIndex, float2 Barycentrics) {
    GpuInstanceData Instance = InstanceBuffers[NonUniformResourceIndex(Globals.InstanceBufferBindless)][InstanceIndex];
    GpuMaterialData Material =
        MaterialBuffers[NonUniformResourceIndex(Globals.MaterialBufferBindless)][Instance.MaterialIndex];
    const HitCorners Corners = FindHitCorners(Globals, Instance, PrimitiveIndex, Barycentrics);
    const float Alpha = BindlessTextures[NonUniformResourceIndex(Material.AlbedoBindlessIndex)]
                            .SampleLevel(HitUv(Globals, Corners) * Instance.UvScale, 0.0)
                            .a *
                        Material.BaseColorFactor.a * HitTint(Globals, Instance, Corners).a;
    return Alpha >= Material.GetAlphaCutoff();
}

void TraceScene<let Flags : uint>(GpuSceneGlobals Globals, RayDesc Ray, inout RayQuery<Flags> Query) {
    Query.TraceRayInline(SceneAccelerationStructure, RAY_FLAG_NONE, SceneRayMask, Ray);
    while (Query.Proceed()) {
        if (Query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            IsSolidAt(Globals, Query.CandidateInstanceID() + Query.CandidateGeometryIndex(),
                      Query.CandidatePrimitiveIndex(), Query.CandidateTriangleBarycentrics())) {
            Query.CommitNonOpaqueTriangleHit();
        }
    }
}

bool IsOccluded(GpuSceneGlobals Globals, float3 Origin, float3 Direction, float Distance) {
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> Query;
    RayDesc Ray;
    Ray.Origin = Origin;
    Ray.Direction = Direction;
    Ray.TMin = 0.0;
    Ray.TMax = Distance;
    TraceScene(Globals, Ray, Query);
    return Query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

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

float3 SampleIndirectIrradiance(GpuSceneGlobals Globals, float3 P, float3 N, float3 V) {
    float3 Ibl = Globals.SkyHorizonColor.rgb * 0.5;
    if (Globals.IrradianceCubeBindless != 0xFFFFFFFFu) {
        Ibl = BindlessCubemaps[NonUniformResourceIndex(Globals.IrradianceCubeBindless)].SampleLevel(N, 0.0).rgb;
    }
    return BlendGiIrradiance(Globals, P, N, V, Ibl * Globals.SunColorAndIblIntensity.w);
}

float3 EvaluateDirectIrradiance(GpuSceneGlobals Globals, float3 P, float3 N) {
    const float ShadowRayBias = 0.02;
    float3 Origin = P + N * ShadowRayBias;
    float3 Sum = float3(0.0, 0.0, 0.0);
    float3 SunL = normalize(Globals.SunDirectionAndIntensity.xyz);
    float SunNdotL = dot(N, SunL);
    if (Globals.SunDirectionAndIntensity.w > 0.0 && SunNdotL > 0.0 &&
        !IsOccluded(Globals, Origin, SunL, GiMissDistance)) {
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
        if (!IsOccluded(Globals, Origin, L, max(LightDistance - ShadowRayBias, 0.0))) {
            Sum += Radiance * NdotL;
        }
    }
    return Sum;
}

float3 ShadeHit(GpuSceneGlobals Globals, float3 RayDirection, float TextureLod, uint InstanceIndex,
                uint PrimitiveIndex, float2 Barycentrics, out bool OutBackFace) {
    GpuInstanceData Instance = InstanceBuffers[NonUniformResourceIndex(Globals.InstanceBufferBindless)][InstanceIndex];
    GpuMaterialData Material =
        MaterialBuffers[NonUniformResourceIndex(Globals.MaterialBufferBindless)][Instance.MaterialIndex];

    const HitCorners Corners = FindHitCorners(Globals, Instance, PrimitiveIndex, Barycentrics);
    const uint3 Vertices = Corners.Vertices;
    const float3 Weights = Corners.Weights;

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
    float2 Uv = SurfaceUv(Globals, Material, HitUv(Globals, Corners), HitP, GeomN) * Instance.UvScale;
    float3 BaseColor = BindlessTextures[NonUniformResourceIndex(Material.AlbedoBindlessIndex)]
                           .SampleLevel(Uv, TextureLod)
                           .rgb *
                       Material.BaseColorFactor.rgb * HitTint(Globals, Instance, Corners).rgb;
    float3 Emissive = BindlessTextures[NonUniformResourceIndex(Material.EmissiveBindlessIndex)]
                          .SampleLevel(Uv, TextureLod)
                          .rgb *
                      Material.EmissiveAndNormalScale.xyz;
    if (Material.ShadingModel == ShadingModelUnlit) {
        return BaseColor + Emissive;
    }
    const float MetallicTexture =
        BindlessTextures[NonUniformResourceIndex(Material.OrmBindlessIndex)].SampleLevel(Uv, TextureLod).b;
    const float Metallic = saturate(MetallicTexture * Material.GetMetallicFactor());
    float3 DiffuseAlbedo = BaseColor * (1.0 - Metallic);

    float3 V = -RayDirection;
    float3 Direct = EvaluateDirectIrradiance(Globals, HitP, GeomN);
    float3 Indirect = SampleIndirectIrradiance(Globals, HitP, GeomN, V);
    return DiffuseAlbedo * (Direct * (1.0 / Pi) + Indirect) + Emissive;
}
