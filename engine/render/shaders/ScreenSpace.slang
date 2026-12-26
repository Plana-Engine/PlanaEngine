// The fullscreen triangle and the positions that a pass reads from the depth prepass, in screen view space: the
// camera's view space with +Z forward, so Z is the depth. The including file declares BindlessTextures and a Push with
// DepthBindless and the shape of the view.
struct FullscreenOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Uv : TEXCOORD0;
};

[shader("vertex")]
FullscreenOutput VertexMain(uint VertexId : SV_VertexID) {
    FullscreenOutput Out;
    Out.Uv = float2((VertexId << 1u) & 2u, VertexId & 2u);
    Out.Position = float4(Out.Uv * 2.0 - 1.0, 0.0, 1.0);
    return Out;
}

float SampleDeviceDepth(float2 Uv) {
    return BindlessTextures[NonUniformResourceIndex(Push.DepthBindless)].SampleLevel(Uv, 0.0).r;
}

float2 HalfExtentAt(float ViewZ) {
    return float2(Push.HalfSlopeX, Push.HalfSlopeY) * ViewZ + float2(Push.HalfOffsetX, Push.HalfOffsetY);
}

float3 TowardEye(float3 P) {
    return (Push.Orthographic != 0u) ? float3(0.0, 0.0, -1.0) : normalize(-P);
}

float ViewDepthFromDevice(float DeviceDepth) {
    return LinearizeViewDepth(DeviceDepth, Push.NearPlane, Push.FarPlane, Push.Orthographic != 0u);
}

float3 ScreenViewFromUv(float2 Uv, float ViewZ) {
    float2 Ndc = float2(Uv.x * 2.0 - 1.0, 1.0 - Uv.y * 2.0) - Push.JitterNdc;
    return float3(Ndc * HalfExtentAt(ViewZ), ViewZ);
}

float2 UvFromScreenView(float3 P) {
    float2 Ndc = P.xy / HalfExtentAt(P.z) + Push.JitterNdc;
    return float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5);
}

float3 LoadScreenView(float2 Uv) {
    return ScreenViewFromUv(Uv, ViewDepthFromDevice(SampleDeviceDepth(Uv)));
}

// The normal of the triangle in the depth image. DepthInverseResolution is the size of one of its pixels.
float3 ReconstructScreenViewNormal(float2 Uv, float3 P, float2 DepthInverseResolution) {
    float2 Px = float2(DepthInverseResolution.x, 0.0);
    float2 Py = float2(0.0, DepthInverseResolution.y);
    float3 Left = LoadScreenView(Uv - Px);
    float3 Right = LoadScreenView(Uv + Px);
    float3 Up = LoadScreenView(Uv - Py);
    float3 Down = LoadScreenView(Uv + Py);
    // Outside the picture the depth of the pixel itself repeats, which would pass for a surface that faces the camera.
    const bool HasRight = Uv.x + Px.x < 1.0;
    const bool HasLeft = Uv.x > Px.x;
    const bool HasDown = Uv.y + Py.y < 1.0;
    const bool HasUp = Uv.y > Py.y;
    const bool TakesRight = HasRight && (!HasLeft || abs(Right.z - P.z) < abs(P.z - Left.z));
    const bool TakesDown = HasDown && (!HasUp || abs(Down.z - P.z) < abs(P.z - Up.z));
    float3 Dx = TakesRight ? (Right - P) : (P - Left);
    float3 DyDown = TakesDown ? (Down - P) : (P - Up);
    float3 N = cross(DyDown, Dx);
    float LengthSquared = dot(N, N);
    if (LengthSquared < 1e-20) {
        return TowardEye(P);
    }
    N *= rsqrt(LengthSquared);
    return (dot(N, P) > 0.0) ? -N : N;
}

float3 CameraRelativeFromScreenView(GpuSceneGlobals Globals, float3 P) {
    return mul(float4(P.x, P.y, -P.z, 0.0), Globals.CameraRelativeView).xyz;
}

float InterleavedGradientNoise(float2 Pixel) {
    return frac(52.9829189 * frac(dot(Pixel, float2(0.06711056, 0.00583715))));
}
