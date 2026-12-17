// EXPERIMENT (character indirect occlusion comparison, not for merge): skins one skinned instance's triangles into
// a flat position buffer (three float3 per triangle, mesh-local space) that its bottom-level acceleration structure
// is rebuilt from every frame. One thread per index, so shared vertices are skinned more than once.

import PbrCommon;

struct CharacterSkinPushConstants {
    uint GlobalsBindless;
    uint InstanceBindless;
    uint IndexBindless;
    uint OutputBindless;
    uint InstanceIndex;
    uint IndexCount;
    uint VertexBindless;
    uint Reserved;
};

[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSkinVertex> SkinVertexBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<float4x4> BonePaletteBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> UintBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<float> OutputBuffers[];

[[vk::push_constant]] ConstantBuffer<CharacterSkinPushConstants> Push;

static const uint StaticVertexWords = 12u;

[shader("compute")]
[numthreads(64, 1, 1)]
void SkinMain(uint3 ThreadId : SV_DispatchThreadID) {
    uint Corner = ThreadId.x;
    if (Corner >= Push.IndexCount) {
        return;
    }
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBindless)][0];
    GpuInstanceData Instance = InstanceBuffers[NonUniformResourceIndex(Push.InstanceBindless)][Push.InstanceIndex];
    uint LocalVertex = UintBuffers[NonUniformResourceIndex(Push.IndexBindless)][Instance.FirstIndex + Corner];
    uint Vertex = uint(Instance.BaseVertex) + LocalVertex;
    float3 Position = asfloat(uint3(
        UintBuffers[NonUniformResourceIndex(Push.VertexBindless)][Vertex * StaticVertexWords + 0u],
        UintBuffers[NonUniformResourceIndex(Push.VertexBindless)][Vertex * StaticVertexWords + 1u],
        UintBuffers[NonUniformResourceIndex(Push.VertexBindless)][Vertex * StaticVertexWords + 2u]));

    if (Instance.BoneCount > 0u && Globals.SkinVertexBufferBindless != 0xFFFFFFFFu &&
        Globals.BonePaletteBufferBindless != 0xFFFFFFFFu) {
        GpuSkinVertex SkinVertex =
            SkinVertexBuffers[NonUniformResourceIndex(Globals.SkinVertexBufferBindless)]
                             [Instance.SkinVertexBase + LocalVertex];
        uint4 Joints;
        float4 Weights;
        UnpackSkinVertex(SkinVertex, Joints, Weights);
        uint MaxJoint = Instance.BoneCount - 1u;
        Joints = min(Joints, uint4(MaxJoint, MaxJoint, MaxJoint, MaxJoint));
        uint Base = Instance.BonePaletteOffset;
        uint Palette = Globals.BonePaletteBufferBindless;
        float4 Rest = float4(Position, 1.0);
        Position = mul(BonePaletteBuffers[NonUniformResourceIndex(Palette)][Base + Joints.x], Rest).xyz * Weights.x +
            mul(BonePaletteBuffers[NonUniformResourceIndex(Palette)][Base + Joints.y], Rest).xyz * Weights.y +
            mul(BonePaletteBuffers[NonUniformResourceIndex(Palette)][Base + Joints.z], Rest).xyz * Weights.z +
            mul(BonePaletteBuffers[NonUniformResourceIndex(Palette)][Base + Joints.w], Rest).xyz * Weights.w;
    }
    OutputBuffers[NonUniformResourceIndex(Push.OutputBindless)][Corner * 3u + 0u] = Position.x;
    OutputBuffers[NonUniformResourceIndex(Push.OutputBindless)][Corner * 3u + 1u] = Position.y;
    OutputBuffers[NonUniformResourceIndex(Push.OutputBindless)][Corner * 3u + 2u] = Position.z;
}
