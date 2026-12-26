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

@binding(0) @group(0) var<uniform> CullFrame_0 : Frame_std140_0;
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

@binding(1) @group(0) var<storage, read> CullInstances_0 : array<Instance_std430_0>;

struct Mesh_std430_0
{
    @align(16) Sphere_0 : vec4<f32>,
    @align(16) FirstIndex_0 : u32,
    @align(4) IndexCount_0 : u32,
    @align(8) BaseVertex_0 : i32,
    @align(4) FirstVisible_0 : u32,
};

@binding(2) @group(0) var<storage, read> Meshes_0 : array<Mesh_std430_0>;

@binding(4) @group(0) var<storage, read_write> OutCounts_0 : array<atomic<u32>>;

@binding(3) @group(0) var<storage, read_write> OutVisible_0 : array<u32>;

fn IsSeen_0( _S1 : vec3<f32>,  _S2 : f32) -> bool
{
    var Plane_0 : u32 = u32(0);
    for(;;)
    {
        if(Plane_0 < u32(6))
        {
        }
        else
        {
            break;
        }
        if((dot(CullFrame_0.CameraPlanes_0[Plane_0].xyz, _S1) + CullFrame_0.CameraPlanes_0[Plane_0].w) < (- _S2))
        {
            return false;
        }
        Plane_0 = Plane_0 + u32(1);
    }
    return true;
}

fn IsSeen_1( _S3 : vec3<f32>,  _S4 : f32) -> bool
{
    var Plane_1 : u32 = u32(0);
    for(;;)
    {
        if(Plane_1 < u32(6))
        {
        }
        else
        {
            break;
        }
        if((dot(CullFrame_0.LightPlanes_0[Plane_1].xyz, _S3) + CullFrame_0.LightPlanes_0[Plane_1].w) < (- _S4))
        {
            return false;
        }
        Plane_1 = Plane_1 + u32(1);
    }
    return true;
}

fn Cull_0( Index_0 : u32,  View_0 : u32)
{
    if(Index_0 >= u32(CullFrame_0.Counts_0.x))
    {
        return;
    }
    var It_0 : Instance_std430_0 = CullInstances_0[Index_0];
    var Shape_0 : Mesh_std430_0 = Meshes_0[It_0.Mesh_0];
    var Center_0 : vec4<f32> = vec4<f32>(Shape_0.Sphere_0.xyz, 1.0f);
    var World_0 : vec3<f32> = vec3<f32>(dot(It_0.Row0_0, Center_0), dot(It_0.Row1_0, Center_0), dot(It_0.Row2_0, Center_0));
    var Scale_0 : f32 = length(vec3<f32>(It_0.Row0_0.x, It_0.Row1_0.x, It_0.Row2_0.x));
    var Seen_0 : bool;
    if(View_0 == u32(0))
    {
        Seen_0 = IsSeen_0(World_0, Shape_0.Sphere_0.w * Scale_0);
    }
    else
    {
        Seen_0 = IsSeen_1(World_0, Shape_0.Sphere_0.w * Scale_0);
    }
    if(!Seen_0)
    {
        return;
    }
    var Slot_0 : u32 = atomicAdd(&(OutCounts_0[It_0.Mesh_0 * u32(5) + u32(1)]), u32(1));
    OutVisible_0[Shape_0.FirstVisible_0 + Slot_0] = Index_0;
    return;
}

@compute
@workgroup_size(64, 1, 1)
fn CullCameraMain(@builtin(global_invocation_id) Id_0 : vec3<u32>)
{
    Cull_0(Id_0.x, u32(0));
    return;
}

