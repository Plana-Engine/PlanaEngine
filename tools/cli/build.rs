use std::path::{Path, PathBuf};
use std::process::Command;

fn main() {
    println!("cargo::rerun-if-changed=build.rs");
    // The engine library lies beside the program. Windows looks there by itself.
    if std::env::var_os("CARGO_CFG_UNIX").is_some() {
        println!("cargo::rustc-link-arg-bins=-Wl,-rpath,$ORIGIN");
    }
    if std::env::var_os("CARGO_CFG_WINDOWS").is_some() {
        copy_standard_library();
    }
}

/// Windows finds the shared standard library only on the search path, where `cargo run` puts it, or beside the program.
fn copy_standard_library() {
    let rustc = std::env::var_os("RUSTC").unwrap();
    let printed = Command::new(rustc).args(["--print", "sysroot"]).output();
    let sysroot = PathBuf::from(String::from_utf8(printed.unwrap().stdout).unwrap().trim());
    let target = std::env::var("TARGET").unwrap();
    let libraries = sysroot.join("lib/rustlib").join(target).join("lib");
    let out = std::env::var("OUT_DIR").unwrap();
    let programs = Path::new(&out)
        .ancestors()
        .find(|folder| folder.ends_with("build"))
        .and_then(Path::parent)
        .unwrap();
    for file in std::fs::read_dir(libraries).unwrap().flatten() {
        let name = file.file_name().into_string().unwrap();
        if name.starts_with("std-") && name.ends_with(".dll") {
            std::fs::copy(file.path(), programs.join(name)).unwrap();
        }
    }
}
