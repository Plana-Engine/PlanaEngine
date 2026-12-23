#pragma once

#include <ufbx.h>

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "GlbWriter.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::cooker {

// The scene's nodes as glTF nodes. ufbx node N is glTF node N - 1: the scene's root node is left out.
struct FbxNodes {
    const ufbx_scene& Scene;
    // Rest pose in the world, by ufbx node: a joint's bind pose, any other node's own transform.
    std::vector<ufbx_matrix> RestWorld;
    // What RestWorld scales by. The glTF nodes have unit scale; the scale goes into vertices and joint offsets.
    std::vector<f64> RestScale;
    // Rest pose under the parent, as the glTF nodes have it.
    std::vector<ufbx_transform> RestLocal;
    std::vector<bool> IsJoint;
    // The nodes of the one glTF skin, by joint index, and back.
    std::vector<u32> Joints;
    std::vector<u32> JointOfNode;

    explicit FbxNodes(const ufbx_scene& InScene);
};

struct FbxMorph {
    const ufbx_blend_channel* Channel = nullptr;
    std::string Name;
};

[[nodiscard]] std::string ToText(ufbx_string Text);
[[nodiscard]] std::vector<FbxMorph> ListFbxMorphs(const ufbx_mesh& Mesh);
// The image file, when it is on this disk.
[[nodiscard]] std::optional<std::filesystem::path> FindFbxTextureFile(
    const ufbx_texture_file& Texture,
    const std::filesystem::path& FbxFile
);

void WriteFbxNodes(const FbxNodes& Nodes, GlbWriter& Glb);
// One glTF mesh per node that has one, attached to that node.
void WriteFbxMeshes(const FbxNodes& Nodes, GlbWriter& Glb);
void WriteFbxMaterials(const ufbx_scene& Scene, const std::filesystem::path& FbxFile, GlbWriter& Glb);
void WriteFbxAnimations(const FbxNodes& Nodes, const std::filesystem::path& FbxFile, GlbWriter& Glb);

}  // namespace plana::cooker
