//! Icon and code page of every program that links this crate: `plana` and the games that players get.

fn main() {
    if std::env::var("CARGO_CFG_WINDOWS").is_err() {
        return;
    }
    let windows = "../../cmake/windows";
    println!("cargo::rerun-if-changed={windows}");
    // For no program by name: only a library that this crate names reaches the programs that link it.
    let no_programs = std::iter::empty::<&str>();
    embed_resource::compile_for(
        format!("{windows}/plana_icon.rc"),
        no_programs,
        embed_resource::NONE,
    )
    .manifest_required()
    .expect("the icon can be linked");
    println!(
        "cargo::rustc-link-search=native={}",
        std::env::var("OUT_DIR").unwrap()
    );
    println!("cargo::rustc-link-lib=dylib=plana_icon");
}
