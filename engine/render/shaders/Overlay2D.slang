import PbrCommon;

static const uint ShapeKindRect = 1u;
static const uint ShapeKindSdfText = 2u;
static const uint ShapeKindVideoRect = 3u;
static const float SdfFieldPerTexel = 1.0 / 16.0;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];

[[vk::push_constant]] ConstantBuffer<OverlayPushConstants> Push;

struct OverlayVertexInput {
    [[vk::location(0)]] float2 Position : POSITION;
    [[vk::location(1)]] float2 Uv : TEXCOORD0;
    [[vk::location(2)]] float4 Color : COLOR0;
};

struct OverlayVertexOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Uv : TEXCOORD0;
    [[vk::location(1)]] float4 Color : COLOR0;
    [[vk::location(2)]] float2 DisplayPosition : TEXCOORD1;
};

[shader("vertex")]
OverlayVertexOutput VertexMain(OverlayVertexInput Input) {
    OverlayVertexOutput Out;
    Out.Position = float4(Input.Position * Push.Scale + Push.Translate, 0.0, 1.0);
    Out.Uv = Input.Uv;
    Out.Color = Input.Color;
    Out.DisplayPosition = Input.Position;
    return Out;
}

float RoundedRectDistance(float2 Offset, float2 HalfSize, float4 Radii) {
    float Radius = Offset.x < 0.0 ? (Offset.y < 0.0 ? Radii.x : Radii.w) : (Offset.y < 0.0 ? Radii.y : Radii.z);
    Radius = clamp(Radius, 0.0, min(HalfSize.x, HalfSize.y));
    const float2 Corner = abs(Offset) - HalfSize + Radius;
    return length(max(Corner, 0.0)) + min(max(Corner.x, Corner.y), 0.0) - Radius;
}

// How much of a pixel lies in the slice a clock hand sweeps from RadialStartRadians, with a one-pixel soft edge.
float RadialCoverage(float2 Offset) {
    const float FullTurn = 2.0 * Pi;
    const float Swept = Push.RadialFraction * FullTurn;
    const float FromTop = atan2(Offset.x, -Offset.y) - Push.RadialStartRadians;
    const float Angle = FromTop - FullTurn * floor(FromTop / FullTurn);
    const float Inside = Angle < Swept ? min(Angle, Swept - Angle) : -min(Angle - Swept, FullTurn - Angle);
    return saturate(0.5 + Inside * length(Offset));
}

float4 ShadeRect(OverlayVertexOutput Input, float4 TextureColor) {
    const float2 HalfSize = Push.RectSize * 0.5;
    const float2 Turned = Input.DisplayPosition - (Push.RectMin + HalfSize);
    const float Cos = cos(Push.RectRotationRadians);
    const float Sin = sin(Push.RectRotationRadians);
    const float2 Offset = float2(Turned.x * Cos + Turned.y * Sin, Turned.y * Cos - Turned.x * Sin);

    float4 Fill = Input.Color;
    if (any(Push.GradientDirection != 0.0)) {
        const float2 Direction = normalize(Push.GradientDirection);
        const float Extent = max(dot(abs(Direction), HalfSize), 1e-4);
        const float Along = saturate(0.5 + 0.5 * dot(Offset, Direction) / Extent);
        Fill = lerp(Input.Color, UnpackRgba8Unorm(Push.GradientEndColorRgba8), Along);
    }
    Fill *= TextureColor;

    const float Distance = RoundedRectDistance(Offset, HalfSize, Push.CornerRadii);
    float4 Color = Fill;
    if (Push.BorderWidth > 0.0) {
        const float InBorder = saturate(0.5 + Distance + Push.BorderWidth);
        Color = lerp(Fill, UnpackRgba8Unorm(Push.BorderColorRgba8), InBorder);
    }
    Color.a *= saturate(0.5 - Distance);
    if (Push.RadialFraction < 1.0) {
        Color.a *= RadialCoverage(Offset);
    }
    return Color;
}

float4 ShadeSdfText(OverlayVertexOutput Input, float Field) {
    float2 AtlasSize;
    BindlessTextures[NonUniformResourceIndex(Push.BindlessTextureIndex)].GetDimensions(AtlasSize.x, AtlasSize.y);
    // Not fwidth(Field): the field is flat along the middle of a thin stroke, which would break the stroke there.
    const float TexelsPerPixel = length(ddx(Input.Uv) * AtlasSize);
    const float FieldPerPixel = max(TexelsPerPixel * SdfFieldPerTexel, 1e-4);
    float4 Color = Input.Color;
    Color.a *= saturate((Field - 0.5) / FieldPerPixel + 0.5 + Push.TextGrowPixels);
    return Color;
}

float4 VideoColor(float Luma, float ChromaBlue, float ChromaRed) {
    const float Brightness = (Luma * 255.0 - 16.0) / 219.0;
    const float BlueDifference = (ChromaBlue * 255.0 - 128.0) / 224.0;
    const float RedDifference = (ChromaRed * 255.0 - 128.0) / 224.0;
    const float3 Rgb = float3(Brightness + 1.5748 * RedDifference,
                              Brightness - 0.1873 * BlueDifference - 0.4681 * RedDifference,
                              Brightness + 1.8556 * BlueDifference);
    return float4(saturate(Rgb), 1.0);
}

[shader("fragment")]
float4 FragmentMain(OverlayVertexOutput Input) : SV_Target0 {
    float4 TextureColor = float4(1.0, 1.0, 1.0, 1.0);
    if (Push.BindlessTextureIndex != 0xFFFFFFFFu) {
        TextureColor = BindlessTextures[NonUniformResourceIndex(Push.BindlessTextureIndex)]
                       .SampleLevel(Input.Uv, 0.0);
    }
    if (Push.ShapeKind == ShapeKindRect) {
        return ShadeRect(Input, TextureColor);
    }
    if (Push.ShapeKind == ShapeKindVideoRect) {
        const float ChromaBlue = BindlessTextures[NonUniformResourceIndex(Push.ChromaBlueTextureIndex)]
                                 .SampleLevel(Input.Uv, 0.0).r;
        const float ChromaRed = BindlessTextures[NonUniformResourceIndex(Push.ChromaRedTextureIndex)]
                                .SampleLevel(Input.Uv, 0.0).r;
        return ShadeRect(Input, VideoColor(TextureColor.r, ChromaBlue, ChromaRed));
    }
    if (Push.ShapeKind == ShapeKindSdfText) {
        return ShadeSdfText(Input, TextureColor.r);
    }
    return Input.Color * TextureColor;
}
