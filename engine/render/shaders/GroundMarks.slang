// What feet and bodies pressed into snow and mud. The map around the camera holds how deep the snow (x) and the mud (z)
// were pressed, and how high the rims beside the marks stand (y, w). See passes/ground_marks.rs.

// Heights are in meters from the untouched surface, slopes say how they climb along x and z.
struct MarkedGround {
    float SnowDepthM;
    float2 SnowSlope;
    float SnowAo;
    float MudDepthM;
    float MudHeightM;
    float2 MudSlope;
    float MudAo;

    static MarkedGround Untouched() {
        return { 0.0, float2(0.0, 0.0), 1.0, 0.0, 0.0, float2(0.0, 0.0), 1.0 };
    }
};

// A B-spline through the texels, which has no corners where they meet.
float4 SampleMarksSmoothly(float2 Texel, float WidthTexels) {
    const float2 At = Texel - 0.5;
    const float2 Cell = floor(At);
    const float2 F = At - Cell;
    const float2 F2 = F * F;
    const float2 F3 = F2 * F;
    const float2 W0 = (1.0 - 3.0 * F + 3.0 * F2 - F3) / 6.0;
    const float2 W1 = (4.0 - 6.0 * F2 + 3.0 * F3) / 6.0;
    const float2 W3 = F3 / 6.0;
    const float2 Low = W0 + W1;
    const float2 High = 1.0 - Low;
    // Wider taps blur what is smaller than the cells it is drawn on.
    const float2 LowAt = Cell - 0.5 + W1 / Low - WidthTexels;
    const float2 HighAt = Cell + 1.5 + W3 / High + WidthTexels;
    const float TexelUv = 1.0 / float(GroundMarkCells);
    float4 Sum = float4(0.0, 0.0, 0.0, 0.0);
    [unroll]
    for (uint Tap = 0u; Tap < 4u; ++Tap) {
        const bool2 IsHigh = bool2((Tap & 1u) != 0u, (Tap & 2u) != 0u);
        const float2 Uv = (select(IsHigh, HighAt, LowAt) + 0.5) * TexelUv;
        const float2 Weight = select(IsHigh, High, Low);
        Sum += Weight.x * Weight.y * Lighting.GroundMarks.SampleLevel(Lighting.LinearClamp, Uv, 0.0);
    }
    return Sum;
}

// 0 where no mark can be: outside the map, near its edge, or on a floor above or below the marked one.
float MarksReach(GpuSceneGlobals Globals, float3 P) {
    if (Globals.HasGroundMarks == 0u) {
        return 0.0;
    }
    static const float OtherFloorM = 0.6;
    const float WidthM = float(GroundMarkCells) * GroundMarkCellM;
    const float2 Uv = (P.xz - Globals.GroundMarkCorner) / WidthM;
    const float FromEdge = min(min(Uv.x, 1.0 - Uv.x), min(Uv.y, 1.0 - Uv.y));
    if (FromEdge <= 0.0) {
        return 0.0;
    }
    const float HeightM = Lighting.GroundMarkHeights.SampleLevel(Lighting.NearestClamp, Uv, 0.0).r;
    if (abs(P.y - Globals.GroundMarkBaseY - HeightM) > OtherFloorM + Globals.SnowDepthM) {
        return 0.0;
    }
    return saturate(FromEdge * 12.0);
}

// Pressed (x, z) and heaped (y, w), after the snow that fell since then.
float4 LoadMarks(GpuSceneGlobals Globals, float2 Xz, float WidthTexels) {
    const float2 Texel = (Xz - Globals.GroundMarkCorner) / GroundMarkCellM;
    float4 Marks = SampleMarksSmoothly(Texel, WidthTexels);
    Marks.xy = max(Marks.xy - Globals.FallenSnowM * step(1e-5, Marks.xy), 0.0);
    // A rim that somebody stepped on is gone.
    Marks.yw *= 1.0 - smoothstep(0.0, 0.02, Marks.xz);
    return Marks;
}

// The edges of a mark crumble instead of following the sole.
float2 Crumbled(float2 Xz, float2 WrappedXzM, float PixelM) {
    const float Visible = saturate(2.0 - PixelM / 0.03);
    if (Visible <= 0.0) {
        return Xz;
    }
    static const float CrumbM = 0.0625;
    const float2 Shift = float2(GroundNoise(WrappedXzM, CrumbM, 80u), GroundNoise(WrappedXzM, CrumbM, 81u)) - 0.5;
    return Xz + Shift * (0.028 * Visible);
}

