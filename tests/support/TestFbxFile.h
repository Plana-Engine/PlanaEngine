#pragma once

#include <string_view>

namespace plana::test {

// A small character as a DCC tool writes it: Z up, centimeters, facing -Y; Hips at 1 m with Spine 0.5 m above; a quad
// from 1 m to 2 m whose upper edge follows Spine; a morph; a texture named by a path of another computer; and a clip
// that bends Spine by 90 degrees and opens the morph. The file was saved with Spine bent, unlike its bind pose.
inline constexpr std::string_view CharacterFbx = R"(; FBX 7.4.0 project file
FBXHeaderExtension: {
    FBXHeaderVersion: 1003
    FBXVersion: 7400
}
GlobalSettings: {
    Version: 1000
    Properties70: {
        P: "UpAxis", "int", "Integer", "", 2
        P: "UpAxisSign", "int", "Integer", "", 1
        P: "FrontAxis", "int", "Integer", "", 1
        P: "FrontAxisSign", "int", "Integer", "", -1
        P: "CoordAxis", "int", "Integer", "", 0
        P: "CoordAxisSign", "int", "Integer", "", 1
        P: "UnitScaleFactor", "double", "Number", "", 1
        P: "TimeMode", "enum", "", "", 6
    }
}
Objects: {
    Model: 1, "Model::Hips", "LimbNode" {
        Properties70: {
            P: "Lcl Translation", "Lcl Translation", "", "A", 0,0,100
        }
    }
    Model: 2, "Model::Spine", "LimbNode" {
        Properties70: {
            P: "Lcl Translation", "Lcl Translation", "", "A", 0,0,50
            P: "Lcl Rotation", "Lcl Rotation", "", "A", 90,0,0
        }
    }
    Model: 3, "Model::Body", "Mesh" {
    }
    NodeAttribute: 4, "NodeAttribute::Hips", "LimbNode" {
        TypeFlags: "Skeleton"
    }
    NodeAttribute: 5, "NodeAttribute::Spine", "LimbNode" {
        TypeFlags: "Skeleton"
    }
    Geometry: 6, "Geometry::Body", "Mesh" {
        Vertices: *12 {
            a: -10,0,100,10,0,100,10,0,200,-10,0,200
        }
        PolygonVertexIndex: *4 {
            a: 0,1,2,-4
        }
        LayerElementUV: 0 {
            Name: "UVMap"
            MappingInformationType: "ByPolygonVertex"
            ReferenceInformationType: "Direct"
            UV: *8 {
                a: 0,0,1,0,1,0.75,0,0.75
            }
        }
        LayerElementMaterial: 0 {
            MappingInformationType: "AllSame"
            ReferenceInformationType: "IndexToDirect"
            Materials: *1 {
                a: 0
            }
        }
        Layer: 0 {
            LayerElement: {
                Type: "LayerElementUV"
                TypedIndex: 0
            }
            LayerElement: {
                Type: "LayerElementMaterial"
                TypedIndex: 0
            }
        }
    }
    Deformer: 7, "Deformer::Skin", "Skin" {
    }
    Deformer: 8, "SubDeformer::Hips", "Cluster" {
        Indexes: *2 {
            a: 0,1
        }
        Weights: *2 {
            a: 1,1
        }
        Transform: *16 {
            a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,-100,1
        }
        TransformLink: *16 {
            a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,100,1
        }
    }
    Deformer: 9, "SubDeformer::Spine", "Cluster" {
        Indexes: *2 {
            a: 2,3
        }
        Weights: *2 {
            a: 1,1
        }
        Transform: *16 {
            a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,-150,1
        }
        TransformLink: *16 {
            a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,150,1
        }
    }
    Geometry: 10, "Geometry::Smile", "Shape" {
        Indexes: *1 {
            a: 2
        }
        Vertices: *3 {
            a: 0,0,30
        }
    }
    Deformer: 11, "Deformer::Morphs", "BlendShape" {
    }
    Deformer: 12, "SubDeformer::Smile", "BlendShapeChannel" {
        DeformPercent: 0
        FullWeights: *1 {
            a: 100
        }
    }
    Material: 13, "Material::Cloth", "" {
        ShadingModel: "lambert"
        Properties70: {
            P: "DiffuseColor", "Color", "", "A", 0.5,0.5,0.5
        }
    }
    Texture: 14, "Texture::Cloth", "" {
        FileName: "Z:\art\cloth.png"
        RelativeFilename: "..\..\art\cloth.png"
    }
    AnimationStack: 20, "AnimStack::mixamo.com", "" {
        Properties70: {
            P: "LocalStart", "KTime", "Time", "", 0
            P: "LocalStop", "KTime", "Time", "", 46186158000
            P: "ReferenceStart", "KTime", "Time", "", 0
            P: "ReferenceStop", "KTime", "Time", "", 46186158000
        }
    }
    AnimationLayer: 21, "AnimLayer::BaseLayer", "" {
    }
    AnimationCurveNode: 22, "AnimCurveNode::R", "" {
        Properties70: {
            P: "d|X", "Number", "", "A", 0
        }
    }
    AnimationCurve: 23, "AnimCurve::", "" {
        KeyTime: *2 {
            a: 0,46186158000
        }
        KeyValueFloat: *2 {
            a: 0,90
        }
        KeyAttrFlags: *1 {
            a: 4
        }
        KeyAttrDataFloat: *4 {
            a: 0,0,0,0
        }
        KeyAttrRefCount: *1 {
            a: 2
        }
    }
    AnimationCurveNode: 24, "AnimCurveNode::DeformPercent", "" {
        Properties70: {
            P: "d|DeformPercent", "Number", "", "A", 0
        }
    }
    AnimationCurve: 25, "AnimCurve::", "" {
        KeyTime: *2 {
            a: 0,46186158000
        }
        KeyValueFloat: *2 {
            a: 0,100
        }
        KeyAttrFlags: *1 {
            a: 4
        }
        KeyAttrDataFloat: *4 {
            a: 0,0,0,0
        }
        KeyAttrRefCount: *1 {
            a: 2
        }
    }
}
Connections: {
    C: "OO", 1, 0
    C: "OO", 2, 1
    C: "OO", 3, 0
    C: "OO", 4, 1
    C: "OO", 5, 2
    C: "OO", 6, 3
    C: "OO", 13, 3
    C: "OO", 7, 6
    C: "OO", 8, 7
    C: "OO", 9, 7
    C: "OO", 1, 8
    C: "OO", 2, 9
    C: "OO", 11, 6
    C: "OO", 12, 11
    C: "OO", 10, 12
    C: "OP", 14, 13, "DiffuseColor"
    C: "OO", 21, 20
    C: "OO", 22, 21
    C: "OP", 22, 2, "Lcl Rotation"
    C: "OP", 23, 22, "d|X"
    C: "OO", 24, 21
    C: "OP", 24, 12, "DeformPercent"
    C: "OP", 25, 24, "d|DeformPercent"
}
)";

}  // namespace plana::test
