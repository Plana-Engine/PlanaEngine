//! A Windows DLL can export 65,535 symbols, and `plana_dylib` exports every function of the engine that is not inlined.
#![cfg(windows)]

use plana_dylib as _;

/// An incremental build, which people use and CI does not, exports up to an eighth more.
const MOST_EXPORTS: u32 = 50_000;

fn u32_at(file: &[u8], place: usize) -> u32 {
    u32::from_le_bytes(file[place..place + 4].try_into().unwrap())
}

/// Reads the number from the export directory of a 64-bit DLL.
fn count_exports(dll: &[u8]) -> u32 {
    let header = u32_at(dll, 0x3C) as usize;
    let section_count = usize::from(dll[header + 6]);
    let section_table = header + 24 + usize::from(dll[header + 20]);
    let directory = u32_at(dll, header + 24 + 112);
    (0..section_count)
        .map(|index| section_table + 40 * index)
        .find_map(|section| {
            let inside = directory.checked_sub(u32_at(dll, section + 12))?;
            let place = u32_at(dll, section + 20) + inside;
            (inside < u32_at(dll, section + 16)).then(|| u32_at(dll, place as usize + 20))
        })
        .expect("a section holds the export directory")
}

#[test]
fn the_engine_library_stays_far_below_the_limit_of_a_windows_dll() {
    let test = std::env::current_exe().unwrap();
    let library = test
        .ancestors()
        .map(|folder| folder.join("plana_dylib.dll"))
        .find(|file| file.exists())
        .expect("cargo builds the library before its tests");
    let count = count_exports(&std::fs::read(&library).unwrap());
    println!("{} exports {count} symbols", library.display());
    assert!(
        count <= MOST_EXPORTS,
        "{} exports {count} symbols; above 65,535 `cargo build` fails on Windows. Look for a crate or a generic type \
         that adds thousands, and see [profile.dev] in Cargo.toml",
        library.display()
    );
}
