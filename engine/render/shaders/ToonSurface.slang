struct ToonSurface {
    float3 BaseColor;
    float3 ShadeTextureColor;
    float3 Emissive;
    float3 N;
    // By how much the folds of cloth turn the normal.
    float3 FoldSlope;
    float FoldDepth;
    float3 GeomN;
    float3 T;
    float3 B;
    float3 V;
    float3 L;
    float3 KeyRadiance;
    float3 CameraRelativePosition;
    float2 Uv0;
    float2 OnIris;
    float2 FragmentCoordinate;
    float Roughness;
    float Metallic;
    float Ao;
    float ScreenAo;
    float ContactShadow;
    bool AllowSceneDepth;
};

bool IsFacePart(uint Role) {
    return Role == PartRoleFace || Role == PartRoleBrow || Role == PartRoleEye;
}

struct ToonControlSample {
    float SpecularAndRimMask;
    float LitBias;
    float SpecularSpread;
    float SubResponseMask;
    bool HasControlMap;
};

ToonControlSample SampleToonControl(GpuMaterialData Material, float2 Uv, float MipBias) {
    ToonControlSample Control;
    Control.SpecularAndRimMask = 1.0;
    Control.LitBias = 0.5;
    Control.SpecularSpread = 0.5;
    Control.SubResponseMask = 1.0;
    Control.HasControlMap = Material.ToonControlBindlessIndex != 0xFFFFFFFFu;
    if (Control.HasControlMap) {
        float4 Sampled = TableTexture(Material.ToonControlBindlessIndex)
            .SampleBias(Uv, MipBias);
        Control.SpecularAndRimMask = saturate(Sampled.r);
        Control.LitBias = saturate(Sampled.g);
        Control.SpecularSpread = saturate(Sampled.b);
        Control.SubResponseMask = saturate(Sampled.a);
    }
    return Control;
}

float SampleToonSceneViewDepth(GpuSceneGlobals Globals, float2 Uv) {
    float DeviceDepth =
        Lighting.PrepassDepth
            .SampleLevel(Lighting.NearestClamp, saturate(Uv), 0.0)
            .r;
    return LinearizeSceneDepth(Globals, DeviceDepth);
}

bool SampleToonHairViewDepth(GpuSceneGlobals Globals, bool SceneDepthOk, float2 Uv, out float OutViewDepth) {
    OutViewDepth = 0.0;
    if (Uv.x < 0.0 || Uv.x > 1.0 || Uv.y < 0.0 || Uv.y > 1.0) {
        return false;
    }
    if (Globals.HasToonHairDepth != 0u) {
        float HairDeviceDepth =
            Lighting.ToonHairDepth
                .SampleLevel(Lighting.NearestClamp, Uv, 0.0)
                .r;
        if (HairDeviceDepth >= 0.99999) {
            return false;
        }
        OutViewDepth = LinearizeSceneDepth(Globals, HairDeviceDepth);
        return true;
    }
    if (!SceneDepthOk) {
        return false;
    }
    float SceneDeviceDepth =
        Lighting.PrepassDepth
            .SampleLevel(Lighting.NearestClamp, Uv, 0.0)
            .r;
    if (SceneDeviceDepth >= 0.99999) {
        return false;
    }
    OutViewDepth = LinearizeSceneDepth(Globals, SceneDeviceDepth);
    return true;
}

float ComputeToonFovScale(GpuSceneGlobals Globals) {
    const float ReferenceHalfFovSlope = 0.41421356;
    if (Globals.CameraOrthographic != 0u) {
        return 1.0;
    }
    return clamp(ReferenceHalfFovSlope / max(Globals.CameraParams.z, 0.05), 0.35, 3.0);
}
