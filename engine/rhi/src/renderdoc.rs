//! RenderDoc, a program that records everything a frame does on the graphics card. It loads itself into the engine when
//! the engine is started from it, and is not looked for otherwise.
#![allow(unsafe_code)]

use std::ffi::{CString, c_char, c_int, c_void};
use std::path::{Path, PathBuf};
use std::ptr::null_mut;
use std::sync::OnceLock;

use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use renderdoc_sys::{RENDERDOC_API_1_4_1, eRENDERDOC_API_Version_1_4_1};

fn failed(message: impl Into<String>) -> Error {
    Error::new(ErrorCode::Internal, message)
}

#[cfg(windows)]
fn loaded_library() -> Option<libloading::Library> {
    let library = libloading::os::windows::Library::open_already_loaded("renderdoc.dll");
    library.ok().map(Into::into)
}

#[cfg(not(windows))]
fn loaded_library() -> Option<libloading::Library> {
    use libloading::os::unix::{Library, RTLD_NOW};
    const RTLD_NOLOAD: c_int = 4;
    // SAFETY: loads nothing, so no code of the library runs.
    let library = unsafe { Library::open(Some("librenderdoc.so"), RTLD_NOW | RTLD_NOLOAD) };
    library.ok().map(Into::into)
}

/// `None` when the engine was not started from RenderDoc.
fn attached() -> Option<&'static RENDERDOC_API_1_4_1> {
    type GetApi = unsafe extern "C" fn(u32, *mut *mut c_void) -> c_int;
    static FOUND: OnceLock<Option<&'static RENDERDOC_API_1_4_1>> = OnceLock::new();
    *FOUND.get_or_init(|| {
        let library = loaded_library()?;
        // SAFETY: the name and the type are those of RenderDoc's interface. The table that it gives for this version
        // stays as long as the library, which is never unloaded.
        unsafe {
            let get_api = library.get::<GetApi>(b"RENDERDOC_GetAPI\0").ok()?;
            let mut table = null_mut();
            let is_known = get_api(eRENDERDOC_API_Version_1_4_1, &raw mut table) == 1;
            let table = table.cast::<RENDERDOC_API_1_4_1>().as_ref();
            std::mem::forget(library);
            table.filter(|_| is_known)
        }
    })
}

/// Shaders and passes then carry their names and source.
pub fn is_attached() -> bool {
    attached().is_some()
}

/// Records what is drawn meanwhile. `file` has no ending: RenderDoc adds its own to the name. Returns the written file.
pub fn capture(file: &Path, draw: impl FnOnce() -> Result<()>) -> Result<PathBuf> {
    let Some(api) = attached() else {
        return Err(Error::refused(
            "RenderDoc is not attached; start the engine from it: `renderdoccmd capture --opt-hook-children \
             <plana program> <its options>`, or 'Launch Application' in RenderDoc",
        ));
    };
    let template = file.to_str().and_then(|file| CString::new(file).ok());
    let template = template
        .ok_or_else(|| Error::invalid(format!("RenderDoc cannot write {}", file.display())))?;
    let (Some(set_file), Some(start), Some(end)) = (
        // SAFETY: the interface has this function under both names.
        unsafe { api.__bindgen_anon_2.SetCaptureFilePathTemplate },
        api.StartFrameCapture,
        api.EndFrameCapture,
    ) else {
        return Err(failed("this RenderDoc lacks a function"));
    };
    // SAFETY: the text lives through the call. Null stands for the only device and any window.
    unsafe {
        set_file(template.as_ptr());
        start(null_mut(), null_mut());
    }
    let drawn = draw();
    // SAFETY: ends what was started above.
    let is_written = unsafe { end(null_mut(), null_mut()) } == 1;
    drawn?;
    if !is_written {
        return Err(failed(
            "RenderDoc did not record the frame; its log tells why",
        ));
    }
    newest_capture(api).context("RenderDoc does not tell where the capture is")
}

fn newest_capture(api: &RENDERDOC_API_1_4_1) -> Result<PathBuf> {
    let (Some(count), Some(get)) = (api.GetNumCaptures, api.GetCapture) else {
        return Err(failed("this RenderDoc lacks a function"));
    };
    // SAFETY: asks for the length first, and then hands over a text of that length.
    unsafe {
        let newest = count().checked_sub(1);
        let newest = newest.ok_or_else(|| failed("it has none"))?;
        let mut length = 0;
        if get(newest, null_mut(), &raw mut length, null_mut()) != 1 {
            return Err(failed("it has none"));
        }
        let mut path = vec![0_u8; length as usize];
        get(
            newest,
            path.as_mut_ptr().cast::<c_char>(),
            &raw mut length,
            null_mut(),
        );
        path.retain(|&letter| letter != 0);
        let path = String::from_utf8(path).map_err(|error| failed(error.to_string()))?;
        Ok(path.into())
    }
}
