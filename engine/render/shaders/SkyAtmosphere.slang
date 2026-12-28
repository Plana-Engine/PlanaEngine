// The sky of an Earth-like planet (S. Hillaire, "A Scalable and Production Ready Sky and Atmosphere Rendering
// Technique", EGSR 2020). Lengths are kilometers, and light is per unit of sun illuminance above the atmosphere.

static const float MieAnisotropy = 0.8;

struct SkyTextures {
    Texture2D Sky;
    Texture2D Air;
    Texture2D CloudNoise;
    SamplerState Clamp;
    SamplerState Repeat;
};

struct AtmosphereMedium {
    float3 Rayleigh;
    float Mie;
    float3 Extinction;
};

AtmosphereMedium AtmosphereMediumAt(float HeightKm, float HazeScale) {
    AtmosphereMedium Medium;
    const float MieDensity = HazeScale * exp(-HeightKm / MieHeightKm);
    const float Ozone = max(0.0, 1.0 - abs(HeightKm - OzoneCenterKm) / OzoneHalfWidthKm);
    Medium.Rayleigh = RayleighScatteringPerKm() * exp(-HeightKm / RayleighHeightKm);
    Medium.Mie = MieScatteringPerKm * MieDensity;
    Medium.Extinction = Medium.Rayleigh + MieExtinctionPerKm * MieDensity + OzoneAbsorptionPerKm() * Ozone;
    return Medium;
}

// The distance to a sphere around the planet's center for a ray from a radius, or -1 when the ray misses it.
float DistanceToSphereKm(float RadiusKm, float CosZenith, float SphereKm) {
    const float Discriminant = RadiusKm * RadiusKm * (CosZenith * CosZenith - 1.0) + SphereKm * SphereKm;
    if (Discriminant < 0.0) {
        return -1.0;
    }
    const float Root = sqrt(Discriminant);
    const float Near = -RadiusKm * CosZenith - Root;
    const float Far = -RadiusKm * CosZenith + Root;
    return (Near >= 0.0) ? Near : Far;
}

// The table's mapping keeps most of its rows near the horizon (E. Bruneton and F. Neyret, 2008).
float2 TransmittanceUv(float RadiusKm, float CosZenith) {
    const float H = sqrt(AtmosphereRadiusKm * AtmosphereRadiusKm - GroundRadiusKm * GroundRadiusKm);
    const float Rho = sqrt(max(RadiusKm * RadiusKm - GroundRadiusKm * GroundRadiusKm, 0.0));
    const float Distance = max(DistanceToSphereKm(RadiusKm, CosZenith, AtmosphereRadiusKm), 0.0);
    const float Shortest = AtmosphereRadiusKm - RadiusKm;
    return float2((Distance - Shortest) / (Rho + H - Shortest), Rho / H);
}

void TransmittanceRay(float2 Uv, out float RadiusKm, out float CosZenith) {
    const float H = sqrt(AtmosphereRadiusKm * AtmosphereRadiusKm - GroundRadiusKm * GroundRadiusKm);
    const float Rho = H * Uv.y;
    RadiusKm = sqrt(Rho * Rho + GroundRadiusKm * GroundRadiusKm);
    const float Shortest = AtmosphereRadiusKm - RadiusKm;
    const float Distance = Shortest + Uv.x * (Rho + H - Shortest);
    CosZenith = (Distance <= 0.0) ? 1.0 : (H * H - Rho * Rho - Distance * Distance) / (2.0 * RadiusKm * Distance);
    CosZenith = clamp(CosZenith, -1.0, 1.0);
}

float3 IntegrateTransmittance(float RadiusKm, float CosZenith, float HazeScale) {
    const uint StepCount = 40u;
    const float Length = max(DistanceToSphereKm(RadiusKm, CosZenith, AtmosphereRadiusKm), 0.0);
    float3 Depth = float3(0.0, 0.0, 0.0);
    for (uint Step = 0u; Step < StepCount; ++Step) {
        const float T = (float(Step) + 0.5) / float(StepCount) * Length;
        const float Radius = sqrt(RadiusKm * RadiusKm + T * T + 2.0 * RadiusKm * CosZenith * T);
        Depth += AtmosphereMediumAt(Radius - GroundRadiusKm, HazeScale).Extinction;
    }
    return exp(-Depth * Length / float(StepCount));
}

float RayleighPhase(float CosTheta) {
    return 3.0 / (16.0 * Pi) * (1.0 + CosTheta * CosTheta);
}

float MiePhase(float CosTheta) {
    const float G = MieAnisotropy;
    const float K = 3.0 / (8.0 * Pi) * (1.0 - G * G) / (2.0 + G * G);
    return K * (1.0 + CosTheta * CosTheta) / pow(max(1.0 + G * G - 2.0 * G * CosTheta, 1e-4), 1.5);
}

