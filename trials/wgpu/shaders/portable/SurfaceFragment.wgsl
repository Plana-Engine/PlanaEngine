@binding(6) @group(0) var BaseColors_0 : texture_2d_array<f32>;

@binding(3) @group(0) var SurfaceSampler_0 : sampler;

@binding(7) @group(0) var Normals_0 : texture_2d_array<f32>;

@binding(8) @group(0) var Surfaces_0 : texture_2d_array<f32>;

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
@binding(4) @group(0) var ClampSampler_0 : sampler;

@binding(0) @group(1) var ShadowMap_0 : texture_depth_2d;

@binding(1) @group(1) var ShadowSampler_0 : sampler_comparison;

@binding(2) @group(1) var Occlusion_0 : texture_2d<f32>;

@binding(5) @group(0) var Environment_0 : texture_2d<f32>;

struct Surface_0
{
     Position_0 : vec4<f32>,
     World_0 : vec3<f32>,
     Normal_0 : vec3<f32>,
     Uv_0 : vec2<f32>,
      Material_0 : u32,
      TintAndMetallic_0 : vec2<f32>,
};

fn SampleSurface_0( Material_1 : u32,  Kind_0 : u32,  Uv_1 : vec2<f32>) -> vec4<f32>
{
    if(Kind_0 == u32(0))
    {
        var _S1 : vec3<f32> = vec3<f32>(Uv_1, f32(Material_1));
        return (textureSample((BaseColors_0), (SurfaceSampler_0), ((_S1)).xy, i32(((_S1)).z)));
    }
    if(Kind_0 == u32(1))
    {
        var _S2 : vec3<f32> = vec3<f32>(Uv_1, f32(Material_1));
        return (textureSample((Normals_0), (SurfaceSampler_0), ((_S2)).xy, i32(((_S2)).z)));
    }
    var _S3 : vec3<f32> = vec3<f32>(Uv_1, f32(Material_1));
    return (textureSample((Surfaces_0), (SurfaceSampler_0), ((_S3)).xy, i32(((_S3)).z)));
}

fn rsqrt_0( x_0 : f32) -> f32
{
    return 1.0f / sqrt(x_0);
}

fn SunVisibility_0( World_1 : vec3<f32>,  Normal_1 : vec3<f32>,  Pixel_0 : vec2<f32>) -> f32
{
    var Clip_0 : vec4<f32> = (((vec4<f32>(World_1 + Normal_1 * vec3<f32>(0.05000000074505806f), 1.0f)) * (mat4x4<f32>(Scene_0.LightClip_0.data_0[i32(0)][i32(0)], Scene_0.LightClip_0.data_0[i32(1)][i32(0)], Scene_0.LightClip_0.data_0[i32(2)][i32(0)], Scene_0.LightClip_0.data_0[i32(3)][i32(0)], Scene_0.LightClip_0.data_0[i32(0)][i32(1)], Scene_0.LightClip_0.data_0[i32(1)][i32(1)], Scene_0.LightClip_0.data_0[i32(2)][i32(1)], Scene_0.LightClip_0.data_0[i32(3)][i32(1)], Scene_0.LightClip_0.data_0[i32(0)][i32(2)], Scene_0.LightClip_0.data_0[i32(1)][i32(2)], Scene_0.LightClip_0.data_0[i32(2)][i32(2)], Scene_0.LightClip_0.data_0[i32(3)][i32(2)], Scene_0.LightClip_0.data_0[i32(0)][i32(3)], Scene_0.LightClip_0.data_0[i32(1)][i32(3)], Scene_0.LightClip_0.data_0[i32(2)][i32(3)], Scene_0.LightClip_0.data_0[i32(3)][i32(3)]))));
    var _S4 : vec2<f32> = Clip_0.xy * vec2<f32>(0.5f, -0.5f) + vec2<f32>(0.5f);
    var _S5 : f32 = 1.0f / Scene_0.Counts_0.z;
    var _S6 : f32 = 6.28318548202514648f * fract(52.98291778564453125f * fract(dot(Pixel_0, vec2<f32>(0.06711056083440781f, 0.00583714991807938f))));
    var Tap_0 : u32 = u32(0);
    var Lit_0 : f32 = 0.0f;
    for(;;)
    {
        if(Tap_0 < u32(12))
        {
        }
        else
        {
            break;
        }
        var _S7 : f32 = f32(Tap_0);
        var Turn_0 : f32 = _S6 + _S7 * 2.3999631404876709f;
        var Lit_1 : f32 = Lit_0 + (textureSampleCompareLevel((ShadowMap_0), (ShadowSampler_0), (_S4 + vec2<f32>(cos(Turn_0), sin(Turn_0)) * vec2<f32>(sqrt((_S7 + 0.5f) / 12.0f)) * vec2<f32>(2.5f) * vec2<f32>(_S5)), (Clip_0.z)));
        Tap_0 = Tap_0 + u32(1);
        Lit_0 = Lit_1;
    }
    return Lit_0 / 12.0f;
}

