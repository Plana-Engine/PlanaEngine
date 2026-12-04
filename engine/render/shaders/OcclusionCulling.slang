// Two-phase GPU occlusion culling for the main view against a hierarchical depth buffer (depth pyramid).
//
// Early phase: instances in the frustum that were visible last frame (per-instance visibility word) go to the main
//   view slots and are drawn into the depth prepass.
// BuildDepthPyramid: the prepass depth is reduced into a max-depth mip chain stored in one storage buffer (level 0 =
//   half the prepass resolution, each level halves again, rounded up, down to 1 x 1).
// Late phase: every instance in the frustum is tested against that depth pyramid. Visible ones that the early phase
//   did not draw go to the late slots (drawn into the prepass and the forward pass after it); the result becomes next
//   frame's visibility. An object is therefore never missing for a frame: the late phase catches everything that
//   became visible, and only instances hidden behind this frame's depth are skipped.
//
// The test is conservative: the bounding sphere's screen box is padded by a pixel (TAA jitter), its nearest depth is
// compared with the farthest depth over that box, and spheres reaching behind the camera always count as visible.

import PbrCommon;

struct OcclusionCullPushConstants {
    uint ParamsBufferBindless;
    uint InstanceBufferBindless;
    uint IndirectBufferBindless;
    uint CountBufferBindless;
    uint VisibilityBufferBindless;
    uint DepthPyramidBufferBindless;
    uint StatsBufferBindless;
    uint Phase;
};

struct DepthPyramidBuildPushConstants {
    uint SourceDepthBindless;
    uint DepthPyramidBufferBindless;
    uint SourceOffset;
    uint TargetOffset;
    uint2 SourceSize;
    uint2 TargetSize;
    // 0 = read the prepass depth texture, 1 = read the previous depth pyramid level.
    uint Mode;
    uint Reserved0;
    uint Reserved1;
    uint Reserved2;
};

static const uint OcclusionPhaseEarly = 0u;
static const uint OcclusionPhaseLate = 1u;
// Stats buffer words: instances in the frustum hidden by the depth pyramid, and instances the late phase drew.
static const uint OcclusionStatOccluded = 0u;
static const uint OcclusionStatLateDrawn = 1u;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuOcclusionCullParams> ParamsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<GpuIndirectDrawCommand> OutIndirectBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> UintBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<float> FloatBuffers[];

[[vk::push_constant]] ConstantBuffer<OcclusionCullPushConstants> Push;
[[vk::push_constant]] ConstantBuffer<DepthPyramidBuildPushConstants> BuildPush;

[shader("compute")]
[numthreads(8, 8, 1)]
void BuildDepthPyramid(uint3 DispatchThreadId : SV_DispatchThreadID) {
    if (any(DispatchThreadId.xy >= BuildPush.TargetSize)) {
        return;
    }
    float MaxDepth = 0.0;
    [unroll]
    for (uint Y = 0u; Y < 2u; ++Y) {
        [unroll]
        for (uint X = 0u; X < 2u; ++X) {
            uint2 Source = min(DispatchThreadId.xy * 2u + uint2(X, Y), BuildPush.SourceSize - 1u);
            float Depth;
            if (BuildPush.Mode == 0u) {
                float2 Uv = (float2(Source) + 0.5) / float2(BuildPush.SourceSize);
                Depth = BindlessTextures[NonUniformResourceIndex(BuildPush.SourceDepthBindless)].SampleLevel(Uv, 0.0).r;
            } else {
                Depth = FloatBuffers[NonUniformResourceIndex(BuildPush.DepthPyramidBufferBindless)]
                                    [BuildPush.SourceOffset + Source.y * BuildPush.SourceSize.x + Source.x];
            }
            MaxDepth = max(MaxDepth, Depth);
        }
    }
    FloatBuffers[NonUniformResourceIndex(BuildPush.DepthPyramidBufferBindless)]
                [BuildPush.TargetOffset + DispatchThreadId.y * BuildPush.TargetSize.x + DispatchThreadId.x] = MaxDepth;
}

bool IsSphereInFrustum(GpuOcclusionCullParams Params, float4 Sphere) {
    [unroll]
    for (int PlaneIndex = 0; PlaneIndex < 6; ++PlaneIndex) {
        float4 Plane = Params.FrustumPlanes[PlaneIndex];
        if (dot(Plane.xyz, Sphere.xyz) + Plane.w < -Sphere.w) {
            return false;
        }
    }
    return true;
}

uint DepthPyramidLevelOffset(GpuOcclusionCullParams Params, uint Level) {
    return Params.DepthPyramidLevelOffsets[Level >> 2u][Level & 3u];
}

