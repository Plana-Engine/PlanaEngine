@binding(2) @group(0) var<storage, read> Visible_0 : array<u32>;

struct Instance_std430_0
{
    @align(16) Row0_0 : vec4<f32>,
    @align(16) Row1_0 : vec4<f32>,
    @align(16) Row2_0 : vec4<f32>,
    @align(16) Mesh_0 : u32,
    @align(4) Material_0 : u32,
    @align(8) Tint_0 : f32,
    @align(4) Metallic_0 : f32,
};

@binding(1) @group(0) var<storage, read> Instances_0 : array<Instance_std430_0>;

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
struct Instance_0
{
     Row0_0 : vec4<f32>,
     Row1_0 : vec4<f32>,
     Row2_0 : vec4<f32>,
     Mesh_0 : u32,
     Material_0 : u32,
     Tint_0 : f32,
     Metallic_0 : f32,
};

fn GetInstance_0( Index_0 : u32) -> Instance_0
{
    var _S1 : Instance_std430_0 = Instances_0[Visible_0[Index_0]];
    var _S2 : Instance_0 = Instance_0( _S1.Row0_0, _S1.Row1_0, _S1.Row2_0, _S1.Mesh_0, _S1.Material_0, _S1.Tint_0, _S1.Metallic_0 );
    return _S2;
}

fn ToWorld_0( It_0 : Instance_0,  Position_0 : vec3<f32>) -> vec3<f32>
{
    var P_0 : vec4<f32> = vec4<f32>(Position_0, 1.0f);
    return vec3<f32>(dot(It_0.Row0_0, P_0), dot(It_0.Row1_0, P_0), dot(It_0.Row2_0, P_0));
}

struct Surface_0
{
    @builtin(position) Position_1 : vec4<f32>,
    @location(0) World_0 : vec3<f32>,
    @location(1) Normal_0 : vec3<f32>,
    @location(2) Uv_0 : vec2<f32>,
    @interpolate(flat) @location(3) Material_1 : u32,
    @interpolate(flat) @location(4) TintAndMetallic_0 : vec2<f32>,
};

struct vertexInput_0
{
    @location(0) Position_2 : vec3<f32>,
    @location(1) Normal_1 : vec3<f32>,
    @location(2) Uv_1 : vec2<f32>,
};

@vertex
fn SurfaceVertex( _S3 : vertexInput_0, @builtin(instance_index) Index_1 : u32) -> Surface_0
{
    var It_1 : Instance_0 = GetInstance_0(Index_1);
    var Out_0 : Surface_0;
    var _S4 : vec3<f32> = ToWorld_0(It_1, _S3.Position_2);
    Out_0.World_0 = _S4;
    Out_0.Position_1 = (((vec4<f32>(_S4, 1.0f)) * (mat4x4<f32>(Scene_0.ViewClip_0.data_0[i32(0)][i32(0)], Scene_0.ViewClip_0.data_0[i32(1)][i32(0)], Scene_0.ViewClip_0.data_0[i32(2)][i32(0)], Scene_0.ViewClip_0.data_0[i32(3)][i32(0)], Scene_0.ViewClip_0.data_0[i32(0)][i32(1)], Scene_0.ViewClip_0.data_0[i32(1)][i32(1)], Scene_0.ViewClip_0.data_0[i32(2)][i32(1)], Scene_0.ViewClip_0.data_0[i32(3)][i32(1)], Scene_0.ViewClip_0.data_0[i32(0)][i32(2)], Scene_0.ViewClip_0.data_0[i32(1)][i32(2)], Scene_0.ViewClip_0.data_0[i32(2)][i32(2)], Scene_0.ViewClip_0.data_0[i32(3)][i32(2)], Scene_0.ViewClip_0.data_0[i32(0)][i32(3)], Scene_0.ViewClip_0.data_0[i32(1)][i32(3)], Scene_0.ViewClip_0.data_0[i32(2)][i32(3)], Scene_0.ViewClip_0.data_0[i32(3)][i32(3)]))));
    Out_0.Normal_0 = vec3<f32>(dot(It_1.Row0_0.xyz, _S3.Normal_1), dot(It_1.Row1_0.xyz, _S3.Normal_1), dot(It_1.Row2_0.xyz, _S3.Normal_1));
    Out_0.Uv_0 = _S3.Uv_1;
    Out_0.Material_1 = It_1.Material_0;
    Out_0.TintAndMetallic_0 = vec2<f32>(It_1.Tint_0, It_1.Metallic_0);
    return Out_0;
}

