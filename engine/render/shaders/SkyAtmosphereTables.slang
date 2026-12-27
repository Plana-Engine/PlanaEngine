import PbrCommon;
import SceneBindings;

struct SkyAtmosphereTablesBindings {
    SamplerState LinearClamp;
    SamplerState MaterialSampler;
    Texture2D Transmittance;
    Texture2D MultiScattering;
    Texture2D SkyTable;
    Texture2D AirTable;
    Texture2D CloudNoise;
};
[[vk::binding(0, 3)]] ParameterBlock<SkyAtmosphereTablesBindings> Pass;

[[vk::push_constant]] ConstantBuffer<SkyAtmospherePushConstants> Push;
[[vk::push_constant]] ConstantBuffer<SkyCubePushConstants> CubePush;

#include "SkyAtmosphere.slang"
#include "SkyClouds.slang"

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

// The light that reaches a place, 0 in the shadow of the planet.
float3 LightAt(float RadiusKm, float CosLightZenith) {
    if (CosLightZenith < 0.0 && DistanceToSphereKm(RadiusKm, CosLightZenith, GroundRadiusKm) >= 0.0) {
        return float3(0.0, 0.0, 0.0);
    }
    const float2 Uv = TransmittanceUv(RadiusKm, CosLightZenith);
    return SkyTableLight * Pass.Transmittance.SampleLevel(Pass.LinearClamp, Uv, 0.0).rgb;
}

float3 MultiScatteringAt(float RadiusKm, float CosLightZenith) {
    const float2 Uv = MultiScatteringUv(RadiusKm, CosLightZenith);
    return Pass.MultiScattering.SampleLevel(Pass.LinearClamp, Uv, 0.0).rgb;
}

[shader("fragment")]
float4 TransmittanceMain(FullscreenOutput Input) : SV_Target0 {
    float RadiusKm;
    float CosZenith;
    TransmittanceRay(Input.Uv, RadiusKm, CosZenith);
    return float4(IntegrateTransmittance(RadiusKm, CosZenith, Push.HazeScale), 1.0);
}

struct RaySegment {
    float LengthKm;
    bool HitsGround;
};

RaySegment SegmentInAtmosphere(float RadiusKm, float CosZenith) {
    RaySegment Segment;
    const float Ground = (CosZenith < 0.0) ? DistanceToSphereKm(RadiusKm, CosZenith, GroundRadiusKm) : -1.0;
    Segment.HitsGround = Ground >= 0.0;
    Segment.LengthKm =
        Segment.HitsGround ? Ground : max(DistanceToSphereKm(RadiusKm, CosZenith, AtmosphereRadiusKm), 0.0);
    return Segment;
}

// Light from the second bounce in every direction, continued as a geometric series for all later bounces.
[shader("fragment")]
float4 MultiScatteringMain(FullscreenOutput Input) : SV_Target0 {
    const uint DirectionsPerAxis = 8u;
    const uint StepCount = 20u;
    const float CosLight = Input.Uv.x * 2.0 - 1.0;
    const float SinLight = sqrt(max(1.0 - CosLight * CosLight, 0.0));
    const float RadiusKm = lerp(GroundRadiusKm + 0.001, AtmosphereRadiusKm - 0.001, Input.Uv.y);
    float3 SecondBounce = float3(0.0, 0.0, 0.0);
    float3 Returned = float3(0.0, 0.0, 0.0);
    for (uint Index = 0u; Index < DirectionsPerAxis * DirectionsPerAxis; ++Index) {
        const float CosZenith = 1.0 - 2.0 * (float(Index % DirectionsPerAxis) + 0.5) / float(DirectionsPerAxis);
        const float Azimuth = 2.0 * Pi * (float(Index / DirectionsPerAxis) + 0.5) / float(DirectionsPerAxis);
        const float CosToLight =
            CosZenith * CosLight + sqrt(1.0 - CosZenith * CosZenith) * cos(Azimuth) * SinLight;
        const RaySegment Segment = SegmentInAtmosphere(RadiusKm, CosZenith);
        const float StepKm = Segment.LengthKm / float(StepCount);
        float3 Throughput = float3(1.0, 1.0, 1.0);
        for (uint Step = 0u; Step < StepCount; ++Step) {
            const float T = (float(Step) + 0.5) * StepKm;
            const float Radius = sqrt(RadiusKm * RadiusKm + T * T + 2.0 * RadiusKm * CosZenith * T);
            const float CosHere = clamp((RadiusKm * CosLight + T * CosToLight) / Radius, -1.0, 1.0);
            const AtmosphereMedium Medium = AtmosphereMediumAt(Radius - GroundRadiusKm, Push.HazeScale);
            const float3 Scattering = Medium.Rayleigh + Medium.Mie;
            const float3 StepTransmittance = exp(-Medium.Extinction * StepKm);
            const float3 Gathered = Throughput * Scattering * (1.0 - StepTransmittance) / Medium.Extinction;
            SecondBounce += Gathered * LightAt(Radius, CosHere) / (4.0 * Pi);
            Returned += Gathered;
            Throughput *= StepTransmittance;
        }
        if (Segment.HitsGround) {
            const float CosGround = (RadiusKm * CosLight + Segment.LengthKm * CosToLight) / GroundRadiusKm;
            SecondBounce += Throughput * LightAt(GroundRadiusKm, CosGround) * saturate(CosGround) *
                            Push.GroundColor.rgb / Pi;
        }
    }
    const float Share = 1.0 / float(DirectionsPerAxis * DirectionsPerAxis);
    return float4(SecondBounce * Share / (1.0 - Returned * Share), 1.0);
}

