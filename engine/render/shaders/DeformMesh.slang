import PbrCommon;

// Applies morph targets and bones to one submesh per job and writes the result as ordinary vertices, so every later
// pass and ray reads a character like any other mesh.
static const uint DeformGroupSize = 64u;

struct MeshVertex {
    float Position[3];
    float Normal[3];
    float Tangent[4];
    float Uv0[2];
};

struct SkinVertex {
    uint Joints01;
    uint Joints23;
    uint Weights01;
    uint Weights23;
};

struct MorphDeltaVertex {
    float3 DeltaPosition;
    float Pad0;
    float3 DeltaNormal;
    float Pad1;
};

[[vk::binding(1, 0)]] RWStructuredBuffer<MeshVertex> MeshVertexBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<GpuDeformedVertex> DeformedVertexBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuExtraVertex> ExtraVertexBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<SkinVertex> SkinVertexBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<float4x4> BonePaletteBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<MorphDeltaVertex> MorphDeltaBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuActiveMorphChannel> ActiveMorphBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuDeformJob> DeformJobBuffers[];

[[vk::push_constant]] ConstantBuffer<DeformPushConstants> Push;

float4x4 BlendBones(GpuDeformJob Job, uint PaletteOffset, uint4 Joints, float4 Weights) {
    const uint4 Bones = PaletteOffset + min(Joints, Job.BoneCount - 1u);
    return BonePaletteBuffers[Push.BonePaletteBufferBindless][Bones.x] * Weights.x +
           BonePaletteBuffers[Push.BonePaletteBufferBindless][Bones.y] * Weights.y +
           BonePaletteBuffers[Push.BonePaletteBufferBindless][Bones.z] * Weights.z +
           BonePaletteBuffers[Push.BonePaletteBufferBindless][Bones.w] * Weights.w;
}

float3 NormalizeOrZero(float3 Value) {
    return dot(Value, Value) > 1e-12 ? normalize(Value) : float3(0.0, 0.0, 0.0);
}

[shader("compute")]
[numthreads(DeformGroupSize, 1, 1)]
void ComputeMain(uint3 DispatchThreadId : SV_DispatchThreadID) {
    const uint Vertex = DispatchThreadId.x;
    const GpuDeformJob Job = DeformJobBuffers[Push.JobBufferBindless][Push.FirstJob + DispatchThreadId.y];
    if (Vertex >= Job.VertexCount) {
        return;
    }
    MeshVertex Mesh = MeshVertexBuffers[Push.VertexBufferBindless][Job.SourceVertexBase + Vertex];
    float3 Position = float3(Mesh.Position[0], Mesh.Position[1], Mesh.Position[2]);
    float3 PreviousPosition = Position;
    float3 Normal = float3(Mesh.Normal[0], Mesh.Normal[1], Mesh.Normal[2]);
    float3 Tangent = float3(Mesh.Tangent[0], Mesh.Tangent[1], Mesh.Tangent[2]);
    float TangentSign = Mesh.Tangent[3];

    if (Job.ActiveMorphCount > 0u) {
        for (uint Index = 0u; Index < Job.ActiveMorphCount; ++Index) {
            const GpuActiveMorphChannel Channel =
                ActiveMorphBuffers[Push.ActiveMorphBufferBindless][Job.ActiveMorphOffset + Index];
            const MorphDeltaVertex Delta =
                MorphDeltaBuffers[Push.MorphDeltaBufferBindless]
                                 [Job.MorphDeltaBase + Channel.TargetIndex * Job.MorphVertexStride + Vertex];
            Position += Delta.DeltaPosition * Channel.Weight;
            PreviousPosition += Delta.DeltaPosition * Channel.PreviousWeight;
            Normal += Delta.DeltaNormal * Channel.Weight;
        }
        Normal = NormalizeOrZero(Normal);
    }

    float3 OutlineNormal = Normal;
    if (Job.HasOutlineNormal != 0u) {
        OutlineNormal =
            DecodeOctahedralNormal(ExtraVertexBuffers[Push.ExtraVertexBufferBindless][Job.ExtraVertexBase + Vertex]
                                       .OutlineNormalOctahedral);
    }

    if (Job.BoneCount > 0u) {
        const SkinVertex Skin = SkinVertexBuffers[Push.SkinVertexBufferBindless][Job.SkinVertexBase + Vertex];
        const uint4 Joints = uint4(Skin.Joints01 & 0xFFFFu, Skin.Joints01 >> 16u, Skin.Joints23 & 0xFFFFu,
                                   Skin.Joints23 >> 16u);
        const float4 Weights = float4(uint4(Skin.Weights01 & 0xFFFFu, Skin.Weights01 >> 16u, Skin.Weights23 & 0xFFFFu,
                                            Skin.Weights23 >> 16u)) / 65535.0;

        const float4x4 Bone = BlendBones(Job, Job.BonePaletteOffset, Joints, Weights);
        const float4x4 PreviousBone = BlendBones(Job, Job.PreviousBonePaletteOffset, Joints, Weights);
        Position = mul(Bone, float4(Position, 1.0)).xyz;
        PreviousPosition = mul(PreviousBone, float4(PreviousPosition, 1.0)).xyz;

        const DirectionTransform BoneDirections = DirectionTransform(Bone);
        Normal = NormalizeOrZero(BoneDirections.TransformNormal(Normal));
        OutlineNormal = NormalizeOrZero(BoneDirections.TransformNormal(OutlineNormal));
        Tangent = NormalizeOrZero(BoneDirections.TransformDirection(Tangent));
        TangentSign *= BoneDirections.MirrorSign;
    }

    Mesh.Position = { Position.x, Position.y, Position.z };
    Mesh.Normal = { Normal.x, Normal.y, Normal.z };
    Mesh.Tangent = { Tangent.x, Tangent.y, Tangent.z, TangentSign };
    MeshVertexBuffers[Push.VertexBufferBindless][Job.OutputVertexBase + Vertex] = Mesh;

    GpuDeformedVertex Deformed;
    Deformed.PreviousPosition = PreviousPosition;
    Deformed.OutlineNormal = EncodeOctahedralNormal(OutlineNormal);
    DeformedVertexBuffers[Push.DeformedVertexBufferBindless][Job.DeformedVertexBase + Vertex] = Deformed;
}
