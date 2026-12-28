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

struct DeformMeshBindings {
    StructuredBuffer<float4x4> BonePalette;
    StructuredBuffer<GpuDeformJobSet> JobSet;
    StructuredBuffer<GpuDeformJob> Job;
    RWStructuredBuffer<MeshVertex> Vertex;
    StructuredBuffer<GpuActiveMorphChannel> ActiveMorph;
    StructuredBuffer<MorphDeltaVertex> MorphDelta;
    StructuredBuffer<GpuExtraVertex> ExtraVertex;
    StructuredBuffer<SkinVertex> SkinVertex;
    RWStructuredBuffer<GpuDeformedVertex> DeformedVertex;
};
[[vk::binding(0, 3)]] ParameterBlock<DeformMeshBindings> Pass;

[[vk::push_constant]] ConstantBuffer<DeformPushConstants> Push;

float4x4 BlendBones(GpuDeformJob Job, uint PaletteOffset, uint4 Joints, float4 Weights) {
    const uint4 Bones = PaletteOffset + min(Joints, Job.BoneCount - 1u);
    return Pass.BonePalette[Bones.x] * Weights.x +
           Pass.BonePalette[Bones.y] * Weights.y +
           Pass.BonePalette[Bones.z] * Weights.z +
           Pass.BonePalette[Bones.w] * Weights.w;
}

float3 NormalizeOrZero(float3 Value) {
    return dot(Value, Value) > 1e-12 ? normalize(Value) : float3(0.0, 0.0, 0.0);
}

GpuDeformJobSet FindJobSet(uint Group) {
    uint Found = 0u;
    uint End = Push.SetCount;
    while (End - Found > 1u) {
        const uint Middle = (Found + End) / 2u;
        if (Pass.JobSet[Middle].FirstGroup <= Group) {
            Found = Middle;
        } else {
            End = Middle;
        }
    }
    return Pass.JobSet[Found];
}

[shader("compute")]
[numthreads(DeformGroupSize, 1, 1)]
void ComputeMain(uint3 GroupId : SV_GroupID, uint ThreadInGroup : SV_GroupIndex) {
    const uint Group = GroupId.y * DeformGroupsPerRow + GroupId.x;
    if (Group >= Push.GroupCount) {
        return;
    }
    const GpuDeformJobSet JobSet = FindJobSet(Group);
    const uint GroupInSet = Group - JobSet.FirstGroup;
    const uint Vertex = GroupInSet % JobSet.GroupsPerJob * DeformGroupSize + ThreadInGroup;
    const GpuDeformJob Job = Pass.Job[JobSet.FirstJob + GroupInSet / JobSet.GroupsPerJob];
    if (Vertex >= Job.VertexCount) {
        return;
    }
    MeshVertex Mesh = Pass.Vertex[Job.SourceVertexBase + Vertex];
    float3 Position = float3(Mesh.Position[0], Mesh.Position[1], Mesh.Position[2]);
    float3 PreviousPosition = Position;
    float3 Normal = float3(Mesh.Normal[0], Mesh.Normal[1], Mesh.Normal[2]);
    float3 Tangent = float3(Mesh.Tangent[0], Mesh.Tangent[1], Mesh.Tangent[2]);
    float TangentSign = Mesh.Tangent[3];

    if (Job.ActiveMorphCount > 0u) {
        for (uint Index = 0u; Index < Job.ActiveMorphCount; ++Index) {
            const GpuActiveMorphChannel Channel =
                Pass.ActiveMorph[Job.ActiveMorphOffset + Index];
            const MorphDeltaVertex Delta =
                Pass.MorphDelta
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
            DecodeOctahedralNormal(Pass.ExtraVertex[Job.ExtraVertexBase + Vertex]
                                       .OutlineNormalOctahedral);
    }

    if (Job.BoneCount > 0u) {
        const SkinVertex Skin = Pass.SkinVertex[Job.SkinVertexBase + Vertex];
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
    Pass.Vertex[Job.OutputVertexBase + Vertex] = Mesh;

    GpuDeformedVertex Deformed;
    Deformed.PreviousPosition = PreviousPosition;
    Deformed.OutlineNormal = EncodeOctahedralNormal(OutlineNormal);
    Pass.DeformedVertex[Job.DeformedVertexBase + Vertex] = Deformed;
}
