//! What the renderer and its shaders share, made from `shaders/GpuTypes.slang` by `build.rs`.
#![allow(
    clippy::default_trait_access,
    clippy::derivable_impls,
    clippy::excessive_precision,
    clippy::too_many_lines,
    clippy::unreadable_literal,
    missing_docs
)]

use plana_core::math::Mat4;

use crate::settings::VisualizationMode;

const IDENTITY: [[f32; 4]; 4] = [
    [1.0, 0.0, 0.0, 0.0],
    [0.0, 1.0, 0.0, 0.0],
    [0.0, 0.0, 1.0, 0.0],
    [0.0, 0.0, 0.0, 1.0],
];

include!(concat!(env!("OUT_DIR"), "/gpu_types.rs"));

pub fn columns(matrix: &Mat4) -> [[f32; 4]; 4] {
    matrix.to_cols_array_2d()
}

#[cfg(test)]
mod tests {
    use std::fmt::Write;
    use std::path::Path;
    use std::process::Command;

    use plana_core::json::Json;
    use plana_rhi::find_shader_compiler;

    use super::STRUCTS;

    #[test]
    fn shaders_find_every_field_where_rust_puts_it() {
        let Some(program) = find_shader_compiler() else {
            println!("SKIP: the Slang compiler is not here");
            return;
        };
        let mut code = String::from("import PbrCommon;\nRWStructuredBuffer<uint> Out;\n");
        for (name, ..) in STRUCTS {
            writeln!(
                code,
                "struct {name}Twice {{ {name} First; {name} Second; }};"
            )
            .unwrap();
            writeln!(code, "StructuredBuffer<{name}Twice> {name}Buffer;").unwrap();
        }
        code += "[shader(\"compute\")] [numthreads(1, 1, 1)] void Main() { Out[0] = 0; }\n";
        let folder = tempfile::tempdir().unwrap();
        let (shader, report) = (folder.path().join("a.slang"), folder.path().join("a.json"));
        std::fs::write(&shader, code).unwrap();
        for target in ["spirv", "wgsl"] {
            let built = Command::new(&program)
                .arg(&shader)
                .args(["-target", target, "-I"])
                .arg(Path::new(env!("CARGO_MANIFEST_DIR")).join("shaders"))
                .arg("-reflection-json")
                .arg(&report)
                .arg("-o")
                .arg(folder.path().join("a.out"))
                .output()
                .unwrap();
            let errors = String::from_utf8_lossy(&built.stderr);
            assert!(built.status.success(), "{errors}");
            let report = Json::parse(&std::fs::read(&report).unwrap()).unwrap();
            let offset = |field: &Json| field["binding"]["offset"].as_usize().unwrap();
            for (name, size, offsets) in STRUCTS {
                let buffer = format!("{name}Buffer");
                let mut parameters = report["parameters"].elements().iter();
                let buffer = parameters.find(|p| p.str_or("name", "") == buffer);
                let twice = &buffer.unwrap()["type"]["resultType"]["fields"];
                assert_eq!(offset(&twice[1]), *size, "size of {name} in {target}");
                let fields = twice[0]["type"]["fields"].elements().iter();
                let in_shader: Vec<_> = fields.map(|f| (f.str_or("name", ""), offset(f))).collect();
                assert_eq!(in_shader, *offsets, "{name} in {target}");
            }
        }
    }
}
