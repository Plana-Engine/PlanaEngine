use std::env;
use std::path::PathBuf;

/// The folder of the C and C++ libraries that vcpkg built for the C++ cooker (`<build>/vcpkg_installed/<triplet>`).
const LIBRARIES_VARIABLE: &str = "PLANA_VCPKG_LIBRARIES";

fn main() {
    println!("cargo::rerun-if-env-changed={LIBRARIES_VARIABLE}");
    println!("cargo::rerun-if-changed=native");
    let folder = PathBuf::from(env::var_os(LIBRARIES_VARIABLE).unwrap_or_else(|| {
        panic!("set {LIBRARIES_VARIABLE} to the vcpkg folder that has include/ and lib/")
    }));
    let include = folder.join("include");
    cc::Build::new()
        .file("native/stb.c")
        .file("native/miniaudio.c")
        .include(&include)
        .define("MA_NO_RESOURCE_MANAGER", None)
        .define("MA_NO_ENCODING", None)
        .define("MA_NO_DEVICE_IO", None)
        .warnings(false)
        .compile("plana_media");
    cc::Build::new()
        .cpp(true)
        .std("c++20")
        .file("native/block_encoders.cpp")
        .include(include.join("wsl/stubs"))
        .include(include.join("directx"))
        .include(&include)
        .warnings(false)
        .compile("plana_block_encoders");
    println!(
        "cargo::rustc-link-search=native={}",
        folder.join("lib").display()
    );
    for library in ["DirectXTex", "bc7enc", "meshoptimizer", "opus", "ufbx"] {
        println!("cargo::rustc-link-lib=static={library}");
    }
    println!("cargo::rustc-link-lib=gomp");
}