// The light that comes along a ray from a camera at RadiusKm, and what is left of the light behind it.
void ScatterAlongRay(float RadiusKm, float3 Direction, float CosLight, float CosToLight, float LengthKm,
                     uint StepCount, out float3 Light, out float3 Throughput) {
    const float Rayleigh = RayleighPhase(CosToLight);
    const float Mie = MiePhase(CosToLight);
    Light = float3(0.0, 0.0, 0.0);
    Throughput = float3(1.0, 1.0, 1.0);
    float From = 0.0;
    for (uint Step = 0u; Step < StepCount; ++Step) {
        // The air is densest near the camera, so the steps grow with the distance.
        const float End = float(Step + 1u) / float(StepCount);
        const float To = End * End * LengthKm;
        const float T = 0.5 * (From + To);
        const float Radius =
            max(sqrt(RadiusKm * RadiusKm + T * T + 2.0 * RadiusKm * Direction.y * T), GroundRadiusKm + 0.001);
        const float CosHere = clamp((RadiusKm * CosLight + T * CosToLight) / Radius, -1.0, 1.0);
        const AtmosphereMedium Medium = AtmosphereMediumAt(Radius - GroundRadiusKm, Push.HazeScale);
        const float3 Source = (Medium.Rayleigh * Rayleigh + Medium.Mie * Mie) * LightAt(Radius, CosHere) +
                              (Medium.Rayleigh + Medium.Mie) * MultiScatteringAt(Radius, CosHere);
        const float3 StepTransmittance = exp(-Medium.Extinction * (To - From));
        Light += Throughput * Source * (1.0 - StepTransmittance) / Medium.Extinction;
        Throughput *= StepTransmittance;
        From = To;
    }
}

// The painted look of the sky, the same in both tables, so that far things still fade into the sky behind them.
float3 ColorFactor(float3 Direction, float CosToLight) {
    const float Height = saturate(Direction.y);
    const float3 Around = lerp(Push.HorizonFactor.rgb, Push.ZenithFactor.rgb, sqrt(Height));
    const float Toward = saturate(0.5 + 0.5 * CosToLight);
    return lerp(Around, Push.TowardSunFactor.rgb, Toward * Toward * Toward * Toward * (1.0 - Height));
}

[shader("fragment")]
float4 SkyTableMain(FullscreenOutput Input) : SV_Target0 {
    const float RadiusKm = Push.CameraRadiusKm;
    const float3 Direction =
        SkyTableDirection(RadiusKm, Input.Uv, float2(float(SkyTableWidth), float(SkyTableHeight)));
    const float CosLight = Push.LightDirection.y;
    const float SinLight = sqrt(max(1.0 - CosLight * CosLight, 0.0));
    const float CosToLight = Direction.y * CosLight + Direction.x * SinLight;
    const RaySegment Segment = SegmentInAtmosphere(RadiusKm, Direction.y);
    float3 Light;
    float3 Throughput;
    ScatterAlongRay(RadiusKm, Direction, CosLight, CosToLight, Segment.LengthKm, 32u, Light, Throughput);
    if (Segment.HitsGround) {
        const float CosGround = (RadiusKm * CosLight + Segment.LengthKm * CosToLight) / GroundRadiusKm;
        Light += Throughput * Push.GroundColor.rgb / Pi *
                 (LightAt(GroundRadiusKm, CosGround) * saturate(CosGround) +
                  Pi * MultiScatteringAt(GroundRadiusKm, CosGround));
    }
    return float4(Light * ColorFactor(Direction, CosToLight), 1.0);
}