// The table of light that bounced twice or more: sun height to the right, height above the ground upward.
float2 MultiScatteringUv(float RadiusKm, float CosSunZenith) {
    return float2(CosSunZenith * 0.5 + 0.5, (RadiusKm - GroundRadiusKm) / (AtmosphereRadiusKm - GroundRadiusKm));
}

// The angle from straight up to the horizon.
float HorizonZenithAngle(float RadiusKm) {
    return Pi - asin(clamp(GroundRadiusKm / RadiusKm, 0.0, 1.0));
}

// Half of the rows show the sky and half the ground, and both crowd toward the horizon. Columns run from the light's
// side to the far side.
float2 SkyTableUv(float RadiusKm, float3 Direction, float3 LightDirection, float2 TableSize) {
    const float Horizon = HorizonZenithAngle(RadiusKm);
    const float ViewAngle = acos(clamp(Direction.y, -1.0, 1.0));
    float2 Uv;
    if (ViewAngle < Horizon) {
        const float Row = 0.5 * (1.0 - sqrt(1.0 - ViewAngle / Horizon));
        Uv.y = min(Row, 0.5 - 0.5 / TableSize.y);
    } else {
        const float Row = 0.5 + 0.5 * sqrt((ViewAngle - Horizon) / (Pi - Horizon));
        Uv.y = max(Row, 0.5 + 0.5 / TableSize.y);
    }
    const float2 View = Direction.xz;
    const float2 Light = LightDirection.xz;
    const float Lengths = length(View) * length(Light);
    const float CosAzimuth = (Lengths > 1e-5) ? clamp(dot(View, Light) / Lengths, -1.0, 1.0) : 1.0;
    // The first and the last column lie on the ends of the half circle.
    Uv.x = (0.5 + sqrt(0.5 - 0.5 * CosAzimuth) * (TableSize.x - 1.0)) / TableSize.x;
    return Uv;
}

// The direction of a texel of the table, for a light on the +X side.
float3 SkyTableDirection(float RadiusKm, float2 Uv, float2 TableSize) {
    const float Horizon = HorizonZenithAngle(RadiusKm);
    float ViewAngle;
    if (Uv.y < 0.5) {
        const float Row = 1.0 - 2.0 * Uv.y;
        ViewAngle = Horizon * (1.0 - Row * Row);
    } else {
        const float Row = 2.0 * Uv.y - 1.0;
        ViewAngle = Horizon + (Pi - Horizon) * Row * Row;
    }
    const float Column = saturate((Uv.x * TableSize.x - 0.5) / (TableSize.x - 1.0));
    const float CosAzimuth = 1.0 - 2.0 * Column * Column;
    const float SinAzimuth = sqrt(max(1.0 - CosAzimuth * CosAzimuth, 0.0));
    return float3(sin(ViewAngle) * CosAzimuth, cos(ViewAngle), sin(ViewAngle) * SinAzimuth);
}

// The light of the sky from a direction, for SkyTableLight above the atmosphere.
float3 SampleSkyTable(SkyTextures Textures, float RadiusKm, float3 Direction, float3 LightDirection) {
    const float2 Uv =
        SkyTableUv(RadiusKm, Direction, LightDirection, float2(float(SkyTableWidth), float(SkyTableHeight)));
    return Textures.Sky.SampleLevel(Textures.Clamp, Uv, 0.0).rgb;
}

// The light the air adds in front of a place, for SkyTableLight above the atmosphere, and the share it lets through.
float4 SampleAirTable(SkyTextures Textures, float RadiusKm, float3 Direction, float3 LightDirection,
                      float DistanceKm) {
    const float2 Uv =
        SkyTableUv(RadiusKm, Direction, LightDirection, float2(float(AirTableWidth), float(AirTableHeight)));
    const float Slice = sqrt(saturate(DistanceKm / AirTableReachKm)) * float(AirTableSlices);
    const float Nearer = clamp(floor(Slice), 1.0, float(AirTableSlices - 1u));
    const float2 Scale = float2(1.0 / float(AirTableSlices), 1.0);
    const float4 First = Textures.Air.SampleLevel(Textures.Clamp, (Uv + float2(Nearer - 1.0, 0.0)) * Scale, 0.0);
    if (Slice < 1.0) {
        return lerp(float4(0.0, 0.0, 0.0, 1.0), First, Slice * Slice);
    }
    const float4 Second = Textures.Air.SampleLevel(Textures.Clamp, (Uv + float2(Nearer, 0.0)) * Scale, 0.0);
    return lerp(First, Second, Slice - Nearer);
}
