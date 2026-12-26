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
static const uint CullFilterStopsRain = 2048u;
static const uint CullFilterAlphaMask = 4096u;
static const uint CullFilterWithoutAlphaMask = 8192u;

[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<GpuIndirectDrawCommand> OutIndirectBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> OutCountBuffers[];

[[vk::push_constant]] ConstantBuffer<CullPushConstants> Push;

bool IsSphereInFrustum(float4 Sphere) {
    [unroll]
    for (int PlaneIndex = 0; PlaneIndex < 6; ++PlaneIndex) {
        float4 Plane = Push.FrustumPlanes[PlaneIndex];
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
    // Light passes through glass, rain does not.
    const uint CasterFlags = InstanceFlagCastShadow |
                             ((Push.FilterFlags & CullFilterStopsRain) != 0u ? 0u : InstanceFlagAlphaBlend);
    if (ForShadows ? (Instance.Flags & CasterFlags) != InstanceFlagCastShadow
                   : (Instance.Flags & InstanceFlagsDrawnOneByOne) != 0u) {
        return;
    }

    // Rain runs through grass to the ground.
    if ((Push.FilterFlags & CullFilterStopsRain) != 0u && Instance.FirstCopy != 0xFFFFFFFFu) {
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

    if ((Push.FilterFlags & CullFilterAlphaMask) != 0u && (Instance.Flags & InstanceFlagAlphaMask) == 0u) {
        return;
    }

    if ((Push.FilterFlags & CullFilterWithoutAlphaMask) != 0u && (Instance.Flags & InstanceFlagAlphaMask) != 0u) {
        return;
    }

    if (Push.CullingEnabled != 0u && !IsSphereInFrustum(Instance.BoundingSphere)) {
        return;
    }

    uint Slot = 0u;
    InterlockedAdd(
        OutCountBuffers[NonUniformResourceIndex(Push.CountBufferBindless)][Push.CountElementIndex],
        1u, Slot);

    GpuIndirectDrawCommand Command;
    Command.IndexCount = Instance.IndexCount;
    Command.InstanceCount = Instance.CopyCount;
    Command.FirstIndex = Instance.FirstIndex;
    Command.VertexOffset = Instance.BaseVertex;
    Command.FirstInstance = InstanceIndex;

    OutIndirectBuffers[NonUniformResourceIndex(Push.IndirectBufferBindless)]
                      [Push.IndirectBaseOffset + Slot] = Command;
}
