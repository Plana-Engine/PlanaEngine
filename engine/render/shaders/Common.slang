module Common;

public struct DrawPushConstants {
    public float4x4 CameraRelativeMvp;
    public float4 NormalColumn0AndLightX;
    public float4 NormalColumn1AndLightY;
    public float4 NormalColumn2AndLightZ;
    public uint BindlessTextureIndex;
    public uint BindlessBufferIndex;
    public uint TintRgba8;
    public uint Flags;
};

public float4 UnpackRgba8(uint Packed) {
    float R = float((Packed >> 0) & 0xFFu) / 255.0;
    float G = float((Packed >> 8) & 0xFFu) / 255.0;
    float B = float((Packed >> 16) & 0xFFu) / 255.0;
    float A = float((Packed >> 24) & 0xFFu) / 255.0;
    return float4(R, G, B, A);
}

public float2 UnpackUvScale(uint Flags) {
    uint PackedX = (Flags >> 8) & 0xFFFu;
    uint PackedY = (Flags >> 20) & 0xFFFu;
    if (PackedX == 0u && PackedY == 0u) {
        return float2(1.0, 1.0);
    }
    float ScaleX = (PackedX > 0u) ? (float(PackedX) / 16.0) : 1.0;
    float ScaleY = (PackedY > 0u) ? (float(PackedY) / 16.0) : 1.0;
    return float2(ScaleX, ScaleY);
}

public float3 TransformNormal(float3 LocalNormal, DrawPushConstants Push) {
    float3 WorldNormal = LocalNormal.x * Push.NormalColumn0AndLightX.xyz +
                         LocalNormal.y * Push.NormalColumn1AndLightY.xyz +
                         LocalNormal.z * Push.NormalColumn2AndLightZ.xyz;
    return normalize(WorldNormal);
}

public float3 EvaluateLitSurface(float3 WorldNormal, float3 Albedo, float3 LightDirection) {
    float3 N = normalize(WorldNormal);
    float3 L = normalize(LightDirection);
    float NdotL = max(dot(N, L), 0.0);
    float SkyFactor = 0.5 * N.y + 0.5;
    float3 AmbientSky = lerp(float3(0.10, 0.12, 0.18), float3(0.26, 0.30, 0.38), SkyFactor);
    float3 DirectSun = float3(1.00, 0.97, 0.92) * (NdotL * 0.85);
    return saturate(Albedo * (AmbientSky + DirectSun));
}