[shader("fragment")]
float4 AirTableMain(FullscreenOutput Input) : SV_Target0 {
    const float RadiusKm = Push.CameraRadiusKm;
    const float Column = Input.Uv.x * float(AirTableSlices);
    const uint Slice = min(uint(Column), AirTableSlices - 1u);
    const float3 Direction = SkyTableDirection(RadiusKm, float2(Column - float(Slice), Input.Uv.y),
                                               float2(float(AirTableWidth), float(AirTableHeight)));
    const float CosLight = Push.LightDirection.y;
    const float CosToLight = Direction.y * CosLight + Direction.x * sqrt(max(1.0 - CosLight * CosLight, 0.0));
    const float Reach = float(Slice + 1u) / float(AirTableSlices);
    float3 Light;
    float3 Throughput;
    ScatterAlongRay(RadiusKm, Direction, CosLight, CosToLight, Reach * Reach * AirTableReachKm, 4u + Slice / 2u, Light,
                    Throughput);
    Light *= ColorFactor(Direction, CosToLight);
    return float4(Light, dot(Throughput, float3(1.0, 1.0, 1.0) / 3.0));
}

[shader("fragment")]
float4 SkyCubeMain(FullscreenOutput Input) : SV_Target0 {
    const float3 Direction = CubeFaceUvToDirection(CubePush.FaceIndex, Input.Uv);
    const float PixelAngle = 2.0 * ddx(Input.Uv.x);
    const SkyTextures Textures = {Pass.SkyTable, Pass.AirTable, Pass.CloudNoise, Pass.LinearClamp,
                                  Pass.MaterialSampler};
    const float4 Clouds =
        CloudsBefore(CubePush.Clouds, Textures, CubePush.CameraRadiusKm, Direction,
                     CubePush.LightDirection.xyz, PixelAngle);
    const float3 Sky = SampleSkyTable(Textures, CubePush.CameraRadiusKm, Direction,
                                      CubePush.LightDirection.xyz);
    return float4(Sky * Clouds.a + Clouds.rgb, 1.0);
}

float2 RandomSlope(uint2 Cell, uint Seed) {
    uint Hash = Cell.x * 0x9E3779B1u ^ Cell.y * 0x85EBCA77u ^ Seed * 0xC2B2AE3Du;
    Hash = (Hash ^ (Hash >> 15u)) * 0x2C1B3C6Du;
    Hash = (Hash ^ (Hash >> 12u)) * 0x297A2D39u;
    Hash ^= Hash >> 15u;
    const float Angle = float(Hash & 0xFFFFu) / 65536.0 * 2.0 * Pi;
    return float2(cos(Angle), sin(Angle));
}

// Gradient noise that repeats after Cells.
float RepeatingNoise(float2 Uv, uint Cells, uint Seed) {
    const float2 Place = Uv * float(Cells);
    const uint2 Cell = uint2(Place);
    const float2 Inside = Place - float2(Cell);
    const float2 Blend = Inside * Inside * Inside * (Inside * (Inside * 6.0 - 15.0) + 10.0);
    float Sum = 0.0;
    for (uint Corner = 0u; Corner < 4u; ++Corner) {
        const uint2 Step = uint2(Corner & 1u, Corner >> 1u);
        const float2 Weight = lerp(1.0 - Blend, Blend, float2(Step));
        Sum += Weight.x * Weight.y * dot(RandomSlope((Cell + Step) % Cells, Seed), Inside - float2(Step));
    }
    return Sum;
}

// A smaller mip leaves out the octaves that it cannot show.
[shader("fragment")]
float4 CloudNoiseMain(FullscreenOutput Input) : SV_Target0 {
    const float2 Bend = float2(RepeatingNoise(Input.Uv, 4u, 90u), RepeatingNoise(Input.Uv, 4u, 91u)) * 0.08;
    float Noise = 0.5;
    float Amplitude = 0.42;
    for (uint Octave = 0u; Octave < Push.NoiseOctaves; ++Octave) {
        Noise += Amplitude * RepeatingNoise(frac(Input.Uv + Bend), 6u << Octave, Octave);
        Amplitude *= 0.55;
    }
    return float4(Noise, 0.0, 0.0, 1.0);
}
