//! Icon and link settings of the two programs.

fn main() {
    if std::env::var("CARGO_CFG_WINDOWS").is_err() {
        return;
    }
    let windows = "../../engine/launch/windows";
    winresource::WindowsResource::new()
        .set_icon(&format!("{windows}/plana.ico"))
        .set_manifest_file(&format!("{windows}/utf8_code_page.manifest"))
        .compile()
        .expect("the icon can be linked");
    println!("cargo::rerun-if-changed={windows}");
    println!("cargo::rerun-if-env-changed=PLANA_RELEASE_VERSION");
    // Only what is handed out: a development build needs the shared standard library, which is no DLL of Windows.
    let features = std::env::var("CARGO_CFG_TARGET_FEATURE").unwrap_or_default();
    let is_one_file = features.split(',').any(|feature| feature == "crt-static");
    if is_one_file && std::env::var("CARGO_CFG_TARGET_ENV").is_ok_and(|env| env == "msvc") {
        // Windows takes DLLs from System32 only, not from the folder the program runs in, where a web page can leave
        // one: 0x800 = LOAD_LIBRARY_SEARCH_SYSTEM32 covers those the program names. Some system DLLs load others by
        // name as they start, so all that Windows does not hold ready itself (KnownDLLs) start after
        // `desktop::take_libraries_from_the_system_only`.
        println!("cargo::rustc-link-arg-bins=/DEPENDENTLOADFLAG:0x800");
        for library in ["bcrypt", "crypt32", "dwmapi", "dxgi", "uxtheme"] {
            println!("cargo::rustc-link-arg-bins=/DELAYLOAD:{library}.dll");
        }
        println!("cargo::rustc-link-arg-bins=delayimp.lib");
    }
}
