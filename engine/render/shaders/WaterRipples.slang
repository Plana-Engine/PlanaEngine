import GpuTypes;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuWaterContact> BindlessContacts[];

[[vk::push_constant]] ConstantBuffer<WaterRipplesPushConstants> Push;

struct FullscreenOutput {
    float4 Position : SV_Position;
};

[shader("vertex")]
FullscreenOutput VertexMain(uint VertexId : SV_VertexID) {
    FullscreenOutput Out;
    Out.Position = float4(float2((VertexId << 1u) & 2u, VertexId & 2u) * 2.0 - 1.0, 0.0, 1.0);
    return Out;
}

// Height of the surface in meters, how fast it rises, and the flow of the water below it along x and z. Still outside
// the window.
float4 SamplePreviousWater(float2 Cells) {
    const float2 Uv = (Cells + Push.WindowMoveCells) / float(WaterRippleCells);
    if (Push.SourceBindless == InvalidBindlessIndex || any(Uv < 0.0) || any(Uv > 1.0)) {
        return float4(0.0);
    }
    return BindlessTextures[NonUniformResourceIndex(Push.SourceBindless)].SampleLevel(Uv, 0.0);
}

// Waves take the flow they started in along, so the highest wave around says how the water runs here.
float2 FlowOfHighestWave(float2 Cells) {
    float Highest = 0.0;
    float2 Flow = float2(0.0);
    for (int Index = 0; Index < 9; ++Index) {
        const float4 Water = SamplePreviousWater(Cells + float2(Index % 3 - 1, Index / 3 - 1));
        if (abs(Water.r) > Highest) {
            Highest = abs(Water.r);
            Flow = Water.ba;
        }
    }
    return Flow;
}

// How much of a body stands under water at a point, smooth enough at its side for the cells to carry the wave. What
// lies deeper than the body is wide no longer moves the surface.
float ThicknessUnderWater(float3 CenterFromSurface, float2 HalfSize, float2 At) {
    const float2 Aside = (At - CenterFromSurface.xz) / (1.4 * max(HalfSize.x, 2.0 * WaterRippleCellM));
    const float Inside = saturate(1.0 - dot(Aside, Aside));
    return clamp(HalfSize.y - CenterFromSurface.y, 0.0, min(2.0 * HalfSize.y, HalfSize.x)) * Inside * Inside;
}

// How far the water at a point lies below its surroundings, the same in all directions so that rings stay round.
float2 BelowAround(float2 Cells, float2 Water) {
    const float2 Sides = SamplePreviousWater(Cells + float2(1.0, 0.0)).rg +
        SamplePreviousWater(Cells - float2(1.0, 0.0)).rg + SamplePreviousWater(Cells + float2(0.0, 1.0)).rg +
        SamplePreviousWater(Cells - float2(0.0, 1.0)).rg;
    const float2 Corners = SamplePreviousWater(Cells + float2(1.0, 1.0)).rg +
        SamplePreviousWater(Cells - float2(1.0, 1.0)).rg + SamplePreviousWater(Cells + float2(1.0, -1.0)).rg +
        SamplePreviousWater(Cells - float2(1.0, -1.0)).rg;
    return (4.0 * Sides + Corners - 20.0 * Water) / 6.0;
}

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    const float2 At = Input.Position.xy * WaterRippleCellM;
    float2 Flow = FlowOfHighestWave(Input.Position.xy);
    float Pushed = 0.0;
    for (uint Index = Push.FirstContact; Index < Push.FirstContact + Push.ContactCount; ++Index) {
        const GpuWaterContact Contact = BindlessContacts[NonUniformResourceIndex(Push.ContactBufferBindless)][Index];
        const float3 Center = Contact.CenterAndHalfWidth.xyz;
        const float2 HalfSize = float2(Contact.CenterAndHalfWidth.w, Contact.MovedAndHalfHeight.w);
        const float3 Moved = Contact.MovedAndHalfHeight.xyz;
        // The water a body pushes aside comes back where the body was. A body that drops in throws up more than its
        // own size.
        Pushed += (ThicknessUnderWater(Center - Moved, HalfSize, At) - ThicknessUnderWater(Center, HalfSize, At)) *
            (1.0 + abs(Moved.y) / Push.DeltaSec);
        if (distance(At, Center.xz) < 2.0 * HalfSize.x + WaterRippleCellM) {
            Flow = Contact.FlowMps;
        }
    }

    const float2 Upstream = Input.Position.xy - Flow * Push.DeltaSec / WaterRippleCellM;
    const float2 Water = SamplePreviousWater(Upstream).rg;
    const float2 Below = BelowAround(Upstream, Water);
    // Faster than this the waves would cross a cell within one step and grow without end.
    const float CellsPerStep = min(WaterRippleSpeedMps * Push.DeltaSec / WaterRippleCellM, 0.65);
    float Rising = Water.y + CellsPerStep * CellsPerStep * Below.x / Push.DeltaSec +
        WaterRippleSmoothing * Below.y;

    // Waves run out of the window instead of coming back from its edge.
    const float2 FromEdge = min(Input.Position.xy, float(WaterRippleCells) - Input.Position.xy);
    const float Edge = 1.0 - smoothstep(0.0, 24.0, min(FromEdge.x, FromEdge.y));
    Rising *= exp(-Push.DeltaSec * (0.5 + 12.0 * Edge));
    const float Height = Water.x * exp(-Push.DeltaSec * (0.25 + 12.0 * Edge));
    return float4(Height + Rising * Push.DeltaSec + Pushed * WaterContactStrength, Rising, Flow);
}
