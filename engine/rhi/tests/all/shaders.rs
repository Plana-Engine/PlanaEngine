use plana_rhi::ShaderCompiler;

use crate::shader_compiler;

fn compiler_for(folder: &std::path::Path) -> Option<ShaderCompiler> {
    Some(ShaderCompiler {
        shader_folder: folder.to_path_buf(),
        cache_folder: folder.join("cache"),
        ..shader_compiler()?
    })
}

fn write_shader(folder: &std::path::Path, imported: &str) {
    let shader = "import Shared;
struct Bindings { RWStructuredBuffer<uint> Out; StructuredBuffer<uint> In; Texture2D<uint> Unread; };
[[vk::binding(0, 3)]] ParameterBlock<Bindings> Pass;
[shader(\"compute\")] [numthreads(4, 2, 1)]
void ComputeMain(uint3 Id : SV_DispatchThreadID) { Pass.Out[Id.x] = Shared(Pass.In[Id.x]); }";
    std::fs::write(folder.join("Small.slang"), shader).unwrap();
    std::fs::write(folder.join("Shared.slang"), imported).unwrap();
}

#[test]
fn a_shader_is_built_again_when_a_file_it_imports_changes() {
    let folder = tempfile::tempdir().unwrap();
    let Some(compiler) = compiler_for(folder.path()) else {
        return;
    };
    let name = "Small".into();
    write_shader(
        folder.path(),
        "public uint Shared(uint A) { return A + 1u; }",
    );
    let first = compiler.build(&name).unwrap();
    let same = compiler.build(&name).unwrap();
    assert_eq!(first.spirv, same.spirv);
    write_shader(
        folder.path(),
        "public uint Shared(uint A) { return A * 7u; }",
    );
    let changed = compiler.build(&name).unwrap();
    assert_ne!(first.spirv, changed.spirv);
}

#[test]
fn a_mistake_in_a_shader_is_told_with_its_place() {
    let folder = tempfile::tempdir().unwrap();
    let Some(compiler) = compiler_for(folder.path()) else {
        return;
    };
    write_shader(folder.path(), "public uint Shared(uint A) { return B; }");
    let error = compiler.build(&"Small".into()).err().unwrap().to_string();
    assert!(error.contains("Shader Small"), "{error}");
    assert!(error.contains("Shared.slang"), "{error}");
}

#[test]
fn a_shader_that_several_want_at_the_same_time_is_whole_for_each() {
    let folder = tempfile::tempdir().unwrap();
    let Some(compiler) = compiler_for(folder.path()) else {
        return;
    };
    write_shader(
        folder.path(),
        "public uint Shared(uint A) { return A; }",
    );
    std::thread::scope(|scope| {
        let builds: Vec<_> = (0..4)
            .map(|_| scope.spawn(|| compiler.build(&"Small".into()).unwrap().spirv))
            .collect();
        let built: Vec<_> = builds.into_iter().map(|b| b.join().unwrap()).collect();
        assert!(built.windows(2).all(|pair| pair[0] == pair[1]));
    });
}
