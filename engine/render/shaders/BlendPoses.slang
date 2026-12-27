import PbrCommon;

// Blends the bones of every pose between the two ticks the frame lies between.
static const uint GroupSize = 64u;

[[vk::binding(1, 0)]] StructuredBuffer<float4x4> TickPaletteBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<float4x4> BonePaletteBuffers[];

[[vk::push_constant]] ConstantBuffer<BlendPosesPushConstants> Push;

[shader("compute")]
[numthreads(GroupSize, 1, 1)]
void ComputeMain(uint3 DispatchThreadId : SV_DispatchThreadID) {
    const uint Index = DispatchThreadId.x;
    if (Index >= Push.MatrixCount) {
        return;
    }
    const float4x4 From = TickPaletteBuffers[Push.FromBufferBindless][Index];
    const float4x4 To = TickPaletteBuffers[Push.ToBufferBindless][Index];
    BonePaletteBuffers[Push.OutputBufferBindless][Push.OutputBase + Index] = From + (To - From) * Push.Alpha;
}
