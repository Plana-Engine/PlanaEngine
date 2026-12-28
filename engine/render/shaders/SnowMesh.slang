import PbrCommon;
import SceneBindings;
#include "WeatherSurface.slang"

// Lays the snow around the camera over the terrain and presses the marks into it.
static const uint GroupSize = 64u;
static const uint VerticesPerSide = SnowGridCells + 1u;

struct SnowMeshBindings {
    // Not from `Scene`, which also holds the vertices that are written here.
    StructuredBuffer<GpuSceneGlobals> Globals;
    Texture2D<float2> TerrainHeights; // in meters, and how well snow lies there
    RWStructuredBuffer<GpuMeshVertex> Vertex;
    RWStructuredBuffer<GpuDeformedVertex> DeformedVertex;
};
[[vk::binding(0, 3)]] ParameterBlock<SnowMeshBindings> Pass;

[[vk::push_constant]] ConstantBuffer<SnowMeshPushConstants> Push;

float2 LoadSample(int2 Sample) {
    return Pass.TerrainHeights.Load(int3(clamp(Sample, int2(0, 0), int2(Push.SampleCounts) - 1), 0));
}

float LoadHeight(int2 Sample) {
    return LoadSample(Sample).x;
}

// As `Terrain::corner_normal`.
float3 LoadNormal(int2 Sample) {
    const float2 Climb = float2(LoadHeight(Sample + int2(1, 0)) - LoadHeight(Sample - int2(1, 0)),
                                LoadHeight(Sample + int2(0, 1)) - LoadHeight(Sample - int2(0, 1)));
    return normalize(float3(-Climb.x, 2.0 * Push.TerrainCellM, -Climb.y));
}

struct TerrainPoint {
    float HeightM;
    float SnowHold;
    float3 Normal;
    bool IsBeside;
};

// The same two triangles per cell that are drawn, as `Terrain::sample`.
TerrainPoint SampleTerrain(float2 XzM) {
    const float2 Size = float2(Push.SampleCounts - 1u);
    const float2 At = XzM / Push.TerrainCellM + Size * 0.5;
    const float2 Cell = clamp(floor(At), float2(0.0, 0.0), Size - 1.0);
    const float2 F = saturate(At - Cell);
    const int2 Corner = int2(Cell);
    const int2 Side = Corner + (F.x > F.y ? int2(1, 0) : int2(0, 1));
    const float3 Weights = float3(1.0 - max(F.x, F.y), abs(F.x - F.y), min(F.x, F.y));
    TerrainPoint Out;
    const float2 Mixed =
        Weights.x * LoadSample(Corner) + Weights.y * LoadSample(Side) + Weights.z * LoadSample(Corner + 1);
    Out.HeightM = Mixed.x;
    Out.SnowHold = Mixed.y;
    Out.Normal = normalize(Weights.x * LoadNormal(Corner) + Weights.y * LoadNormal(Side) +
                           Weights.z * LoadNormal(Corner + 1));
    Out.IsBeside = any(At < 0.0) || any(At > Size);
    return Out;
}

struct SnowPoint {
    float3 Position;
    float3 Normal;
};

float FullnessAt(GpuSceneGlobals Globals, float2 XzM, TerrainPoint Ground) {
    const float3 P = mul(Push.TerrainToCamera, float4(XzM.x, Ground.HeightM, XzM.y, 1.0)).xyz;
    const float3 Up = normalize(mul(float3x3(Push.TerrainToCamera), Ground.Normal));
    const float2 WrappedXzM = (P + Globals.PatternOriginAndTime.xyz).xz;
    return SnowFullness(Globals, P, WrappedXzM, Up.y, Ground.SnowHold);
}

