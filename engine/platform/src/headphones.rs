//! Whether the computer says that its sound goes to headphones.
#![allow(unsafe_code)]

/// Of the default output. False when the computer does not say.
#[cfg(windows)]
pub fn default_output_is_headphones() -> bool {
    use windows::Win32::Media::Audio::{EndpointFormFactor, Headphones, Headset};

    let form = default_output_form().map(|form| EndpointFormFactor(form as i32));
    form.is_ok_and(|form| form == Headphones || form == Headset)
}

#[cfg(windows)]
fn default_output_form() -> windows::core::Result<u32> {
    use windows::Win32::Media::Audio::{
        IMMDeviceEnumerator, MMDeviceEnumerator, PKEY_AudioEndpoint_FormFactor, eConsole, eRender,
    };
    use windows::Win32::System::Com::{
        CLSCTX_INPROC_SERVER, COINIT_APARTMENTTHREADED, CoCreateInstance, CoInitializeEx,
        CoUninitialize, STGM_READ,
    };

    struct ComInUse;
    impl Drop for ComInUse {
        fn drop(&mut self) {
            // SAFETY: it is made only after a `CoInitializeEx` of this thread that succeeded, and is dropped after all
            // objects that were made since.
            unsafe { CoUninitialize() };
        }
    }

    // SAFETY: no pointer goes in. When the thread already uses COM in another way, this fails and COM works all the same.
    let _com = unsafe { CoInitializeEx(None, COINIT_APARTMENTTHREADED) }
        .is_ok()
        .then_some(ComInUse);
    // SAFETY: this thread uses COM, and the `windows` crate counts the references to the objects.
    unsafe {
        let devices: IMMDeviceEnumerator =
            CoCreateInstance(&MMDeviceEnumerator, None, CLSCTX_INPROC_SERVER)?;
        let device = devices.GetDefaultAudioEndpoint(eRender, eConsole)?;
        let form = device
            .OpenPropertyStore(STGM_READ)?
            .GetValue(&PKEY_AudioEndpoint_FormFactor)?;
        u32::try_from(&form)
    }
}

/// Of the default output. False when the computer does not say.
#[cfg(not(windows))]
pub fn default_output_is_headphones() -> bool {
    false
}
