use std::path::{Path, PathBuf};
use std::process::Command;

fn main() {
    println!("cargo::rerun-if-changed=build.rs");
    // The engine library lies beside the program. Windows looks there by itself.
    if std::env::var_os("CARGO_CFG_UNIX").is_some() {
        println!("cargo::rustc-link-arg-bins=-Wl,-rpath,$ORIGIN");
    }
    copy_standard_library();
}

/// So that `plana` and `plana_cooker` also start without `cargo run`, which knows where the shared standard library is.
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
        let is_standard_library = (name.starts_with("std-") && name.ends_with(".dll"))
            || (name.starts_with("libstd-") && name.ends_with(".so"));
        // The name holds the version, so a file that is there is the right one. A running program may be using it.
        let copy = programs.join(&name);
        if is_standard_library && !copy.exists() {
            let unfinished = Path::new(&out).join(&name);
            std::fs::copy(file.path(), &unfinished).unwrap();
            std::fs::rename(unfinished, copy).unwrap();
        }
    }
}
