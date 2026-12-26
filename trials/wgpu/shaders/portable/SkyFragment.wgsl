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
@binding(5) @group(0) var Environment_0 : texture_2d<f32>;

@binding(4) @group(0) var ClampSampler_0 : sampler;

fn EnvironmentUv_0( D_0 : vec3<f32>) -> vec2<f32>
{
    return vec2<f32>(atan2(D_0.x, - D_0.z) * 0.15915493667125702f + 0.5f, acos(clamp(D_0.y, -1.0f, 1.0f)) * 0.31830990314483643f);
}

struct pixelOutput_0
{
    @location(0) output_0 : vec4<f32>,
};

struct pixelInput_0
{
    @location(0) Uv_0 : vec2<f32>,
};

@fragment
fn SkyFragment( _S1 : pixelInput_0, @builtin(position) Position_0 : vec4<f32>) -> pixelOutput_0
{
    var Ndc_0 : vec2<f32> = _S1.Uv_0 * vec2<f32>(2.0f, -2.0f) + vec2<f32>(-1.0f, 1.0f);
    var D_1 : vec3<f32> = normalize(Scene_0.CameraForward_0.xyz + Scene_0.CameraRight_0.xyz * vec3<f32>(Ndc_0.x) * vec3<f32>(Scene_0.Size_0.z) + Scene_0.CameraUp_0.xyz * vec3<f32>(Ndc_0.y) * vec3<f32>(Scene_0.Size_0.w));
    var _S2 : pixelOutput_0 = pixelOutput_0( vec4<f32>((textureSampleLevel((Environment_0), (ClampSampler_0), (EnvironmentUv_0(D_1)), (0.0f))).xyz + vec3<f32>((smoothstep(0.99996000528335571f, 0.99997997283935547f, dot(D_1, Scene_0.SunDirection_0.xyz)) * 200.0f)), 1.0f) );
    return _S2;
}

