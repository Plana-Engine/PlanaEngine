# Blender Manual shader ball

[Jesus Sandoval (Entity) created the shader ball](https://devtalk.blender.org/t/images-for-blender-4-0-release-notes-and-manual/31290/2) under [CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/).
The source is [Blender's manual scene and license](https://projects.blender.org/blender/blender-benchmarks/src/branch/main/docs/shaderball).
The SHA-256 of the source file `shaderball.blend` is `bb5698a544f3d0f998a2bd45ef43e8fbec5b013110d358dfff32350af5cc7afc`.

The glTF contains only the original `Ball` mesh with its stand, smooth normals and UV map.
To reproduce the adaptation, remove the subdivision modifier and material slots, move the lowest vertex to ground level, rotate 0.21 radians about Blender's Z axis to face the original camera and scale uniformly to 0.84 m tall.
Apply the transforms and export the selected object as glTF Separate with Y up, normals and UVs, without materials or animation.

[The sample generator](../fetch_material_samples.py) tiles the UVs and supplies each material's textures.
It needs no Blender installation.