fn EnvironmentUv_0( D_0 : vec3<f32>) -> vec2<f32>
{
    return vec2<f32>(atan2(D_0.x, - D_0.z) * 0.15915493667125702f + 0.5f, acos(clamp(D_0.y, -1.0f, 1.0f)) * 0.31830990314483643f);
}

fn SkyIrradiance_0( N_0 : vec3<f32>) -> vec3<f32>
{
    var _S8 : vec3<f32> = vec3<f32>(0.48860299587249756f);
    var _S9 : f32 = N_0.y;
    var _S10 : vec3<f32> = vec3<f32>(_S9);
    var _S11 : f32 = N_0.z;
    var _S12 : vec3<f32> = vec3<f32>(_S11);
    var _S13 : f32 = N_0.x;
    var _S14 : vec3<f32> = vec3<f32>(_S13);
    var _S15 : vec3<f32> = vec3<f32>(1.09254801273345947f);
    return max(Scene_0.Harmonics_0[i32(0)].xyz * vec3<f32>(0.28209498524665833f) + (Scene_0.Harmonics_0[i32(1)].xyz * _S8 * _S10 + Scene_0.Harmonics_0[i32(2)].xyz * _S8 * _S12) + (Scene_0.Harmonics_0[i32(3)].xyz * _S8 * _S14 + Scene_0.Harmonics_0[i32(4)].xyz * _S15 * _S14 * _S10) + (Scene_0.Harmonics_0[i32(5)].xyz * _S15 * _S10 * _S12 + Scene_0.Harmonics_0[i32(6)].xyz * vec3<f32>(0.31539198756217957f) * vec3<f32>((3.0f * _S11 * _S11 - 1.0f))) + Scene_0.Harmonics_0[i32(7)].xyz * _S15 * _S14 * _S12 + Scene_0.Harmonics_0[i32(8)].xyz * vec3<f32>(0.54627400636672974f) * vec3<f32>((_S13 * _S13 - _S9 * _S9)), vec3<f32>(0.0f));
}

