import sys; sys.path.insert(0,"scratch"); import ablate as a
OLD="SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0]"
s=a.rd("PbrLit.slang"); n=s.count(OLD)
DECL=("[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];","[[vk::binding(5, 0)]] ConstantBuffer<GpuSceneGlobals, ScalarDataLayout> SceneGlobalsUniform[];\n[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];")
if __name__=="__main__":
  a.run("storage (now)",{})
  a.run("uniform",{a.P:[DECL]+[(OLD,"SceneGlobalsUniform[Push.GlobalsBufferBindless]")]*n})
