#include "SkyAtmosphere.slang"

uint FroxelIndex(GpuFogParams Fog, uint X, uint Y, uint Z) {
    return (Z * Fog.GridY + Y) * Fog.GridX + X;
}

// Slices are about evenly thick up to `DepthParams.w` meters and thicken in proportion to the distance beyond it.
float SliceToDepth(GpuFogParams Fog, float Slice) {
    return Fog.DepthParams.w * (exp(Slice / float(Fog.GridZ) * Fog.DepthParams.z) - 1.0);
}

float DepthToSlice(GpuFogParams Fog, float Depth) {
    return log(1.0 + max(Depth, 0.0) / Fog.DepthParams.w) / Fog.DepthParams.z * float(Fog.GridZ);
}

float4 SampleFroxels(GpuFogParams Fog, uint BufferBindless, float3 Coordinate) {
    float3 C = Coordinate - 0.5;
    float3 MaxC = float3(float(Fog.GridX - 1u), float(Fog.GridY - 1u), float(Fog.GridZ - 1u));
    C = clamp(C, float3(0.0, 0.0, 0.0), MaxC);
    uint3 I0 = uint3(floor(C));
    uint3 I1 = min(I0 + 1u, uint3(Fog.GridX - 1u, Fog.GridY - 1u, Fog.GridZ - 1u));
    float3 F = C - float3(I0);
    float4 R = float4(0.0, 0.0, 0.0, 0.0);
    [unroll]
    for (uint Corner = 0u; Corner < 8u; ++Corner) {
        uint3 CornerBits = uint3(Corner & 1u, (Corner >> 1u) & 1u, (Corner >> 2u) & 1u);
        uint3 I =
            uint3(CornerBits.x != 0u ? I1.x : I0.x, CornerBits.y != 0u ? I1.y : I0.y, CornerBits.z != 0u ? I1.z : I0.z);
        float3 W3 = float3(CornerBits.x != 0u ? F.x : 1.0 - F.x, CornerBits.y != 0u ? F.y : 1.0 - F.y,
                           CornerBits.z != 0u ? F.z : 1.0 - F.z);
        R += FroxelReadBuffers[NonUniformResourceIndex(BufferBindless)][FroxelIndex(Fog, I.x, I.y, I.z)] *
             (W3.x * W3.y * W3.z);
    }
    return R;
}

float4 SampleIntegratedVolume(GpuFogParams Fog, uint IntegratedBindless, float2 Xy, float Slice) {
    if (Slice < 1.0) {
        float4 First = SampleFroxels(Fog, IntegratedBindless, float3(Xy, 0.5));
        return lerp(float4(0.0, 0.0, 0.0, 1.0), First, Slice);
    }
    return SampleFroxels(Fog, IntegratedBindless, float3(Xy, Slice - 0.5));
}

float4 FogInFrontOf(GpuFogParams Fog, uint IntegratedBindless, float2 PixelPosition, float ViewDepth) {
    float Slice = clamp(DepthToSlice(Fog, ViewDepth), 0.0, float(Fog.GridZ));
    float2 Xy = PixelPosition / float(Fog.TilePixels);
    return 0.25 * (SampleIntegratedVolume(Fog, IntegratedBindless, Xy + float2(0.375, 0.125), Slice) +
                   SampleIntegratedVolume(Fog, IntegratedBindless, Xy + float2(-0.125, 0.375), Slice) +
                   SampleIntegratedVolume(Fog, IntegratedBindless, Xy + float2(-0.375, -0.125), Slice) +
                   SampleIntegratedVolume(Fog, IntegratedBindless, Xy + float2(0.125, -0.375), Slice));
}

// Straight ahead is -Z of the camera, one meter deep.
float3 WorldRayAt(GpuSceneGlobals Globals, float2 PixelPosition) {
    const float2 Uv = PixelPosition * Globals.ViewportSizeAndInverse.zw;
    const float2 Slope = float2(Globals.CameraParams.z * Globals.CameraParams.w, Globals.CameraParams.z);
    const float3 Ray = float3((Uv.x * 2.0 - 1.0) * Slope.x, (1.0 - Uv.y * 2.0) * Slope.y, -1.0);
    return mul(transpose(float3x3(Globals.CameraRelativeView)), Ray);
}

float4 AirInFrontOf(GpuSceneGlobals Globals, float2 PixelPosition, float ViewDepth) {
    if (Globals.AirTableBindless == 0xFFFFFFFFu) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    const float3 Ray = WorldRayAt(Globals, PixelPosition);
    const float DistancePerDepth = length(Ray);
    float4 Air = SampleAirTable(Globals.AirTableBindless, Globals.CameraRadiusKm, Ray / DistancePerDepth,
                                normalize(Globals.DirectionToSunAndIntensity.xyz),
                                ViewDepth * DistancePerDepth * 0.001);
    const float ThroughClouds = lerp(1.0, Globals.CloudTransmittance, Globals.CloudSunlightAndCover.w);
    Air.rgb *= Globals.SunColorAndIblIntensity.w * ThroughClouds;
    return Air;
}

// The fog is thin air close to the camera, so it lies in front of the air of the far distance.
float4 FogBeforeAir(float4 Fog, float4 Air) {
    return float4(max(Fog.rgb, float3(0.0, 0.0, 0.0)) + saturate(Fog.a) * Air.rgb, saturate(Fog.a) * Air.a);
}

// Light added in front of a surface, and the share of the surface's own light that is left.
float4 FogAndAirInFrontOf(GpuSceneGlobals Globals, float2 PixelPosition, float ViewDepth) {
    float4 Volume = float4(0.0, 0.0, 0.0, 1.0);
    if (Globals.FogParamsBindless != 0xFFFFFFFFu) {
        const GpuFogParams Fog = FogParamsBuffers[NonUniformResourceIndex(Globals.FogParamsBindless)][0];
        Volume = FogInFrontOf(Fog, Globals.FogIntegratedBindless, PixelPosition, ViewDepth);
    }
    return FogBeforeAir(Volume, AirInFrontOf(Globals, PixelPosition, ViewDepth));
}
