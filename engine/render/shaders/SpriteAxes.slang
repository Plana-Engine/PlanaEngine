struct SpriteAxes {
    float3 X;
    float3 Y;
    float3 Center;
    float HalfLength;
};

// The quad a sprite is drawn on. Its light is gathered along the same axes.
SpriteAxes MakeSpriteAxes(GpuParticle Particle, float3 CameraRight, float3 CameraUp) {
    float Radius = Particle.PositionAndSize.w * 0.5;
    float3 Stretch = Particle.StretchAndRotation.xyz;
    SpriteAxes Axes;
    Axes.Center = Particle.PositionAndSize.xyz;
    Axes.HalfLength = Radius;
    if ((Particle.Sprite.w & ParticleFlagFacesEffect) != 0u) {
        float3 Tangent;
        float3 Bitangent;
        AcrossAxis(Stretch, Tangent, Bitangent);
        float CosFlat = cos(Particle.StretchAndRotation.w);
        float SinFlat = sin(Particle.StretchAndRotation.w);
        Axes.X = Tangent * CosFlat + Bitangent * SinFlat;
        Axes.Y = Bitangent * CosFlat - Tangent * SinFlat;
        return Axes;
    }
    float3 ViewDirection = normalize(Axes.Center);
    if ((Particle.Sprite.w & ParticleFlagStanding) != 0u) {
        float Height = length(Stretch);
        Axes.Y = Stretch / max(Height, 1e-6);
        float3 Side = cross(ViewDirection, Axes.Y);
        Axes.X = dot(Side, Side) > 1e-6 ? normalize(Side) : CameraRight;
        Axes.HalfLength = Height * 0.5;
        Axes.Center += Stretch * 0.5;
        return Axes;
    }
    float3 Across = Stretch - ViewDirection * dot(Stretch, ViewDirection);
    float AcrossLength = length(Across);
    if (AcrossLength > Radius * 0.05) {
        Axes.Y = Across / AcrossLength;
        Axes.X = normalize(cross(ViewDirection, Axes.Y));
        Axes.HalfLength = Radius + AcrossLength * 0.5;
        Axes.Center -= Across * 0.5;
        return Axes;
    }
    float CosAngle = cos(Particle.StretchAndRotation.w);
    float SinAngle = sin(Particle.StretchAndRotation.w);
    Axes.X = CameraRight * CosAngle + CameraUp * SinAngle;
    Axes.Y = CameraUp * CosAngle - CameraRight * SinAngle;
    return Axes;
}
