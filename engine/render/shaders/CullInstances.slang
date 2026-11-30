import PbrCommon;

struct CullPushConstants {
    float4 FrustumPlanes[6];
    uint InstanceCount;
    uint InstanceBufferBindless;
    uint IndirectBufferBindless;
    uint CountBufferBindless;
    uint CountElementIndex;
    uint IndirectBaseOffset;
    uint RequireShadowCaster;
    uint CullingEnabled;
};

[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<GpuIndirectDrawCmd> OutIndirectBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> OutCountBuffers[];

[[vk::push_constant]] ConstantBuffer<CullPushConstants> Push;

bool IsSphereInFrustum(float4 Sphere) {
    [unroll]
    for (int PlaneIdx = 0; PlaneIdx < 6; ++PlaneIdx) {
        float4 Plane = Push.FrustumPlanes[PlaneIdx];
        float SignedDist = dot(Plane.xyz, Sphere.xyz) + Plane.w;
        if (SignedDist < -Sphere.w) {
            return false;
        }
    }
    return true;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void ComputeMain(uint3 DispatchThreadId : SV_DispatchThreadID) {
    uint InstanceIdx = DispatchThreadId.x;
    if (InstanceIdx >= Push.InstanceCount) {
        return;
    }

    GpuInstanceData Inst =
        InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][InstanceIdx];
    if (Inst.IndexCount == 0u) {
        return;
    }

    // AlphaMode::Blend instances are rendered in back-to-front sorted HdrTransparentPbrPass.
    if ((Inst.Flags & 1024u) != 0u) {
        return;
    }

    if ((Push.RequireShadowCaster & 1u) != 0u && (Inst.Flags & 1u) == 0u) {
        return;
    }

    if ((Push.RequireShadowCaster & 2u) != 0u && (Inst.Flags & 128u) != 0u) {
        return;
    }

    if ((Push.RequireShadowCaster & 4u) != 0u && (Inst.Flags & 128u) == 0u) {
        return;
    }

    if (Push.CullingEnabled != 0u && !IsSphereInFrustum(Inst.BoundingSphere)) {
        return;
    }

    uint Slot = 0u;
    InterlockedAdd(
        OutCountBuffers[NonUniformResourceIndex(Push.CountBufferBindless)][Push.CountElementIndex],
        1u, Slot);

    GpuIndirectDrawCmd Cmd;
    Cmd.IndexCount = Inst.IndexCount;
    Cmd.InstanceCount = 1u;
    Cmd.FirstIndex = Inst.FirstIndex;
    Cmd.VertexOffset = Inst.BaseVertex;
    Cmd.FirstInstance = InstanceIdx;

    OutIndirectBuffers[NonUniformResourceIndex(Push.IndirectBufferBindless)]
                      [Push.IndirectBaseOffset + Slot] = Cmd;
}