bool IsSphereOccluded(GpuOcclusionCullParams Params, float4 Sphere) {
    if (Params.DepthPyramidLevelCount == 0u) {
        return false;
    }
    float2 MinUv = float2(1.0, 1.0);
    float2 MaxUv = float2(0.0, 0.0);
    float NearestDepth = 1.0;
    [unroll]
    for (uint Corner = 0u; Corner < 8u; ++Corner) {
        float3 Offset = float3((Corner & 1u) != 0u ? 1.0 : -1.0, (Corner & 2u) != 0u ? 1.0 : -1.0,
                               (Corner & 4u) != 0u ? 1.0 : -1.0);
        float4 Clip = mul(Params.ViewProj, float4(Sphere.xyz + Offset * Sphere.w, 1.0));
        if (Clip.w <= 1e-4) {
            return false;
        }
        float3 Ndc = Clip.xyz / Clip.w;
        float2 Uv = float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5);
        MinUv = min(MinUv, Uv);
        MaxUv = max(MaxUv, Uv);
        NearestDepth = min(NearestDepth, Ndc.z);
    }
    if (NearestDepth <= 0.0) {
        return false;
    }

    // Screen box in prepass pixels, padded by one pixel for the TAA jitter of the prepass.
    float2 MaxPixel = Params.DepthSize - 1.0;
    float2 MinPx = clamp(saturate(MinUv) * Params.DepthSize - 1.0, float2(0.0, 0.0), MaxPixel);
    float2 MaxPx = clamp(saturate(MaxUv) * Params.DepthSize + 1.0, float2(0.0, 0.0), MaxPixel);
    float ExtentPx = max(MaxPx.x - MinPx.x, MaxPx.y - MinPx.y);
    // A level-L texel covers 2^(L + 1) pixels, so the box spans at most two texels per axis on the level picked.
    uint Level = (ExtentPx <= 2.0) ? 0u : uint(ceil(log2(ExtentPx))) - 1u;
    Level = min(Level, Params.DepthPyramidLevelCount - 1u);
    uint2 LevelSize = (Params.DepthPyramidBaseSize + ((1u << Level) - 1u)) >> Level;
    uint2 First = min(uint2(MinPx) >> (Level + 1u), LevelSize - 1u);
    uint2 Last = min(uint2(MaxPx) >> (Level + 1u), LevelSize - 1u);
    if (any(Last - First > uint2(3u, 3u))) {
        return false;
    }

    uint LevelOffset = DepthPyramidLevelOffset(Params, Level);
    float FarthestDepth = 0.0;
    for (uint Y = First.y; Y <= Last.y; ++Y) {
        for (uint X = First.x; X <= Last.x; ++X) {
            FarthestDepth = max(FarthestDepth, FloatBuffers[NonUniformResourceIndex(Push.DepthPyramidBufferBindless)]
                                                           [LevelOffset + Y * LevelSize.x + X]);
        }
    }
    return NearestDepth > FarthestDepth;
}

void EmitDraw(GpuOcclusionCullParams Params, GpuInstanceData Instance, uint InstanceIndex, uint CountIndex) {
    uint Slot = 0u;
    InterlockedAdd(UintBuffers[NonUniformResourceIndex(Push.CountBufferBindless)][CountIndex], 1u, Slot);
    GpuIndirectDrawCommand Command;
    Command.IndexCount = Instance.IndexCount;
    Command.InstanceCount = 1u;
    Command.FirstIndex = Instance.FirstIndex;
    Command.VertexOffset = Instance.BaseVertex;
    Command.FirstInstance = InstanceIndex;
    OutIndirectBuffers[NonUniformResourceIndex(Push.IndirectBufferBindless)]
                      [CountIndex * Params.IndirectSliceCapacity + Slot] = Command;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CullMain(uint3 DispatchThreadId : SV_DispatchThreadID) {
    GpuOcclusionCullParams Params = ParamsBuffers[NonUniformResourceIndex(Push.ParamsBufferBindless)][0];
    uint InstanceIndex = DispatchThreadId.x;
    if (InstanceIndex >= Params.InstanceCount) {
        return;
    }
    GpuInstanceData Instance = InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][InstanceIndex];
    if (Instance.IndexCount == 0u || (Instance.Flags & InstanceFlagAlphaBlend) != 0u) {
        return;
    }
    bool DoubleSided = (Instance.Flags & InstanceFlagDoubleSided) != 0u;
    bool InFrustum = IsSphereInFrustum(Params, Instance.BoundingSphere);
    bool WasVisible = UintBuffers[NonUniformResourceIndex(Push.VisibilityBufferBindless)][InstanceIndex] != 0u;

    if (Push.Phase == OcclusionPhaseEarly) {
        if (InFrustum && WasVisible) {
            EmitDraw(Params, Instance, InstanceIndex, DoubleSided ? Params.Slots.y : Params.Slots.x);
        }
        return;
    }

    bool Visible = InFrustum && !IsSphereOccluded(Params, Instance.BoundingSphere);
    UintBuffers[NonUniformResourceIndex(Push.VisibilityBufferBindless)][InstanceIndex] = Visible ? 1u : 0u;
    if (InFrustum && !Visible) {
        InterlockedAdd(UintBuffers[NonUniformResourceIndex(Push.StatsBufferBindless)][OcclusionStatOccluded], 1u);
    }
    if (Visible && !WasVisible) {
        EmitDraw(Params, Instance, InstanceIndex, DoubleSided ? Params.Slots.w : Params.Slots.z);
        InterlockedAdd(UintBuffers[NonUniformResourceIndex(Push.StatsBufferBindless)][OcclusionStatLateDrawn], 1u);
    }
}
