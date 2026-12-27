import PbrCommon;

// Blends the bones of every pose between the two ticks the frame lies between.
static const uint GroupSize = 64u;

struct BlendPosesBindings {
    StructuredBuffer<float4x4> From;
    StructuredBuffer<float4x4> To;
    RWStructuredBuffer<float4x4> Output;
};
[[vk::binding(0, 3)]] ParameterBlock<BlendPosesBindings> Pass;

[[vk::push_constant]] ConstantBuffer<BlendPosesPushConstants> Push;

[shader("compute")]
[numthreads(GroupSize, 1, 1)]
void ComputeMain(uint3 DispatchThreadId : SV_DispatchThreadID) {
    const uint Index = DispatchThreadId.x;
    if (Index >= Push.MatrixCount) {
        return;
    }
    const float4x4 From = Pass.From[Index];
    const float4x4 To = Pass.To[Index];
    Pass.Output[Push.OutputBase + Index] = From + (To - From) * Push.Alpha;
}
