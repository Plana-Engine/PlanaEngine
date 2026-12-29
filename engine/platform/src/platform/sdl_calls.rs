//! What the `sdl3` crate does not offer of SDL.
#![allow(unsafe_code)]

use std::ffi::{CStr, c_char, c_void};

use sdl3::joystick::JoystickId;
use sdl3::sys;

pub fn joystick_name(id: JoystickId) -> Option<String> {
    // SAFETY: SDL gives null or a text that ends in a NUL and stays valid while this copies it.
    unsafe {
        let name = sys::joystick::SDL_GetJoystickNameForID(sys::joystick::SDL_JoystickID(id.raw()));
        (!name.is_null()).then(|| CStr::from_ptr(name).to_string_lossy().into_owned())
    }
}

/// Throws away what an input method has not finished.
pub fn clear_composition(window: &sdl3::video::Window) {
    // SAFETY: the window lives as long as the borrow.
    unsafe { sys::keyboard::SDL_ClearComposition(window.raw()) };
}

struct ClipboardImage {
    bmp: Vec<u8>,
    png: Vec<u8>,
}

/// SDL calls this when another program pastes.
unsafe extern "C" fn provide_image(
    image: *mut c_void,
    mime_type: *const c_char,
    size: *mut usize,
) -> *const c_void {
    // SAFETY: `image` is the box that `offer_image` gave SDL and that `release_image` has not freed yet; the type is null
    // or a text that ends in a NUL; `size` is SDL's own variable.
    unsafe {
        let image = &*image.cast::<ClipboardImage>();
        let bytes = match (!mime_type.is_null()).then(|| CStr::from_ptr(mime_type).to_bytes()) {
            Some(b"image/bmp") => &image.bmp[..],
            Some(b"image/png") => &image.png[..],
            _ => &[],
        };
        *size = bytes.len();
        if bytes.is_empty() {
            std::ptr::null()
        } else {
            bytes.as_ptr().cast()
        }
    }
}

unsafe extern "C" fn release_image(image: *mut c_void) {
    // SAFETY: SDL calls this once with the box that `offer_image` gave it.
    drop(unsafe { Box::from_raw(image.cast::<ClipboardImage>()) });
}

/// `None` when the clipboard holds nothing of this type.
pub fn clipboard_bytes(_video: &sdl3::VideoSubsystem, mime_type: &CStr) -> Option<Vec<u8>> {
    let mut size = 0;
    // SAFETY: The video subsystem runs, and the type ends in a NUL. SDL gives null or `size` bytes that are ours to free.
    unsafe {
        let data = sys::clipboard::SDL_GetClipboardData(mime_type.as_ptr(), &raw mut size);
        if data.is_null() {
            return None;
        }
        let bytes = std::slice::from_raw_parts(data.cast::<u8>(), size).to_vec();
        sys::stdinc::SDL_free(data);
        Some(bytes).filter(|bytes| !bytes.is_empty())
    }
}

/// Puts a picture on the clipboard; an empty `png` is not offered. SDL's error when it refuses.
pub fn offer_image(
    _video: &sdl3::VideoSubsystem,
    bmp: Vec<u8>,
    png: Vec<u8>,
) -> Result<(), String> {
    let mut types = [c"image/bmp".as_ptr(), c"image/png".as_ptr()];
    let count = if png.is_empty() { 1 } else { 2 };
    let image = Box::into_raw(Box::new(ClipboardImage { bmp, png }));
    // SAFETY: The video subsystem runs, so SDL copies the types and keeps the image, also when it refuses. It frees the
    // image through `release_image` with the next change of the clipboard or when it quits.
    let offered = unsafe {
        sys::clipboard::SDL_SetClipboardData(
            Some(provide_image),
            Some(release_image),
            image.cast(),
            types.as_mut_ptr(),
            count,
        )
    };
    if offered {
        Ok(())
    } else {
        Err(sdl3::get_error().to_string())
    }
}
