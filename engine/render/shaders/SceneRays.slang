// Traces the ray scene. The including file sets SceneRayMask to the meshes its rays can hit.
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

// Whether a ray stops at a triangle of a cut-out material, by the same test as in the shadow maps.
bool IsSolidAt(GpuSceneGlobals Globals, uint InstanceIndex, uint PrimitiveIndex, float2 Barycentrics) {
    GpuInstanceData Instance = InstanceBuffers[NonUniformResourceIndex(Globals.InstanceBufferBindless)][InstanceIndex];
    GpuMaterialData Material =
        MaterialBuffers[NonUniformResourceIndex(Globals.MaterialBufferBindless)][Instance.MaterialIndex];
    const uint FirstIndex = Instance.FirstIndex + PrimitiveIndex * 3u;
    const uint3 Indices = uint3(LoadIndex(Globals, FirstIndex), LoadIndex(Globals, FirstIndex + 1u),
                                LoadIndex(Globals, FirstIndex + 2u));
    const uint3 Vertices = uint3(int3(Indices) + Instance.BaseVertex);
    const float2 Uv = LoadVertexUv(Globals, Vertices.x) * (1.0 - Barycentrics.x - Barycentrics.y) +
                      LoadVertexUv(Globals, Vertices.y) * Barycentrics.x +
                      LoadVertexUv(Globals, Vertices.z) * Barycentrics.y;
    const float Alpha = BindlessTextures[NonUniformResourceIndex(Material.AlbedoBindlessIndex)]
                            .SampleLevel(Uv * Instance.UvScale, 0.0)
                            .a *
                        Material.BaseColorFactor.a * Instance.TintColor.a;
    return Alpha >= Material.GetAlphaCutoff();
}

void TraceScene<let Flags : uint>(GpuSceneGlobals Globals, RayDesc Ray, uint Mask, inout RayQuery<Flags> Query) {
    Query.TraceRayInline(SceneAccelerationStructure, RAY_FLAG_NONE, Mask, Ray);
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
