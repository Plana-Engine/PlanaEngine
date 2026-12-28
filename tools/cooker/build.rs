fn main() {
    println!("cargo::rerun-if-changed=build.rs");
    // `plana` puts the shared standard library beside the programs. Windows looks there by itself.
    if std::env::var_os("CARGO_CFG_UNIX").is_some() {
        println!("cargo::rustc-link-arg-bins=-Wl,-rpath,$ORIGIN");
    }
}
