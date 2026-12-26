struct _MatrixStorage_float4x4_ColMajorstd140_0
{
    @align(16) data_0 : array<vec4<f32>, i32(4)>,
};

struct Frame_std140_0
{
    @align(16) ViewClip_0 : _MatrixStorage_float4x4_ColMajorstd140_0,
    @align(16) LightClip_0 : _MatrixStorage_float4x4_ColMajorstd140_0,
    @align(16) ClipToView_0 : _MatrixStorage_float4x4_ColMajorstd140_0,
    @align(16) CameraRight_0 : vec4<f32>,
    @align(16) CameraUp_0 : vec4<f32>,
    @align(16) CameraForward_0 : vec4<f32>,
    @align(16) CameraPosition_0 : vec4<f32>,
    @align(16) SunDirection_0 : vec4<f32>,
    @align(16) SunLight_0 : vec4<f32>,
    @align(16) Harmonics_0 : array<vec4<f32>, i32(9)>,
    @align(16) CameraPlanes_0 : array<vec4<f32>, i32(6)>,
    @align(16) LightPlanes_0 : array<vec4<f32>, i32(6)>,
    @align(16) Size_0 : vec4<f32>,
    @align(16) Counts_0 : vec4<f32>,
};

@binding(0) @group(0) var<uniform> Scene_0 : Frame_std140_0;
@binding(0) @group(1) var Hdr_0 : texture_2d<f32>;

@binding(4) @group(0) var ClampSampler_0 : sampler;

fn ToDisplay_0( Color_0 : vec3<f32>) -> vec3<f32>
{
    var X_0 : vec3<f32> = Color_0 * vec3<f32>(Scene_0.SunLight_0.w);
    return pow(saturate(X_0 * (vec3<f32>(2.50999999046325684f) * X_0 + vec3<f32>(0.02999999932944775f)) / (X_0 * (vec3<f32>(2.43000006675720215f) * X_0 + vec3<f32>(0.5899999737739563f)) + vec3<f32>(0.14000000059604645f))), vec3<f32>(0.45454543828964233f));
}

fn HdrAt_0( Uv_0 : vec2<f32>) -> vec3<f32>
{
    return ToDisplay_0((textureSampleLevel((Hdr_0), (ClampSampler_0), (Uv_0), (0.0f))).xyz);
}

struct pixelOutput_0
{
    @location(0) output_0 : vec4<f32>,
};

struct pixelInput_0
{
    @location(0) Uv_1 : vec2<f32>,
};

@fragment
fn OutputFragment( _S1 : pixelInput_0, @builtin(position) Position_0 : vec4<f32>) -> pixelOutput_0
{
    var Texel_0 : vec2<f32> = vec2<f32>(1.0f) / Scene_0.Size_0.xy;
    const Weights_0 : vec3<f32> = vec3<f32>(0.29899999499320984f, 0.58700001239776611f, 0.11400000005960464f);
    var Middle_0 : vec3<f32> = HdrAt_0(_S1.Uv_1);
    var LumaNw_0 : f32 = dot(HdrAt_0(_S1.Uv_1 + vec2<f32>(-0.5f, -0.5f) * Texel_0), Weights_0);
    var LumaNe_0 : f32 = dot(HdrAt_0(_S1.Uv_1 + vec2<f32>(0.5f, -0.5f) * Texel_0), Weights_0);
    var LumaSw_0 : f32 = dot(HdrAt_0(_S1.Uv_1 + vec2<f32>(-0.5f, 0.5f) * Texel_0), Weights_0);
    var LumaSe_0 : f32 = dot(HdrAt_0(_S1.Uv_1 + vec2<f32>(0.5f, 0.5f) * Texel_0), Weights_0);
    var LumaM_0 : f32 = dot(Middle_0, Weights_0);
    var _S2 : f32 = min(LumaM_0, min(min(LumaNw_0, LumaNe_0), min(LumaSw_0, LumaSe_0)));
    var _S3 : f32 = max(LumaM_0, max(max(LumaNw_0, LumaNe_0), max(LumaSw_0, LumaSe_0)));
    if((_S3 - _S2) < (max(0.03999999910593033f, _S3 * 0.07999999821186066f)))
    {
        var _S4 : pixelOutput_0 = pixelOutput_0( vec4<f32>(Middle_0, 1.0f) );
        return _S4;
    }
    var _S5 : f32 = LumaNw_0 + LumaNe_0;
    var _S6 : f32 = LumaSw_0 + LumaSe_0 - _S5;
    var _S7 : f32 = LumaNw_0 + LumaSw_0 - (LumaNe_0 + LumaSe_0);
    var Along_0 : vec2<f32> = clamp(vec2<f32>(_S6, _S7) / vec2<f32>((min(abs(_S6), abs(_S7)) + max((_S5 + LumaSw_0 + LumaSe_0) * 0.02999999932944775f, 0.00779999978840351f))), vec2<f32>(-8.0f), vec2<f32>(8.0f)) * Texel_0;
    var _S8 : vec2<f32> = vec2<f32>(6.0f);
    var _S9 : vec3<f32> = vec3<f32>(0.5f);
    var Near_0 : vec3<f32> = _S9 * (HdrAt_0(_S1.Uv_1 - Along_0 / _S8) + HdrAt_0(_S1.Uv_1 + Along_0 / _S8));
    var _S10 : vec2<f32> = Along_0 * vec2<f32>(0.5f);
    var Wide_0 : vec3<f32> = Near_0 * _S9 + vec3<f32>(0.25f) * (HdrAt_0(_S1.Uv_1 - _S10) + HdrAt_0(_S1.Uv_1 + _S10));
    var LumaWide_0 : f32 = dot(Wide_0, Weights_0);
    var _S11 : bool;
    if(LumaWide_0 < _S2)
    {
        _S11 = true;
    }
    else
    {
        _S11 = LumaWide_0 > _S3;
    }
    var _S12 : vec3<f32>;
    if(_S11)
    {
        _S12 = Near_0;
    }
    else
    {
        _S12 = Wide_0;
    }
    var _S13 : pixelOutput_0 = pixelOutput_0( vec4<f32>(_S12, 1.0f) );
    return _S13;
}

