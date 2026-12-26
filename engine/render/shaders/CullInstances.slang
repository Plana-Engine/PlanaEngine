import PbrCommon;

static const uint CullFilterShadowCasters = 1u;
static const uint CullFilterSingleSided = 2u;
static const uint CullFilterDoubleSided = 4u;
static const uint CullFilterOutline = 8u;
static const uint CullFilterHairStencil = 16u;
static const uint CullFilterStaticOnly = 32u;
static const uint CullFilterToon = 64u;
static const uint CullFilterWithoutToon = 128u;
static const uint CullFilterWithoutLightSources = 256u;
static const uint CullFilterDepthOnlyCasters = 512u;
static const uint CullFilterShadedCasters = 1024u;
static const uint CullFilterOutsideFinerCascade = 8192u;

[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<GpuIndirectDrawCommand> OutIndirectBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> OutCountBuffers[];

[[vk::push_constant]] ConstantBuffer<CullPushConstants> Push;

bool IsSphereInFrustum(float4 Sphere) {
    [unroll]
    for (int PlaneIndex = 0; PlaneIndex < 6; ++PlaneIndex) {
        if (PlaneIndex == 4 && (Push.FilterFlags & CullFilterOutsideFinerCascade) != 0u) {
            continue;
        }
        float4 Plane = Push.FrustumPlanes[PlaneIndex];
        float SignedDistance = dot(Plane.xyz, Sphere.xyz) + Plane.w;
        if (SignedDistance < -Sphere.w) {
            return false;
        }
    }
    return true;
}

// Both cascades have the same axes, so the sides of the finer one are those of this one, moved in.
bool IsSphereInFinerCascade(float4 Sphere) {
    [unroll]
    for (int Side = 0; Side < 4; ++Side) {
        const float4 Plane = Push.FrustumPlanes[Side];
        if (dot(Plane.xyz, Sphere.xyz) + Plane.w - Push.FrustumPlanes[4][Side] < Sphere.w) {
            return false;
        }
    }
    return true;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void ComputeMain(uint3 DispatchThreadId : SV_DispatchThreadID) {
    uint InstanceIndex = DispatchThreadId.x;
    if (InstanceIndex >= Push.InstanceCount) {
        return;
    }

    GpuInstanceData Instance =
        InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][InstanceIndex];
    if (Instance.IndexCount == 0u) {
        return;
    }

    const bool ForShadows = (Push.FilterFlags & CullFilterShadowCasters) != 0u;
    if (ForShadows ? (Instance.Flags & InstanceFlagCastShadow) == 0u
                   : (Instance.Flags & InstanceFlagsDrawnOneByOne) != 0u) {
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

    if ((Push.FilterFlags & CullFilterStaticOnly) != 0u &&
        (Instance.Flags & (InstanceFlagDeformed | InstanceFlagParticle)) != 0u) {
        return;
    }

    if ((Push.FilterFlags & CullFilterToon) != 0u && (Instance.Flags & InstanceFlagToon) == 0u) {
        return;
    }

    if ((Push.FilterFlags & CullFilterWithoutToon) != 0u && (Instance.Flags & InstanceFlagToon) != 0u) {
        return;
    }

    if ((Push.FilterFlags & CullFilterWithoutLightSources) != 0u && (Instance.Flags & InstanceFlagLightSource) != 0u) {
        return;
    }

    if ((Push.FilterFlags & CullFilterDepthOnlyCasters) != 0u && (Instance.Flags & InstanceFlagShadedCaster) != 0u) {
        return;
    }

    if ((Push.FilterFlags & CullFilterShadedCasters) != 0u && (Instance.Flags & InstanceFlagShadedCaster) == 0u) {
        return;
    }

    if (Push.CullingEnabled != 0u && !IsSphereInFrustum(Instance.BoundingSphere)) {
        return;
    }

    if (Push.CullingEnabled != 0u && (Push.FilterFlags & CullFilterOutsideFinerCascade) != 0u &&
        IsSphereInFinerCascade(Instance.BoundingSphere)) {
        return;
    }

    uint Slot = 0u;
    InterlockedAdd(
        OutCountBuffers[NonUniformResourceIndex(Push.CountBufferBindless)][Push.CountElementIndex],
        1u, Slot);

    GpuIndirectDrawCommand Command;
    Command.IndexCount = Instance.IndexCount;
    Command.InstanceCount = 1u;
    Command.FirstIndex = Instance.FirstIndex;
    Command.VertexOffset = Instance.BaseVertex;
    Command.FirstInstance = InstanceIndex;

    OutIndirectBuffers[NonUniformResourceIndex(Push.IndirectBufferBindless)]
                      [Push.IndirectBaseOffset + Slot] = Command;
}