fn ShadeSurface_0( In_0 : Surface_0) -> vec4<f32>
{
    var BaseColor_0 : vec3<f32> = SampleSurface_0(In_0.Material_0, u32(0), In_0.Uv_0).xyz * vec3<f32>(In_0.TintAndMetallic_0.x);
    var _S16 : vec3<f32> = vec3<f32>(1.0f);
    var Mapped_0 : vec3<f32> = SampleSurface_0(In_0.Material_0, u32(1), In_0.Uv_0).xyz * vec3<f32>(2.0f) - _S16;
    var Packed_0 : vec3<f32> = SampleSurface_0(In_0.Material_0, u32(2), In_0.Uv_0).xyz;
    var Roughness_0 : f32 = clamp(Packed_0.y, 0.07999999821186066f, 1.0f);
    var Metallic_0 : f32 = Packed_0.z * In_0.TintAndMetallic_0.y;
    var Geometric_0 : vec3<f32> = normalize(In_0.Normal_0);
    var DxUv_0 : vec2<f32> = dpdx(In_0.Uv_0);
    var DyUv_0 : vec2<f32> = (vec2<f32>(0) - dpdy(In_0.Uv_0));
    var DyPerp_0 : vec3<f32> = cross((vec3<f32>(0) - dpdy(In_0.World_0)), Geometric_0);
    var DxPerp_0 : vec3<f32> = cross(Geometric_0, dpdx(In_0.World_0));
    var T_0 : vec3<f32> = DyPerp_0 * vec3<f32>(DxUv_0.x) + DxPerp_0 * vec3<f32>(DyUv_0.x);
    var B_0 : vec3<f32> = DyPerp_0 * vec3<f32>(DxUv_0.y) + DxPerp_0 * vec3<f32>(DyUv_0.y);
    var _S17 : vec3<f32> = vec3<f32>(rsqrt_0(max(max(dot(T_0, T_0), dot(B_0, B_0)), 9.99999968265522539e-21f)));
    var N_1 : vec3<f32> = normalize(T_0 * _S17 * vec3<f32>(Mapped_0.x) - B_0 * _S17 * vec3<f32>(Mapped_0.y) + Geometric_0 * vec3<f32>(Mapped_0.z));
    var V_0 : vec3<f32> = normalize(Scene_0.CameraPosition_0.xyz - In_0.World_0);
    var L_0 : vec3<f32> = Scene_0.SunDirection_0.xyz;
    var H_0 : vec3<f32> = normalize(V_0 + L_0);
    var _S18 : f32 = max(abs(dot(N_1, V_0)), 0.00100000004749745f);
    var NoL_0 : f32 = saturate(dot(N_1, L_0));
    var NoH_0 : f32 = saturate(dot(N_1, H_0));
    var A_0 : f32 = Roughness_0 * Roughness_0;
    var A2_0 : f32 = A_0 * A_0;
    var F0_0 : vec3<f32> = mix(vec3<f32>(0.03999999910593033f), BaseColor_0, vec3<f32>(Metallic_0));
    var Diffuse_0 : vec3<f32> = BaseColor_0 * vec3<f32>((1.0f - Metallic_0));
    var Color_0 : vec3<f32> = vec3<f32>(0.0f);
    var _S19 : bool;
    if(NoL_0 > 0.0f)
    {
        _S19 = (dot(Geometric_0, L_0)) > 0.0f;
    }
    else
    {
        _S19 = false;
    }
    var Color_1 : vec3<f32>;
    if(_S19)
    {
        var Shape_0 : f32 = NoH_0 * NoH_0 * (A2_0 - 1.0f) + 1.0f;
        var F_0 : vec3<f32> = F0_0 + (_S16 - F0_0) * vec3<f32>(pow(1.0f - saturate(dot(V_0, H_0)), 5.0f));
        Color_1 = (Diffuse_0 * (_S16 - F_0) / vec3<f32>(3.14159274101257324f) + vec3<f32>((A2_0 / (3.14159274101257324f * Shape_0 * Shape_0) * (0.5f / max(mix(2.0f * NoL_0 * _S18, NoL_0 + _S18, A_0), 0.00009999999747379f)))) * F_0) * Scene_0.SunLight_0.xyz * vec3<f32>(NoL_0) * vec3<f32>(SunVisibility_0(In_0.World_0, Geometric_0, In_0.Position_0.xy));
    }
    else
    {
        Color_1 = Color_0;
    }
    var ScreenUv_0 : vec2<f32> = In_0.Position_0.xy / Scene_0.Size_0.xy;
    var Ao_0 : f32;
    if((Scene_0.CameraForward_0.w) > 0.5f)
    {
        var Step_0 : vec2<f32> = vec2<f32>(1.0f) / Scene_0.Size_0.xy;
        Ao_0 = 0.25f * ((textureSampleLevel((Occlusion_0), (ClampSampler_0), (ScreenUv_0 + Step_0 * vec2<f32>(-1.0f, -1.0f)), (0.0f)).x) + (textureSampleLevel((Occlusion_0), (ClampSampler_0), (ScreenUv_0 + Step_0 * vec2<f32>(1.0f, -1.0f)), (0.0f)).x) + (textureSampleLevel((Occlusion_0), (ClampSampler_0), (ScreenUv_0 + Step_0 * vec2<f32>(-1.0f, 1.0f)), (0.0f)).x) + (textureSampleLevel((Occlusion_0), (ClampSampler_0), (ScreenUv_0 + Step_0), (0.0f)).x));
    }
    else
    {
        Ao_0 = 1.0f;
    }
    var R_0 : vec3<f32> = reflect((vec3<f32>(0) - V_0), N_1);
    var C_0 : vec4<f32> = vec4<f32>(Roughness_0) * vec4<f32>(-1.0f, -0.02749999985098839f, -0.57200002670288086f, 0.02199999988079071f) + vec4<f32>(1.0f, 0.04250000044703484f, 1.03999996185302734f, -0.03999999910593033f);
    var _S20 : f32 = C_0.x;
    var Scale_0 : vec2<f32> = vec2<f32>(-1.03999996185302734f, 1.03999996185302734f) * vec2<f32>((min(_S20 * _S20, exp2(-9.27999973297119141f * _S18)) * _S20 + C_0.y)) + C_0.zw;
    var Mirror_0 : vec3<f32> = (textureSampleLevel((Environment_0), (ClampSampler_0), (EnvironmentUv_0(R_0)), (Roughness_0 * (Scene_0.Counts_0.w - 1.0f)))).xyz;
    var Horizon_0 : f32 = saturate(1.0f + dot(R_0, Geometric_0));
    var _S21 : vec3<f32> = vec3<f32>(Horizon_0);
    return vec4<f32>(Color_1 + SkyIrradiance_0(N_1) * vec3<f32>(Ao_0) * Diffuse_0 + Mirror_0 * (F0_0 * vec3<f32>(Scale_0.x) + vec3<f32>(Scale_0.y)) * vec3<f32>(Ao_0) * _S21 * _S21, 1.0f);
}

struct pixelOutput_0
{
    @location(0) output_0 : vec4<f32>,
};

struct pixelInput_0
{
    @location(0) World_2 : vec3<f32>,
    @location(1) Normal_2 : vec3<f32>,
    @location(2) Uv_2 : vec2<f32>,
    @interpolate(flat) @location(3) Material_2 : u32,
    @interpolate(flat) @location(4) TintAndMetallic_1 : vec2<f32>,
};

@fragment
fn SurfaceFragment( _S22 : pixelInput_0, @builtin(position) Position_1 : vec4<f32>) -> pixelOutput_0
{
    var _S23 : Surface_0 = Surface_0( Position_1, _S22.World_2, _S22.Normal_2, _S22.Uv_2, _S22.Material_2, _S22.TintAndMetallic_1 );
    var _S24 : pixelOutput_0 = pixelOutput_0( ShadeSurface_0(_S23) );
    return _S24;
}

