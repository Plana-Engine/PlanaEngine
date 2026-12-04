import PbrCommon;

struct CullPushConstants {
    float4 FrustumPlanes[6];
    uint InstanceCount;
    uint InstanceBufferBindless;
    uint IndirectBufferBindless;
    uint CountBufferBindless;
    uint CountElementIndex;
    uint IndirectBaseOffset;
    uint FilterFlags; // CullFilter* bits
    uint CullingEnabled;
};

// CullPushConstants::FilterFlags bits (mirror plana/render/ShaderInterop.h): which instances this
// dispatch keeps.
static const uint CullFilterShadowCasters = 1u;
static const uint CullFilterSingleSided = 2u;
static const uint CullFilterDoubleSided = 4u;
static const uint CullFilterOutline = 8u;
static const uint CullFilterHairStencil = 16u;

[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<GpuIndirectDrawCmd> OutIndirectBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> OutCountBuffers[];

[[vk::push_constant]] ConstantBuffer<CullPushConstants> Push;

bool IsSphereInFrustum(float4 Sphere) {
    [unroll]
    for (int PlaneIdx = 0; PlaneIdx < 6; ++PlaneIdx) {
        float4 Plane = Push.FrustumPlanes[PlaneIdx];
        float SignedDistance = dot(Plane.xyz, Sphere.xyz) + Plane.w;
        if (SignedDistance < -Sphere.w) {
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

    GpuInstanceData Instance =
        InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][InstanceIdx];
    if (Instance.IndexCount == 0u) {
        return;
    }

    // AlphaMode::Blend instances are rendered in back-to-front sorted HdrTransparentPbrPass.
    if ((Instance.Flags & InstanceFlagAlphaBlend) != 0u) {
        return;
    }

    if ((Push.FilterFlags & CullFilterShadowCasters) != 0u && (Instance.Flags & InstanceFlagCastShadow) == 0u) {
        return;
    }

    if ((Push.FilterFlags & CullFilterSingleSided) != 0u && (Instance.Flags & InstanceFlagDoubleSided) != 0u) {
        return;
    }

    if ((Push.FilterFlags & CullFilterDoubleSided) != 0u && (Instance.Flags & InstanceFlagDoubleSided) == 0u) {
        return;
    }

    if ((Push.FilterFlags & CullFilterOutline) != 0u && (Instance.Flags & InstanceFlagOutline) == 0u) {
        return;
    }

    if ((Push.FilterFlags & CullFilterHairStencil) != 0u && (Instance.Flags & InstanceFlagHairStencil) == 0u) {
        return;
    }

    if (Push.CullingEnabled != 0u && !IsSphereInFrustum(Instance.BoundingSphere)) {
        return;
    }

    uint Slot = 0u;
    InterlockedAdd(
        OutCountBuffers[NonUniformResourceIndex(Push.CountBufferBindless)][Push.CountElementIndex],
        1u, Slot);

    GpuIndirectDrawCmd Cmd;
    Cmd.IndexCount = Instance.IndexCount;
    Cmd.InstanceCount = 1u;
    Cmd.FirstIndex = Instance.FirstIndex;
    Cmd.VertexOffset = Instance.BaseVertex;
    Cmd.FirstInstance = InstanceIdx;

    OutIndirectBuffers[NonUniformResourceIndex(Push.IndirectBufferBindless)]
                      [Push.IndirectBaseOffset + Slot] = Cmd;
}
