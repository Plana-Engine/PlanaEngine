import GpuTypes;

// Presses the marks of feet and bodies into the map of the ground around the camera. Marks that overlap keep the
// deepest and the highest of each other.
struct GroundMarkStampsBindings {
    StructuredBuffer<GpuGroundMark> Mark;
};
[[vk::binding(0, 3)]] ParameterBlock<GroundMarkStampsBindings> Pass;

struct StampVertex {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 AsideAhead : TEXCOORD0; // in meters from the center
    [[vk::location(1)]] nointerpolation uint Mark : TEXCOORD1;
};

struct StampedTexel {
    float4 Marks : SV_Target0;
    float HeightM : SV_Target1;
};

float RimWidthM(float DepthM) {
    return 0.03 + 0.55 * DepthM;
}

[shader("vertex")]
StampVertex VertexMain(uint VertexId : SV_VertexID, uint InstanceId : SV_VulkanInstanceID) {
    const GpuGroundMark Mark = Pass.Mark[InstanceId];
    const float HalfLengthM = length(Mark.HalfAlongM);
    const float2 Ahead = HalfLengthM > 1e-5 ? Mark.HalfAlongM / HalfLengthM : float2(0.0, -1.0);
    const float2 Aside = float2(-Ahead.y, Ahead.x);
    const float2 Corner = float2((VertexId & 1u) != 0u ? 1.0 : -1.0, VertexId >= 2u ? 1.0 : -1.0);
    const float MarginM = Mark.HalfWidthM + RimWidthM(max(Mark.SnowDepthM, Mark.MudDepthM)) + 3.0 * GroundMarkCellM;
    StampVertex Out;
    Out.AsideAhead = Corner * float2(MarginM, MarginM + HalfLengthM);
    const float2 PlaceM = Mark.CenterM + Aside * Out.AsideAhead.x + Ahead * Out.AsideAhead.y;
    const float2 Uv = PlaceM / (float(GroundMarkCells) * GroundMarkCellM);
    Out.Position = float4(Uv.x * 2.0 - 1.0, 1.0 - Uv.y * 2.0, 0.0, 1.0);
    Out.Mark = InstanceId;
    return Out;
}

float SmoothMin(float A, float B, float Width) {
    const float H = saturate(0.5 + 0.5 * (B - A) / Width);
    return lerp(B, A, H) - Width * H * (1.0 - H);
}

// The distance to the edge of a sole, negative inside. X runs from the inner to the outer side of the foot.
float DistanceToSole(float2 AsideAhead, float HalfLengthM, float HalfWidthM) {
    const float HeelM = length(AsideAhead - float2(0.0, -HalfLengthM + 0.78 * HalfWidthM)) - 0.78 * HalfWidthM;
    const float BallM = length(AsideAhead - float2(-0.04 * HalfWidthM, 0.36 * HalfLengthM)) - 1.02 * HalfWidthM;
    const float ToesM = length(AsideAhead - float2(-0.16 * HalfWidthM, HalfLengthM - 0.72 * HalfWidthM)) -
        0.72 * HalfWidthM;
    const float2 Arch = AsideAhead - float2(0.12 * HalfWidthM, -0.2 * HalfLengthM);
    const float ArchM = max(abs(Arch.x) - 0.56 * HalfWidthM, abs(Arch.y) - 0.5 * HalfLengthM);
    return SmoothMin(SmoothMin(HeelM, ArchM, 0.02), SmoothMin(BallM, ToesM, 0.03), 0.02);
}

// Pressed (x) and heaped up beside it (y).
float2 Profile(float DepthM, float FromEdgeM, float WallM, float RimShare) {
    const float Pressed = DepthM * (1.0 - smoothstep(-WallM, 0.4 * WallM, FromEdgeM));
    const float RimM = RimWidthM(DepthM);
    const float Along = saturate((FromEdgeM + 0.2 * RimM) / (1.2 * RimM));
    const float Rim = RimShare * DepthM * 6.75 * Along * (1.0 - Along) * (1.0 - Along);
    return float2(Pressed, FromEdgeM > -0.2 * RimM ? Rim : 0.0);
}

[shader("fragment")]
StampedTexel FragmentMain(StampVertex Input) {
    const GpuGroundMark Mark = Pass.Mark[Input.Mark];
    const float HalfLengthM = length(Mark.HalfAlongM);
    float2 AsideAhead = Input.AsideAhead;
    float FromEdgeM;
    float Sinks = 1.0;
    float SnowWallM = 0.012 + 0.2 * Mark.SnowDepthM;
    float MudWallM = 0.012 + 0.35 * Mark.MudDepthM;
    if (Mark.Shape == MarkShapeRound) {
        AsideAhead.y -= clamp(AsideAhead.y, -HalfLengthM, HalfLengthM);
        FromEdgeM = length(AsideAhead) - Mark.HalfWidthM;
        // Limbs and bodies are round below.
        SnowWallM = max(SnowWallM, 0.7 * Mark.HalfWidthM);
        MudWallM = max(MudWallM, 0.7 * Mark.HalfWidthM);
    } else {
        AsideAhead.x *= Mark.Shape == MarkShapeLeftFoot ? -1.0 : 1.0;
        FromEdgeM = DistanceToSole(AsideAhead, HalfLengthM, Mark.HalfWidthM);
        // The weight comes down on the heel and leaves over the ball.
        const float FromArch = AsideAhead.y / max(HalfLengthM, 1e-4) + 0.12;
        Sinks = lerp(0.78, 1.0, saturate(3.0 * FromArch * FromArch));
    }
    const float2 Snow = Profile(Mark.SnowDepthM * Sinks, FromEdgeM, SnowWallM, 0.16);
    const float2 Mud = Profile(Mark.MudDepthM * Sinks, FromEdgeM, MudWallM, 0.32);
    StampedTexel Out;
    // Snow that falls later is taken off again when the map is read.
    Out.Marks = float4(Snow + Mark.FallenSnowM * step(1e-5, Snow), Mud);
    Out.HeightM = Mark.HeightM;
    return Out;
}