float SnowMarkHeightM(GpuSceneGlobals Globals, float3 P, float CellM) {
    const float Reach = MarksReach(Globals, P);
    if (Reach <= 0.0) {
        return 0.0;
    }
    // Blurred to the size of the cells: a wall between two of them would throw shadows with teeth.
    const float StepM = 0.9 * CellM;
    float HeightM = 0.0;
    [unroll]
    for (int Tap = 0; Tap < 9; ++Tap) {
        const int2 Side = int2(Tap % 3, Tap / 3) - 1;
        const float Weight = float((2 - abs(Side.x)) * (2 - abs(Side.y))) / 16.0;
        const float4 Marks = LoadMarks(Globals, P.xz + float2(Side) * StepM, 0.0);
        HeightM += Weight * (Marks.y - Marks.x);
    }
    return Reach * HeightM;
}

MarkedGround EvaluateGroundMarks(GpuSceneGlobals Globals, float3 P, float2 WrappedXzM, float PixelM) {
    MarkedGround Out = MarkedGround::Untouched();
    const float Reach = MarksReach(Globals, P);
    if (Reach <= 0.0) {
        return Out;
    }
    const float WidthTexels = max(0.7 * PixelM / GroundMarkCellM - 1.0, 0.0);
    const float2 Xz = Crumbled(P.xz, WrappedXzM, PixelM);
    const float4 Here = LoadMarks(Globals, Xz, WidthTexels);
    if (!any(Here > 1e-4)) {
        return Out;
    }
    const float StepM = GroundMarkCellM * (0.75 + WidthTexels);
    const float4 East = LoadMarks(Globals, Xz + float2(StepM, 0.0), WidthTexels);
    const float4 West = LoadMarks(Globals, Xz - float2(StepM, 0.0), WidthTexels);
    const float4 South = LoadMarks(Globals, Xz + float2(0.0, StepM), WidthTexels);
    const float4 North = LoadMarks(Globals, Xz - float2(0.0, StepM), WidthTexels);
    const float PerM = Reach / (2.0 * StepM);
    Out.SnowSlope = float2((East.y - East.x) - (West.y - West.x), (South.y - South.x) - (North.y - North.x)) * PerM;
    Out.MudSlope = float2((East.w - East.z) - (West.w - West.z), (South.w - South.z) - (North.w - North.z)) * PerM;

    // Clods of what was pressed and heaped up.
    const float ClodsVisible = saturate(2.0 - 2.0 * PixelM / 0.0625);
    if (ClodsVisible > 0.0) {
        static const float ClodM = 0.0625;
        static const float ClodStepM = 0.012;
        const float Clod = GroundNoise(WrappedXzM, ClodM, 82u);
        const float2 Climb = (float2(GroundNoise(WrappedXzM + float2(ClodStepM, 0.0), ClodM, 82u),
                                     GroundNoise(WrappedXzM + float2(0.0, ClodStepM), ClodM, 82u)) - Clod) / ClodStepM;
        const float2 Loose = saturate((Here.yw + 0.35 * Here.xz) / 0.02) * float2(0.008, 0.006);
        Out.SnowSlope += Climb * (Loose.x * ClodsVisible * Reach);
        Out.MudSlope += Climb * (Loose.y * ClodsVisible * Reach);
    }
    // Walls that lean over would turn their normals under the ground.
    static const float SteepestSnow = 1.8;
    static const float SteepestMud = 0.9;
    Out.SnowSlope *= min(SteepestSnow / max(length(Out.SnowSlope), 1e-4), 1.0);
    Out.MudSlope *= min(SteepestMud / max(length(Out.MudSlope), 1e-4), 1.0);

    // Light reaches the bottom of a deep and narrow mark from less of the sky.
    Out.SnowDepthM = Here.x * Reach;
    Out.SnowAo = 1.0 - 0.45 * saturate(Out.SnowDepthM / 0.12);
    Out.MudDepthM = Here.z * Reach;
    Out.MudHeightM = (Here.w - Here.z) * Reach;
    Out.MudAo = 1.0 - 0.4 * saturate(Out.MudDepthM / 0.08);
    return Out;
}
