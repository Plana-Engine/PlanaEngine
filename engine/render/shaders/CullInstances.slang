import PbrCommon;
import SceneBindings;

struct CullInstancesBindings {
    StructuredBuffer<GpuCullView> Views;
    RWStructuredBuffer<uint> Count;
    RWStructuredBuffer<GpuIndirectDrawCommand> Indirect;
};
[[vk::binding(0, 3)]] ParameterBlock<CullInstancesBindings> Pass;

[[vk::push_constant]] ConstantBuffer<CullPushConstants> Push;

bool IsSphereInFrustum(GpuCullView View, float4 Sphere) {
    [unroll]
    for (int PlaneIndex = 0; PlaneIndex < 6; ++PlaneIndex) {
        float4 Plane = View.FrustumPlanes[PlaneIndex];
        float SignedDistance = dot(Plane.xyz, Sphere.xyz) + Plane.w;
        if (SignedDistance < -Sphere.w) {
            return false;
        }
    }
    return true;
}

// One row of groups for each view.
[shader("compute")]
[numthreads(64, 1, 1)]
void ComputeMain(uint3 DispatchThreadId : SV_DispatchThreadID) {
    uint InstanceIndex = DispatchThreadId.x;
    if (InstanceIndex >= Push.InstanceCount) {
        return;
    }

    const GpuCullView View = Pass.Views[DispatchThreadId.y];
    GpuInstanceData Instance =
        Scene.Instances[InstanceIndex];
    if (Instance.IndexCount == 0u) {
        return;
    }

    const bool ForShadows = (View.FilterFlags & CullFilterShadowCasters) != 0u;
    // Light passes through glass, rain does not.
    const uint CasterFlags = InstanceFlagCastShadow |
                             ((View.FilterFlags & CullFilterStopsRain) != 0u ? 0u : InstanceFlagAlphaBlend);
    if (ForShadows ? (Instance.Flags & CasterFlags) != InstanceFlagCastShadow
                   : (Instance.Flags & InstanceFlagsDrawnOneByOne) != 0u) {
        return;
    }

    // Rain runs through grass to the ground.
    if ((View.FilterFlags & CullFilterStopsRain) != 0u && Instance.FirstCopy != 0xFFFFFFFFu) {
        return;
    }

    if ((View.FilterFlags & CullFilterSingleSided) != 0u && (Instance.Flags & InstanceFlagDoubleSided) != 0u) {
        return;
    }

    if ((View.FilterFlags & CullFilterDoubleSided) != 0u && (Instance.Flags & InstanceFlagDoubleSided) == 0u) {
        return;
    }

    if ((View.FilterFlags & CullFilterOutline) != 0u && (Instance.Flags & InstanceFlagOutline) == 0u) {
        return;
    }

    if ((View.FilterFlags & CullFilterHairStencil) != 0u && (Instance.Flags & InstanceFlagHairStencil) == 0u) {
        return;
    }

    if ((View.FilterFlags & CullFilterStaticOnly) != 0u &&
        (Instance.Flags & (InstanceFlagDeformed | InstanceFlagParticle)) != 0u) {
        return;
    }

    if ((View.FilterFlags & CullFilterToon) != 0u && (Instance.Flags & InstanceFlagToon) == 0u) {
        return;
    }

    if ((View.FilterFlags & CullFilterWithoutToon) != 0u && (Instance.Flags & InstanceFlagToon) != 0u) {
        return;
    }

    if ((View.FilterFlags & CullFilterWithoutLightSources) != 0u && (Instance.Flags & InstanceFlagLightSource) != 0u) {
        return;
    }

    if ((View.FilterFlags & CullFilterDepthOnlyCasters) != 0u &&
        (Instance.Flags & InstanceFlagCasterNeedsFragment) != 0u) {
        return;
    }

    if ((View.FilterFlags & CullFilterFragmentCasters) != 0u &&
        (Instance.Flags & InstanceFlagCasterNeedsFragment) == 0u) {
        return;
    }

    if ((View.FilterFlags & CullFilterAlphaMask) != 0u && (Instance.Flags & InstanceFlagAlphaMask) == 0u) {
        return;
    }

    if ((View.FilterFlags & CullFilterWithoutAlphaMask) != 0u && (Instance.Flags & InstanceFlagAlphaMask) != 0u) {
        return;
    }

    if (Push.CullingEnabled != 0u && !IsSphereInFrustum(View, Instance.BoundingSphere)) {
        return;
    }

    uint Slot = 0u;
    InterlockedAdd(
        Pass.Count[View.CountElementIndex],
        1u, Slot);

    uint2 Triangles = { Instance.FirstIndex, Instance.IndexCount };
    if (View.SunShadowCascade != 0xFFFFFFFFu) {
        Triangles = Instance.SunShadowTriangles[View.SunShadowCascade];
    }
    GpuIndirectDrawCommand Command;
    Command.IndexCount = Triangles.y;
    Command.InstanceCount = Instance.CopyCount;
    Command.FirstIndex = Triangles.x;
    Command.VertexOffset = Instance.BaseVertex;
    Command.FirstInstance = InstanceIndex;

    Pass.Indirect
                      [View.IndirectBaseOffset + Slot] = Command;
}
