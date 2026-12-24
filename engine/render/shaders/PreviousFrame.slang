// Where a surface was in the last frame, for the passes that blend their result over the frames. The including file
// includes ScreenSpace.slang, and its Push has a CameraOriginDelta.
static const float SameSurfaceDepthShare = 0.1;

bool FindPreviousUv(GpuSceneGlobals Globals, float3 P, out float2 PreviousUv) {
    const float3 Previous = CameraRelativeFromViewPosition(Globals, P) + Push.CameraOriginDelta;
    const float4 Clip = mul(Globals.PreviousUnjitteredViewProj, float4(Previous, 1.0));
    PreviousUv = float2(0.0, 0.0);
    if (Clip.w <= 1e-4) {
        return false;
    }
    const float2 Ndc = Clip.xy / Clip.w;
    PreviousUv = float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5);
    return all(PreviousUv >= float2(0.0, 0.0)) && all(PreviousUv <= float2(1.0, 1.0));
}

bool IsSameSurfaceDepth(float PreviousZ, float ViewZ) {
    return abs(PreviousZ - ViewZ) <= ViewZ * SameSurfaceDepthShare;
}
