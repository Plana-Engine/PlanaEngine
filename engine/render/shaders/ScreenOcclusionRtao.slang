// EXPERIMENT (character indirect occlusion comparison, not for merge): the screen occlusion pass with ray traced
// occlusion from the characters' real (skinned) triangles added to the AO channel. Rays are cosine distributed
// around the depth-reconstructed normal and test only the character instances of the scene's top-level
// acceleration structure (instance mask 2); the static world stays with GTAO and probe GI.

#include "ScreenOcclusion.slang"

[[vk::binding(4, 0)]] RaytracingAccelerationStructure SceneAccelerationStructure;

static const uint CharacterInstanceMask = 0x02u;

// Per-pixel random rotation (PCG hash) so the few rays of neighboring pixels never share directions: a fixed
// direction set draws one faint hard "shadow" per direction (streaks), random directions leave noise the denoise
// pass and TAA average out.
float2 PixelHash(uint2 Pixel, uint Frame) {
    uint State = Pixel.x * 1973u + Pixel.y * 9277u + Frame * 26699u;
    State = State * 747796405u + 2891336453u;
    uint Word = ((State >> ((State >> 28u) + 4u)) ^ State) * 277803737u;
    Word = (Word >> 22u) ^ Word;
    uint Second = Word * 747796405u + 2891336453u;
    return float2(float(Word & 0xFFFFu), float(Second >> 16u)) / 65536.0;
}

float ComputeRtaoVisibility(float3 P, float3 N, float2 Noise) {
    float4 Row0 = LoadCharacterData(0u);
    float4 Row1 = LoadCharacterData(1u);
    float4 Row2 = LoadCharacterData(2u);
    float RayLength = Row0.w;
    uint RayCount = max(asuint(Row1.w), 1u);
    float3 WorldP = float3(dot(Row0.xyz, P), dot(Row1.xyz, P), dot(Row2.xyz, P));
    float3 WorldN = normalize(float3(dot(Row0.xyz, N), dot(Row1.xyz, N), dot(Row2.xyz, N)));
    float3 Helper = (abs(WorldN.y) < 0.99) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    float3 Tangent = normalize(cross(Helper, WorldN));
    float3 Bitangent = cross(WorldN, Tangent);
    float Bias = 0.01 + P.z * 0.002;

    float Occlusion = 0.0;
    for (uint RayIndex = 0u; RayIndex < RayCount; ++RayIndex) {
        float2 U = frac(Noise + float(RayIndex) * float2(0.7548776662, 0.5698402910));
        float Phi = 2.0 * Pi * U.x;
        float SinTheta = sqrt(U.y);
        float CosTheta = sqrt(1.0 - U.y);
        float3 Direction =
            Tangent * (cos(Phi) * SinTheta) + Bitangent * (sin(Phi) * SinTheta) + WorldN * CosTheta;
        RayDesc Ray;
        Ray.Origin = WorldP + WorldN * Bias;
        Ray.Direction = Direction;
        Ray.TMin = 0.0;
        Ray.TMax = RayLength;
        RayQuery<RAY_FLAG_FORCE_OPAQUE> Query;
        Query.TraceRayInline(SceneAccelerationStructure, RAY_FLAG_FORCE_OPAQUE, CharacterInstanceMask, Ray);
        while (Query.Proceed()) {
        }
        if (Query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
            float T = Query.CommittedRayT() / RayLength;
            Occlusion += 1.0 - T * T;
        }
    }
    return 1.0 - Occlusion / float(RayCount);
}

[shader("fragment")]
float4 OcclusionRtaoMain(FullscreenOutput Input) : SV_Target0 {
    OcclusionSample S = EvaluateOcclusion(Input);
    if (S.Sky) {
        return float4(1.0, 1.0, 0.0, 0.0);
    }
    float2 RayNoise = frac(S.Noise + PixelHash(S.Pixel, Push.NoiseFrame));
    return float4(S.Ao * ComputeRtaoVisibility(S.P, S.N, RayNoise), S.Contact, 0.0, 0.0);
}
