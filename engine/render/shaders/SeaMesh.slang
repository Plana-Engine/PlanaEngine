import PbrCommon;

// Puts the grid of the sea around the camera and moves it with the waves. Far from the camera the grid is too wide for
// short waves, so those fade out of the shape and stay only in the slopes that light it.
static const uint GroupSize = 64u;

struct MeshVertex {
    float Position[3];
    float Normal[3];
    float Tangent[4];
    float Uv0[2];
};

[[vk::binding(1, 0)]] RWStructuredBuffer<MeshVertex> MeshVertexBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<GpuDeformedVertex> DeformedVertexBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSeaPoint> SeaPointBuffers[];

[[vk::push_constant]] ConstantBuffer<SeaMeshPushConstants> Push;

struct WaterMove {
    float3 OffsetM;
    float3 VelocityMps;
};

WaterMove SamplePatch(uint Patch, float2 RestM) {
    const float2 At = RestM / Push.PatchSizesM[Patch] * float(SeaPatchCells);
    const float2 Corner = floor(At);
    const float2 Within = At - Corner;
    const float2 Wrapped = Corner - floor(Corner / float(SeaPatchCells)) * float(SeaPatchCells);
    WaterMove Out = { float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0) };
    for (uint Index = 0u; Index < 4u; ++Index) {
        const uint2 Step = uint2(Index & 1u, Index >> 1u);
        const uint2 Cell = (uint2(Wrapped) + Step) % SeaPatchCells;
        const float2 Weights = lerp(1.0 - Within, Within, float2(Step));
        const GpuSeaPoint Point = SeaPointBuffers[Push.PointBufferBindless]
                                                 [(Patch * SeaPatchCells + Cell.y) * SeaPatchCells + Cell.x];
        Out.OffsetM += Weights.x * Weights.y * Point.OffsetM;
        Out.VelocityMps += Weights.x * Weights.y * Point.VelocityMps;
    }
    return Out;
}

[shader("compute")]
[numthreads(GroupSize, 1, 1)]
void ComputeMain(uint3 DispatchThreadId : SV_DispatchThreadID) {
    const uint Vertex = DispatchThreadId.x;
    if (Vertex >= SeaGridCircles * SeaGridSpokes) {
        return;
    }
    const uint Circle = Vertex / SeaGridSpokes;
    const float Angle = float(Vertex % SeaGridSpokes) * (2.0 * 3.14159265 / float(SeaGridSpokes));
    const float2 Direction = float2(cos(Angle), sin(Angle));
    const float Growth = log(Push.LastCircleM / Push.FirstCircleM) / float(SeaGridCircles - 2u);
    const float RadiusM = Circle == 0u ? 0.0 : Push.FirstCircleM * exp(Growth * float(Circle - 1u));
    // Circles end at the edge of the sea.
    const float2 ToEdgeM = (sign(Direction) * Push.HalfExtentsM - Push.GridCenterM) /
        (sign(Direction) * max(abs(Direction), 1e-6));
    const float2 RestM = Push.GridCenterM + Direction * min(RadiusM, max(min(ToEdgeM.x, ToEdgeM.y), 0.0));
    const float SpacingM = RadiusM * max(Growth, 2.0 * 3.14159265 / float(SeaGridSpokes));

    WaterMove Move = { float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0) };
    for (uint Patch = 0u; Patch < SeaPatchCount; ++Patch) {
        const float Shown = 1.0 - smoothstep(1.0 / 24.0, 1.0 / 10.0, SpacingM / Push.PatchSizesM[Patch]);
        if (Shown > 0.0) {
            const WaterMove Waves = SamplePatch(Patch, RestM);
            Move.OffsetM += Shown * Waves.OffsetM;
            Move.VelocityMps += Shown * Waves.VelocityMps;
        }
    }
    const float3 Position = float3(RestM.x, 0.0, RestM.y) + Move.OffsetM;
    const float3 PreviousPosition = Position - Move.VelocityMps * Push.SinceLastFrameSec;

    MeshVertex Mesh;
    Mesh.Position = { Position.x, Position.y, Position.z };
    Mesh.Normal = { 0.0, 1.0, 0.0 };
    Mesh.Tangent = { 1.0, 0.0, 0.0, 1.0 };
    Mesh.Uv0 = { RestM.x, RestM.y };
    MeshVertexBuffers[Push.VertexBufferBindless][Push.OutputVertexBase + Vertex] = Mesh;

    GpuDeformedVertex Deformed;
    Deformed.PreviousPosition = PreviousPosition;
    Deformed.OutlineNormal = EncodeOctahedralNormal(float3(0.0, 1.0, 0.0));
    DeformedVertexBuffers[Push.DeformedVertexBufferBindless][Push.DeformedVertexBase + Vertex] = Deformed;
}
