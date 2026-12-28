// Traces the ray scene. The mask of a ray is made of the RAY_MASK values of the meshes it can hit.
uint LoadIndex(GpuSceneGlobals Globals, uint Index) {
    return Rays.Indices[Index];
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
    return Rays.Vertices[Corners.Vertices.x].GetUv0() * Corners.Weights.x +
           Rays.Vertices[Corners.Vertices.y].GetUv0() * Corners.Weights.y +
           Rays.Vertices[Corners.Vertices.z].GetUv0() * Corners.Weights.z;
}

float4 LoadVertexColor(GpuSceneGlobals Globals, uint ExtraVertex) {
    return UnpackRgba8Unorm(
        Scene.ExtraVertices[ExtraVertex].Color0Rgba8);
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
    GpuInstanceData Instance = Scene.Instances[InstanceIndex];
    GpuMaterialData Material =
        Scene.Materials[Instance.MaterialIndex];
    const HitCorners Corners = FindHitCorners(Globals, Instance, PrimitiveIndex, Barycentrics);
    const float Alpha = TableTexture(Material.AlbedoBindlessIndex)
                            .SampleLevel(HitUv(Globals, Corners) * Instance.UvScale, 0.0)
                            .a *
                        Material.BaseColorFactor.a * HitTint(Globals, Instance, Corners).a;
    return Alpha >= Material.GetAlphaCutoff();
}

void TraceScene<let Flags : uint>(GpuSceneGlobals Globals, RayDesc Ray, uint Mask, inout RayQuery<Flags> Query) {
    Query.TraceRayInline(Rays.Tlas, RAY_FLAG_NONE, Mask, Ray);
    while (Query.Proceed()) {
        if (Query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            IsSolidAt(Globals, Query.CandidateInstanceID() + Query.CandidateGeometryIndex(),
                      Query.CandidatePrimitiveIndex(), Query.CandidateTriangleBarycentrics())) {
            Query.CommitNonOpaqueTriangleHit();
        }
    }
}

// How far away something blocks the ray, not always the nearest thing.
Optional<float> TraceBlocker(GpuSceneGlobals Globals, float3 Origin, float3 Direction, float Distance, uint Mask) {
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> Query;
    RayDesc Ray;
    Ray.Origin = Origin;
    Ray.Direction = Direction;
    Ray.TMin = 0.0;
    Ray.TMax = Distance;
    TraceScene(Globals, Ray, Mask, Query);
    if (Query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
        return none;
    }
    return Query.CommittedRayT();
}