SnowPoint SnowAt(GpuSceneGlobals Globals, float2 XzM, float CellM) {
    const TerrainPoint Ground = SampleTerrain(XzM);
    const float3 Position = float3(XzM.x, Ground.HeightM, XzM.y);
    const float3 CameraRelative = mul(Push.TerrainToCamera, float4(Position, 1.0)).xyz;
    // The rim of the grid goes under the ground, where the terrain shows the same snow without its depth.
    static const float RimStart = 0.7;
    static const float HiddenM = -0.06;
    const float ReachM = 0.5 * float(SnowGridCells) * SnowGridCellM * float(1u << (SnowGridLevels - 1u));
    const float2 FromCenter = abs(XzM - Push.GridCenterM) / ReachM;
    const float Rim = Ground.IsBeside ? 1.0 : smoothstep(RimStart, 1.0, max(FromCenter.x, FromCenter.y));
    const float Fullness = FullnessAt(Globals, XzM, Ground);
    const float SnowM = lerp(SnowSurfaceHeightM(Globals, CameraRelative, Fullness, CellM), HiddenM, Rim);
    float3 Normal = Ground.Normal;
    if (Fullness > 0.0 && Fullness < 1.0) {
        const float2 AsideM[2] = { float2(CellM, 0.0), float2(0.0, CellM) };
        float2 Climb;
        [unroll]
        for (uint Axis = 0u; Axis < 2u; ++Axis) {
            const float2 Ahead = XzM + AsideM[Axis];
            const float2 Behind = XzM - AsideM[Axis];
            Climb[Axis] = 0.5 * (FullnessAt(Globals, Ahead, SampleTerrain(Ahead)) -
                                 FullnessAt(Globals, Behind, SampleTerrain(Behind)));
        }
        const float2 Slope = Climb * (Globals.SnowDepthM / CellM);
        Normal = normalize(Normal - float3(Slope.x, 0.0, Slope.y));
    }
    return { Position + float3(0.0, SnowM, 0.0), Normal };
}

[shader("compute")]
[numthreads(GroupSize, 1, 1)]
void ComputeMain(uint3 DispatchThreadId : SV_DispatchThreadID) {
    const uint Vertex = DispatchThreadId.x;
    if (Vertex >= SnowGridLevels * VerticesPerSide * VerticesPerSide) {
        return;
    }
    const GpuSceneGlobals Globals = Pass.Globals[0];
    const uint Level = Vertex / (VerticesPerSide * VerticesPerSide);
    const uint InLevel = Vertex % (VerticesPerSide * VerticesPerSide);
    const int2 Place = int2(InLevel % VerticesPerSide, InLevel / VerticesPerSide);
    const float CellM = SnowGridCellM * float(1u << Level);
    const float2 XzM = Push.GridCenterM + float2(Place - int(SnowGridCells / 2u)) * CellM;

    // On the seam to the next square every other vertex lies in the middle of one of its edges.
    const bool2 IsOnSeam = Place == 0 || Place == int(SnowGridCells);
    const bool HasOuter = Level + 1u < SnowGridLevels;
    const float SeamCellM = HasOuter && any(IsOnSeam) ? 2.0 * CellM : CellM;
    const bool2 IsOdd = (Place & 1) != 0;
    SnowPoint Snow;
    if (HasOuter && ((IsOnSeam.x && IsOdd.y) || (IsOnSeam.y && IsOdd.x))) {
        const float2 Along = IsOnSeam.x ? float2(0.0, CellM) : float2(CellM, 0.0);
        const SnowPoint Before = SnowAt(Globals, XzM - Along, SeamCellM);
        const SnowPoint After = SnowAt(Globals, XzM + Along, SeamCellM);
        Snow.Position = 0.5 * (Before.Position + After.Position);
        Snow.Normal = normalize(Before.Normal + After.Normal);
    } else {
        Snow = SnowAt(Globals, XzM, SeamCellM);
    }

    GpuMeshVertex Mesh;
    Mesh.Position = { Snow.Position.x, Snow.Position.y, Snow.Position.z };
    Mesh.Normal = EncodeOctahedralNormal(Snow.Normal);
    Mesh.Tangent = EncodeOctahedralTangent(float3(1.0, 0.0, 0.0), 1.0);
    Mesh.Uv0 = { XzM.x, XzM.y };
    Pass.Vertex[Push.OutputVertexBase + Vertex] = Mesh;

    GpuDeformedVertex Deformed;
    Deformed.PreviousPosition = Snow.Position;
    Deformed.OutlineNormal = Mesh.Normal;
    Pass.DeformedVertex[Push.DeformedVertexBase + Vertex] = Deformed;
}
