import PbrCommon;
import SceneBindings;

#include "FogVolume.slang"
#include "LocalLighting.slang"
#include "PointShadows.slang"
#include "SkyLight.slang"
#include "FogBeforeSurface.slang"

static const float2 QuadCorners[6] = {
    float2(-1.0, -1.0), float2(1.0, -1.0), float2(1.0, 1.0),
    float2(-1.0, -1.0), float2(1.0, 1.0), float2(-1.0, 1.0),
};

struct GlowVertexInput {
    [[vk::location(0)]] float4 PositionAndRadius : POSITION;
    [[vk::location(1)]] float3 Radiance : COLOR0;
};

struct GlowVertexOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Corner : TEXCOORD0;
    [[vk::location(1)]] nointerpolation float3 Radiance : COLOR0;
    [[vk::location(2)]] nointerpolation float ViewDepth : TEXCOORD1;
};

[shader("vertex")]
GlowVertexOutput VertexMain(GlowVertexInput Input, uint Vertex : SV_VertexID) {
    const GpuSceneGlobals Globals = Scene.Globals[0];
    const float3 Center = Input.PositionAndRadius.xyz;
    const float Radius = Input.PositionAndRadius.w;
    // Moves the glow out of its lamp, whose far mesh is a little off, at the same place in the picture.
    static const float MeshErrorRatio = 0.001;
    const float Nearer = 1.0 - MeshErrorRatio - Radius / length(Center);

    GlowVertexOutput Out;
    Out.Corner = QuadCorners[Vertex];
    // The rows of the view are the axes of the camera.
    const float4x4 View = Globals.CameraRelativeView;
    const float3 Offset = View[0].xyz * Out.Corner.x + View[1].xyz * Out.Corner.y;
    Out.Position = mul(Globals.CameraRelativeViewProj, float4((Center + Offset * Radius) * Nearer, 1.0));
    Out.Radiance = Input.Radiance;
    Out.ViewDepth = -mul(View, float4(Center, 1.0)).z;
    return Out;
}

[shader("fragment")]
float4 FragmentMain(GlowVertexOutput Input) : SV_Target0 {
    const GpuSceneGlobals Globals = Scene.Globals[0];
    const float Inside = saturate(1.0 - dot(Input.Corner, Input.Corner));
    const float Transmittance = FogAndAirInFrontOf(Globals, Input.Position.xy, Input.ViewDepth).a;
    return float4(Input.Radiance * (Inside * Inside * Transmittance), 1.0);
}
