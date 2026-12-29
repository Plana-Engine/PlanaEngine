use std::sync::atomic::{AtomicBool, Ordering};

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

/// A build is kept only when what it imports was not saved just now.
fn age_import(folder: &std::path::Path) {
    let imported = std::fs::File::options()
        .write(true)
        .open(folder.join("Shared.slang"))
        .unwrap();
    let long_ago = std::time::SystemTime::now() - std::time::Duration::from_mins(1);
    imported.set_modified(long_ago).unwrap();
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
    write_shader(folder.path(), "public uint Shared(uint A) { return A; }");
    std::thread::scope(|scope| {
        let builds: Vec<_> = (0..4)
            .map(|_| scope.spawn(|| compiler.build(&"Small".into()).unwrap().spirv))
            .collect();
        let built: Vec<_> = builds.into_iter().map(|b| b.join().unwrap()).collect();
        assert!(built.windows(2).all(|pair| pair[0] == pair[1]));
    });
}

#[test]
fn a_shader_is_never_kept_under_the_text_that_its_import_got_while_it_was_built() {
    let folder = tempfile::tempdir().unwrap();
    let Some(compiler) = compiler_for(folder.path()) else {
        return;
    };
    let shared = |factor: u32| format!("public uint Shared(uint A) {{ return A * {factor}u; }}");
    write_shader(folder.path(), &shared(2));
    let names: Vec<String> = (0..12).map(|index| format!("Small{index}")).collect();
    for name in &names {
        let copy = folder.path().join(format!("{name}.slang"));
        std::fs::copy(folder.path().join("Small.slang"), copy).unwrap();
    }
    // Replaced in one step, as an editor saves it. Windows refuses that while the file is being read.
    let save = |factor| {
        let saved = folder.path().join("Shared.saved");
        std::fs::write(&saved, shared(factor)).unwrap();
        std::fs::rename(&saved, folder.path().join("Shared.slang")).is_ok()
    };
    let is_building = AtomicBool::new(true);
    std::thread::scope(|scope| {
        scope.spawn(|| {
            while is_building.load(Ordering::Relaxed) {
                save(3);
                save(2);
            }
        });
        for name in &names {
            let _ = compiler.build(&name.as_str().into());
        }
        is_building.store(false, Ordering::Relaxed);
    });
    assert!(save(2));
    let expected = compiler.build(&"Small".into()).unwrap().spirv;
    for name in &names {
        let built = compiler.build(&name.as_str().into()).unwrap();
        assert!(built.spirv == expected, "{name}");
    }
}

#[test]
fn a_shader_that_was_saved_just_now_is_cooked() {
    let folder = tempfile::tempdir().unwrap();
    let Some(compiler) = compiler_for(folder.path()) else {
        return;
    };
    write_shader(folder.path(), "public uint Shared(uint A) { return A; }");
    let cooked = folder.path().join("cooked");
    compiler.cook(&["Small".into()], &cooked).unwrap();
    assert!(cooked.join("Small.spv").exists());
}

#[test]
fn only_what_is_cooked_for_players_is_optimized() {
    let folder = tempfile::tempdir().unwrap();
    let Some(compiler) = compiler_for(folder.path()) else {
        return;
    };
    write_shader(folder.path(), "public uint Shared(uint A) { return A; }");
    age_import(folder.path());
    let small = "Small".into();
    let built = compiler.build(&small).unwrap().spirv;
    let cooked = folder.path().join("cooked");
    compiler.cook(&["Small".into()], &cooked).unwrap();
    let optimized = std::fs::read(cooked.join("Small.spv")).unwrap();
    assert_ne!(optimized, bytemuck::cast_slice::<u32, u8>(&built));
    assert_eq!(compiler.build(&small).unwrap().spirv, built);
}

#[test]
fn a_shader_that_was_written_just_now_is_built_only_once() {
    let folder = tempfile::tempdir().unwrap();
    let Some(compiler) = compiler_for(folder.path()) else {
        return;
    };
    write_shader(folder.path(), "public uint Shared(uint A) { return A; }");
    age_import(folder.path());
    let times_of_builds = || {
        let files = std::fs::read_dir(folder.path().join("cache")).unwrap();
        files
            .map(|file| file.unwrap().metadata().unwrap().modified().unwrap())
            .collect::<Vec<_>>()
    };
    compiler.build(&"Small".into()).unwrap();
    let first = times_of_builds();
    compiler.build(&"Small".into()).unwrap();
    assert_eq!(first, times_of_builds());
}

#[test]
fn surface_code_is_built_with_the_shaders_of_its_own_engine() {
    let folder = tempfile::tempdir().unwrap();
    let engines = [("old", "+"), ("new", "*")].map(|(name, operator)| {
        let shaders = folder.path().join(name);
        std::fs::create_dir(&shaders).unwrap();
        let shared = format!("public uint Shared(uint A) {{ return A {operator} 7u; }}");
        write_shader(&shaders, &shared);
        age_import(&shaders);
        shaders
    });
    let code = std::fs::read_to_string(engines[0].join("Small.slang")).unwrap();
    let mut built = Vec::new();
    for shaders in &engines {
        let Some(mut compiler) = compiler_for(shaders) else {
            return;
        };
        compiler.cache_folder = folder.path().join("cache");
        let name = compiler.write_code("game://River.slang", &code).unwrap();
        built.push(compiler.build(&name).unwrap().spirv);
    }
    assert_ne!(built[0], built[1]);
}
