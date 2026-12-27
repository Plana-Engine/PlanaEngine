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
@binding(0) @group(1) var Depth_0 : texture_2d<f32>;

fn ViewPosition_0( Uv_0 : vec2<f32>,  Raw_0 : f32) -> vec3<f32>
{
    var Ndc_0 : vec2<f32> = Uv_0 * vec2<f32>(2.0f, -2.0f) + vec2<f32>(-1.0f, 1.0f);
    var Distance_0 : f32 = Scene_0.CameraPosition_0.w / max(Raw_0, 1.00000001168609742e-07f);
    return vec3<f32>(Ndc_0.x * Scene_0.Size_0.z * Distance_0, Ndc_0.y * Scene_0.Size_0.w * Distance_0, Distance_0);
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
fn OcclusionFragment( _S1 : pixelInput_0, @builtin(position) Position_0 : vec4<f32>) -> pixelOutput_0
{
    var _S2 : vec2<i32> = vec2<i32>(Position_0.xy);
    var Last_0 : vec2<i32> = vec2<i32>(Scene_0.Size_0.xy) - vec2<i32>(i32(1));
    var _S3 : vec3<i32> = vec3<i32>(_S2, i32(0));
    var Raw_1 : f32 = (textureLoad((Depth_0), ((_S3)).xy, ((_S3)).z).x);
    if(Raw_1 <= 0.0f)
    {
        var _S4 : pixelOutput_0 = pixelOutput_0( vec4<f32>(1.0f) );
        return _S4;
    }
    var Texel_0 : vec2<f32> = vec2<f32>(1.0f) / Scene_0.Size_0.xy;
    var P_0 : vec3<f32> = ViewPosition_0(_S1.Uv_1, Raw_1);
    var _S5 : vec2<f32> = vec2<f32>(Texel_0.x, 0.0f);
    const _S6 : vec2<i32> = vec2<i32>(i32(1), i32(0));
    var _S7 : vec3<i32> = vec3<i32>(min(_S2 + _S6, Last_0), i32(0));
    var Right_0 : vec3<f32> = ViewPosition_0(_S1.Uv_1 + _S5, (textureLoad((Depth_0), ((_S7)).xy, ((_S7)).z).x)) - P_0;
    var _S8 : vec2<i32> = vec2<i32>(i32(0));
    var _S9 : vec3<i32> = vec3<i32>(max(_S2 - _S6, _S8), i32(0));
    var Left_0 : vec3<f32> = P_0 - ViewPosition_0(_S1.Uv_1 - _S5, (textureLoad((Depth_0), ((_S9)).xy, ((_S9)).z).x));
    var _S10 : vec2<f32> = vec2<f32>(0.0f, Texel_0.y);
    const _S11 : vec2<i32> = vec2<i32>(i32(0), i32(1));
    var _S12 : vec3<i32> = vec3<i32>(min(_S2 + _S11, Last_0), i32(0));
    var Down_0 : vec3<f32> = ViewPosition_0(_S1.Uv_1 + _S10, (textureLoad((Depth_0), ((_S12)).xy, ((_S12)).z).x)) - P_0;
    var _S13 : vec3<i32> = vec3<i32>(max(_S2 - _S11, _S8), i32(0));
    var Up_0 : vec3<f32> = P_0 - ViewPosition_0(_S1.Uv_1 - _S10, (textureLoad((Depth_0), ((_S13)).xy, ((_S13)).z).x));
    var Dx_0 : vec3<f32>;
    if((abs(Right_0.z)) < (abs(Left_0.z)))
    {
        Dx_0 = Right_0;
    }
    else
    {
        Dx_0 = Left_0;
    }
    var Dy_0 : vec3<f32>;
    if((abs(Down_0.z)) < (abs(Up_0.z)))
    {
        Dy_0 = Down_0;
    }
    else
    {
        Dy_0 = Up_0;
    }
    var _S14 : vec3<f32> = normalize(cross(Dx_0, Dy_0));
    var _S15 : f32 = P_0.z;
    var _S16 : f32 = 0.80000001192092896f / (_S15 * Scene_0.Size_0.w) * 0.5f;
    var _S17 : f32 = f32((((_S2.x) & (i32(3)))) * i32(4) + (((_S2.y) & (i32(3))))) / 16.0f;
    var Tap_0 : u32 = u32(0);
    var Sum_0 : f32 = 0.0f;
    for(;;)
    {
        if(Tap_0 < u32(16))
        {
        }
        else
        {
            break;
        }
        var _S18 : f32 = f32(Tap_0);
        var Turn_0 : f32 = (_S18 + _S17) * 2.3999631404876709f;
        var At_0 : vec2<i32> = clamp(vec2<i32>((_S1.Uv_1 + vec2<f32>(cos(Turn_0) * Scene_0.Size_0.y / Scene_0.Size_0.x, sin(Turn_0)) * vec2<f32>(((_S18 + 0.5f + _S17) / 16.5f)) * vec2<f32>(_S16)) * Scene_0.Size_0.xy), _S8, Last_0);
        var _S19 : vec3<i32> = vec3<i32>(At_0, i32(0));
        var To_0 : vec3<f32> = ViewPosition_0((vec2<f32>(At_0) + vec2<f32>(0.5f)) * Texel_0, (textureLoad((Depth_0), ((_S19)).xy, ((_S19)).z).x)) - P_0;
        var Far_0 : f32 = dot(To_0, To_0);
        var Sum_1 : f32 = Sum_0 + max(dot(To_0, _S14) - 0.00999999977648258f * _S15 * 0.10000000149011612f - 0.00999999977648258f, 0.0f) / sqrt(Far_0 + 0.00009999999747379f) * saturate(1.0f - Far_0 / 0.64000004529953003f);
        Tap_0 = Tap_0 + u32(1);
        Sum_0 = Sum_1;
    }
    var _S20 : pixelOutput_0 = pixelOutput_0( vec4<f32>(saturate(1.0f - Sum_0 / 16.0f * 2.20000004768371582f)) );
    return _S20;
}

