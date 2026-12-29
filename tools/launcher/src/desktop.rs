//! What the installer and the launcher ask of Windows: folders, shortcuts, the list of installed apps, their window.
#![allow(
    unsafe_code,
    reason = "Windows offers these as C and COM functions only"
)]

use std::ffi::OsString;
use std::os::windows::ffi::OsStringExt as _;
use std::os::windows::process::CommandExt as _;
use std::path::{Path, PathBuf};
use std::process::Command;

use plana_core::error::{Error, ErrorCode, Result};
use plana_platform::disk::path_text;
use plana_platform::known_games::PROJECT_EXTENSION;
use tao::platform::windows::WindowExtWindows as _;
use tao::window::Window;
use webview2_com::Microsoft::Web::WebView2::Win32::{
    COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED,
    COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED,
};
use webview2_com::ProcessFailedEventHandler;
use windows::Win32::Foundation::{
    CloseHandle, ERROR_ALREADY_EXISTS, HANDLE, HLOCAL, HWND, LocalFree, RECT, WAIT_OBJECT_0,
};
use windows::Win32::Graphics::Dwm::{
    DWMWA_WINDOW_CORNER_PREFERENCE, DWMWCP_ROUND, DwmSetWindowAttribute,
};
use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIFactory1};
use windows::Win32::Graphics::Gdi::{
    CLEARTYPE_QUALITY, CLIP_DEFAULT_PRECIS, CreateFontW, DEFAULT_CHARSET, DT_CENTER, DT_SINGLELINE,
    DT_VCENTER, DeleteObject, DrawTextW, GetDC, OUT_DEFAULT_PRECIS, ReleaseDC, SelectObject,
    SetBkMode, SetTextColor, TRANSPARENT, UpdateWindow,
};
use windows::Win32::Security::Authorization::{
    ConvertSidToStringSidW, ConvertStringSecurityDescriptorToSecurityDescriptorW, SDDL_REVISION_1,
    SE_FILE_OBJECT, SetNamedSecurityInfoW,
};
use windows::Win32::Security::{
    DACL_SECURITY_INFORMATION, GetSecurityDescriptorDacl, GetSecurityDescriptorOwner,
    GetTokenInformation, OWNER_SECURITY_INFORMATION, PROTECTED_DACL_SECURITY_INFORMATION,
    PSECURITY_DESCRIPTOR, PSID, SECURITY_ATTRIBUTES, TOKEN_QUERY, TOKEN_USER, TokenUser,
};
use windows::Win32::Storage::FileSystem::{CreateDirectoryW, GetDiskFreeSpaceExW};
use windows::Win32::System::Com::{
    CLSCTX_INPROC_SERVER, COINIT_APARTMENTTHREADED, CoCreateInstance, CoInitializeEx,
    CoTaskMemFree, IPersistFile,
};
use windows::Win32::System::LibraryLoader::{
    LOAD_LIBRARY_SEARCH_SYSTEM32, SetDefaultDllDirectories,
};
use windows::Win32::System::Threading::{
    GetCurrentProcess, OpenProcess, OpenProcessToken, PROCESS_SYNCHRONIZE, WaitForSingleObject,
};
use windows::Win32::UI::Shell::{
    FOLDERID_Desktop, FOLDERID_LocalAppData, FOLDERID_Programs, FOLDERID_System, IShellLinkW,
    KF_FLAG_DEFAULT, SHCNE_ASSOCCHANGED, SHCNF_IDLIST, SHChangeNotify, SHGetKnownFolderPath,
    ShellExecuteW, ShellLink,
};
use windows::Win32::UI::WindowsAndMessaging::{
    FindWindowW, GetClientRect, GetWindowThreadProcessId, IsWindow, SW_RESTORE, SW_SHOWNORMAL,
    SetForegroundWindow, ShowWindow,
};
use windows::core::{BOOL, GUID, HSTRING, Interface as _, PCWSTR, PWSTR, w};
use windows_registry::CURRENT_USER;
use wry::{WebView, WebViewExtWindows as _};

use crate::session::{LAUNCHER_FILE_NAME, replaced_launcher_program};
use crate::window::TITLE;

/// Launchers of every version bring each other to the front by this name.
pub const WINDOW_CLASS: &str = "PlanaLauncherWindow";
const UNINSTALL_KEY: &str = r"Software\Microsoft\Windows\CurrentVersion\Uninstall\PlanaEngine";
/// What Windows knows of the programs that open files, for this user.
const FILE_KINDS_KEY: &str = r"Software\Classes";
const GAME_FILE_KIND: &str = "PlanaEngine.Game";
const DEFAULT_INSTALL_FOLDER: &str = r"C:\Plana";

fn failed(what: &str, error: &windows::core::Error) -> Error {
    Error::new(ErrorCode::IoFailed, format!("{what}: {error}"))
}

/// Call first: the installer runs from the downloads folder, where any web page can leave a DLL.
pub fn take_libraries_from_the_system_only() {
    // SAFETY: takes no pointer.
    _ = unsafe { SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32) };
}

fn known_folder(id: &GUID) -> PathBuf {
    // SAFETY: Windows gives a text that ends with 0, or an error, and wants the text back.
    unsafe {
        let Ok(text) = SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, None) else {
            return PathBuf::new();
        };
        let folder = PathBuf::from(OsString::from_wide(text.as_wide()));
        CoTaskMemFree(Some(text.as_ptr().cast()));
        folder
    }
}

/// `None` when this PC has no drive C.
pub fn default_install_folder() -> Option<PathBuf> {
    let folder = Path::new(DEFAULT_INSTALL_FOLDER);
    folder.ancestors().last()?.exists().then(|| folder.into())
}

/// Every user can write here.
pub fn fallback_install_folder() -> PathBuf {
    known_folder(&FOLDERID_LocalAppData).join(r"Programs\PlanaEngine")
}

/// Of WebView2.
pub fn launcher_data_folder() -> PathBuf {
    known_folder(&FOLDERID_LocalAppData).join("PlanaLauncher")
}

/// A folder where only this user, administrators and the system can read and write. One in the root of a drive would let
/// every user of the PC change the programs in it.
pub fn make_private_folder(folder: &Path) -> Result<()> {
    if let Some(parent) = folder.parent() {
        std::fs::create_dir_all(parent)
            .map_err(|error| Error::new(ErrorCode::IoFailed, error.to_string()))?;
    }
    let made = current_user().and_then(|user| {
        let everything = "OICI;FA;;";
        let rights =
            format!("O:{user}D:P(A;{everything};{user})(A;{everything};BA)(A;{everything};SY)");
        make_folder_with_rights(&HSTRING::from(folder), &HSTRING::from(rights))
    });
    made.map_err(|error| failed(&format!("cannot make {}", path_text(folder)), &error))
}

/// As the text Windows uses for a user in a list of rights.
fn current_user() -> windows::core::Result<String> {
    // SAFETY: the buffer has the alignment and the size that Windows asks for, and the texts it gives are copied before
    // they are given back.
    unsafe {
        let mut token = HANDLE::default();
        OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw mut token)?;
        let mut user = [0_u64; 32];
        let mut size = 0;
        let read = GetTokenInformation(
            token,
            TokenUser,
            Some(user.as_mut_ptr().cast()),
            size_of_val(&user) as u32,
            &raw mut size,
        );
        _ = CloseHandle(token);
        read?;
        let mut text = PWSTR::null();
        let id = (*user.as_ptr().cast::<TOKEN_USER>()).User.Sid;
        ConvertSidToStringSidW(id, &raw mut text)?;
        let name = text.to_string();
        LocalFree(Some(HLOCAL(text.as_ptr().cast())));
        Ok(name?)
    }
}

fn make_folder_with_rights(folder: &HSTRING, rights: &HSTRING) -> windows::core::Result<()> {
    // SAFETY: the descriptor lives until all calls that use it or its parts are done.
    unsafe {
        let mut descriptor = PSECURITY_DESCRIPTOR::default();
        ConvertStringSecurityDescriptorToSecurityDescriptorW(
            rights,
            SDDL_REVISION_1,
            &raw mut descriptor,
            None,
        )?;
        let attributes = SECURITY_ATTRIBUTES {
            nLength: size_of::<SECURITY_ATTRIBUTES>() as u32,
            lpSecurityDescriptor: descriptor.0,
            bInheritHandle: BOOL(0),
        };
        let mut made = CreateDirectoryW(folder, Some(&raw const attributes));
        if made == Err(ERROR_ALREADY_EXISTS.into()) {
            made = set_rights(folder, descriptor);
        }
        LocalFree(Some(HLOCAL(descriptor.0)));
        made
    }
}

/// # Safety
/// `descriptor` names an owner and a list of rights.
unsafe fn set_rights(
    folder: &HSTRING,
    descriptor: PSECURITY_DESCRIPTOR,
) -> windows::core::Result<()> {
    let (mut owner, mut rights) = (PSID::default(), std::ptr::null_mut());
    let mut is_default = BOOL(0);
    let mut has_rights = BOOL(0);
    // SAFETY: the parts point into the descriptor, which the caller keeps.
    unsafe {
        GetSecurityDescriptorOwner(descriptor, &raw mut owner, &raw mut is_default)?;
        GetSecurityDescriptorDacl(
            descriptor,
            &raw mut has_rights,
            &raw mut rights,
            &raw mut is_default,
        )?;
        SetNamedSecurityInfoW(
            folder,
            SE_FILE_OBJECT,
            OWNER_SECURITY_INFORMATION
                | DACL_SECURITY_INFORMATION
                | PROTECTED_DACL_SECURITY_INFORMATION,
            Some(owner),
            None,
            Some(rights),
            None,
        )
        .ok()
    }
}

/// Where Windows' list of installed apps says the engine is.
pub fn find_install_folder() -> Option<PathBuf> {
    let key = CURRENT_USER.open(UNINSTALL_KEY).ok()?;
    key.get_string("InstallLocation").ok().map(PathBuf::from)
}

fn shortcuts() -> [PathBuf; 2] {
    [&FOLDERID_Desktop, &FOLDERID_Programs]
        .map(|folder| known_folder(folder).join(format!("{TITLE}.lnk")))
}

/// Adds the engine to Windows' list of installed apps and makes the shortcuts.
pub fn register_install(folder: &Path) -> Result<()> {
    let launcher = folder.join(LAUNCHER_FILE_NAME);
    let list = || {
        let key = CURRENT_USER.create(UNINSTALL_KEY)?;
        key.set_string("DisplayName", TITLE)?;
        key.set_hstring("DisplayIcon", &HSTRING::from(launcher.as_path()))?;
        key.set_string("Publisher", "Plana Engine")?;
        key.set_hstring("InstallLocation", &HSTRING::from(folder))?;
        let uninstall = format!("\"{}\" --uninstall", launcher.display());
        key.set_string("UninstallString", uninstall)?;
        key.set_u32("NoModify", 1)?;
        key.set_u32("NoRepair", 1)
    };
    list().map_err(|error| failed("cannot register the installation", &error))?;
    for shortcut in shortcuts() {
        create_shortcut(&shortcut, &launcher)
            .map_err(|error| failed("cannot create a shortcut", &error))?;
    }
    Ok(())
}

/// Completes the entry in Windows' list of installed apps, which `register_install` makes before anything is unpacked.
pub fn list_version_and_size(version: &str, bytes: u64) -> Result<()> {
    let list = || {
        let key = CURRENT_USER.create(UNINSTALL_KEY)?;
        key.set_string("DisplayVersion", version)?;
        // Windows wants KB.
        key.set_u32(
            "EstimatedSize",
            u32::try_from(bytes / 1024).unwrap_or(u32::MAX),
        )
    };
    list().map_err(|error| failed("cannot list the version", &error))
}

/// A double-click on a game's `.plana` file starts the launcher with it. Every launcher calls this as it starts, because
/// an update brings no installer.
pub fn register_game_files(launcher: &Path) -> Result<()> {
    let kind_key = format!(r"{FILE_KINDS_KEY}\{GAME_FILE_KIND}");
    let command_key = format!(r"{kind_key}\shell\open\command");
    let command = format!("\"{}\" \"%1\"", launcher.display());
    let present = CURRENT_USER
        .open(&command_key)
        .and_then(|key| key.get_string(""));
    if present.is_ok_and(|present| present == command) {
        return Ok(());
    }
    let register = || {
        let kind = CURRENT_USER.create(&kind_key)?;
        kind.set_string("", "프라나 엔진 게임")?;
        let icon = kind.create("DefaultIcon")?;
        icon.set_string("", format!("\"{}\",0", launcher.display()))?;
        let extension = format!(r"{FILE_KINDS_KEY}\.{PROJECT_EXTENSION}");
        CURRENT_USER
            .create(extension)?
            .set_string("", GAME_FILE_KIND)?;
        // Last: with it everything is there.
        CURRENT_USER.create(&command_key)?.set_string("", &command)
    };
    register().map_err(|error| failed("cannot register the files of games", &error))?;
    tell_file_kinds_changed();
    Ok(())
}

fn tell_file_kinds_changed() {
    // SAFETY: this event takes no items.
    unsafe { SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, None, None) };
}

fn create_shortcut(shortcut: &Path, program: &Path) -> windows::core::Result<()> {
    // SAFETY: every text lives until its call returns.
    unsafe {
        _ = CoInitializeEx(None, COINIT_APARTMENTTHREADED);
        let link: IShellLinkW = CoCreateInstance(&ShellLink, None, CLSCTX_INPROC_SERVER)?;
        link.SetPath(&HSTRING::from(program))?;
        if let Some(folder) = program.parent() {
            link.SetWorkingDirectory(&HSTRING::from(folder))?;
        }
        link.cast::<IPersistFile>()?
            .Save(&HSTRING::from(shortcut), true)
    }
}

pub fn unregister_install() {
    for shortcut in shortcuts() {
        _ = std::fs::remove_file(shortcut);
    }
    _ = CURRENT_USER.remove_tree(UNINSTALL_KEY);
    for kind in [GAME_FILE_KIND, &format!(".{PROJECT_EXTENSION}")] {
        _ = CURRENT_USER.remove_tree(format!(r"{FILE_KINDS_KEY}\{kind}"));
    }
    tell_file_kinds_changed();
}

/// A running program cannot delete its own file, so a hidden cmd does it a few seconds later. It takes the paths from
/// its environment: no character of a path is then read as part of the command.
pub fn delete_launcher_after_exit(install_folder: &Path) {
    const CREATE_NO_WINDOW: u32 = 0x0800_0000;
    let launcher = install_folder.join(LAUNCHER_FILE_NAME);
    let system = known_folder(&FOLDERID_System);
    let started = Command::new(system.join("cmd.exe"))
        .raw_arg(
            "/d /c ping -n 4 127.0.0.1 >nul & del /q \"%PLANA_LAUNCHER%\" \"%PLANA_OLD_LAUNCHER%\" & \
             rmdir /s /q \"%PLANA_LAUNCHER_DATA%\" & rmdir \"%PLANA_INSTALL_FOLDER%\"",
        )
        .env("PLANA_OLD_LAUNCHER", replaced_launcher_program(&launcher))
        .env("PLANA_LAUNCHER", launcher)
        .env("PLANA_LAUNCHER_DATA", launcher_data_folder())
        .env("PLANA_INSTALL_FOLDER", install_folder)
        .current_dir(system)
        .creation_flags(CREATE_NO_WINDOW)
        .spawn();
    if let Err(error) = started {
        log::error!("The launcher stays: {error}");
    }
}

/// Of the drive that `folder` is on. The folder does not have to exist yet.
pub fn free_bytes(folder: &Path) -> u64 {
    let drive = folder.ancestors().last().unwrap_or(folder);
    let mut bytes = 0;
    // SAFETY: the text lives until the call returns.
    let asked =
        unsafe { GetDiskFreeSpaceExW(&HSTRING::from(drive), Some(&raw mut bytes), None, None) };
    asked.map_or(0, |()| bytes)
}

/// Opens a folder, a web page or a page of the Windows settings.
pub fn open_in_shell(target: impl Into<HSTRING>) {
    let target = target.into();
    // SAFETY: the texts live until the call returns.
    unsafe {
        ShellExecuteW(
            None,
            w!("open"),
            &target,
            PCWSTR::null(),
            PCWSTR::null(),
            SW_SHOWNORMAL,
        );
    }
}

#[derive(Clone, Debug)]
pub struct GraphicsAdapter {
    pub name: String,
    /// Where its driver is updated.
    pub driver_page: &'static str,
}

pub fn find_graphics_adapter() -> GraphicsAdapter {
    let describe = || {
        // SAFETY: plain calls of objects that Windows made.
        unsafe {
            let factory: IDXGIFactory1 = CreateDXGIFactory1()?;
            factory.EnumAdapters1(0)?.GetDesc1()
        }
    };
    let description = describe().unwrap_or_default();
    let name = String::from_utf16_lossy(&description.Description);
    GraphicsAdapter {
        name: name.trim_end_matches('\0').to_owned(),
        driver_page: match description.VendorId {
            0x10DE => "https://www.nvidia.com/ko-kr/drivers/",
            0x1002 => "https://www.amd.com/en/support/download/drivers.html",
            0x8086 => "https://www.intel.com/content/www/us/en/support/detect.html",
            _ => "ms-settings:windowsupdate",
        },
    }
}

/// Whether an installer or a launcher is open, which then comes to the front.
///
/// One that starts its newer launcher still has its window until it ends, so this waits for that a moment.
pub fn focus_open_window() -> bool {
    const LONGEST_END_MS: u32 = 3000;
    // SAFETY: the text and the process id live until the calls return, the process is closed once, and a window that
    // is gone by then only makes a call fail.
    unsafe {
        while let Ok(window) = FindWindowW(&HSTRING::from(WINDOW_CLASS), None) {
            _ = ShowWindow(window, SW_RESTORE);
            _ = SetForegroundWindow(window);
            let mut id = 0;
            GetWindowThreadProcessId(window, Some(&raw mut id));
            let Ok(process) = OpenProcess(PROCESS_SYNCHRONIZE, false, id) else {
                return IsWindow(Some(window)).as_bool();
            };
            let waited = WaitForSingleObject(process, LONGEST_END_MS);
            _ = CloseHandle(process);
            if waited != WAIT_OBJECT_0 {
                return true;
            }
        }
    }
    false
}

fn handle(window: &Window) -> HWND {
    HWND(window.hwnd() as *mut _)
}

/// Windows 11 rounds the corners; Windows 10 refuses, which leaves them square.
pub fn round_corners(window: &Window) {
    let corners = DWMWCP_ROUND;
    // SAFETY: the value lives until the call returns and has the size given.
    _ = unsafe {
        DwmSetWindowAttribute(
            handle(window),
            DWMWA_WINDOW_CORNER_PREFERENCE,
            (&raw const corners).cast(),
            size_of_val(&corners) as u32,
        )
    };
}

/// What the window shows until the page covers it.
pub fn paint_text(window: &Window, text: &str) {
    let window = handle(window);
    let mut text: Vec<u16> = text.encode_utf16().collect();
    // SAFETY: the window is ours and open, and what is taken from Windows is given back.
    unsafe {
        // First the background, which would cover the text.
        _ = UpdateWindow(window);
        let mut area = RECT::default();
        _ = GetClientRect(window, &raw mut area);
        let canvas = GetDC(Some(window));
        let font = CreateFontW(
            -area.bottom / 36,
            0,
            0,
            0,
            400,
            0,
            0,
            0,
            DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY,
            0,
            w!("Malgun Gothic"),
        );
        let previous = SelectObject(canvas, font.into());
        SetBkMode(canvas, TRANSPARENT);
        SetTextColor(canvas, windows::Win32::Foundation::COLORREF(0x00E0_D6D9));
        let place = DT_CENTER | DT_VCENTER | DT_SINGLELINE;
        DrawTextW(canvas, &mut text, &raw mut area, place);
        SelectObject(canvas, previous);
        _ = DeleteObject(font.into());
        ReleaseDC(Some(window), canvas);
    }
}

/// Calls `act` when the page is gone for good. WebView2 restarts its other processes by itself.
pub fn on_browser_failure(view: &WebView, act: impl Fn() + 'static) {
    let handler = ProcessFailedEventHandler::create(Box::new(move |_, event| {
        let mut kind = COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;
        if let Some(event) = event {
            // SAFETY: `kind` lives until the call returns.
            unsafe { event.ProcessFailedKind(&raw mut kind)? };
        }
        if [
            COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED,
            COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED,
        ]
        .contains(&kind)
        {
            act();
        }
        Ok(())
    }));
    let mut registration = 0;
    // SAFETY: WebView2 keeps the handler as long as it needs it.
    _ = unsafe {
        view.webview()
            .add_ProcessFailed(&handler, &raw mut registration)
    };
}

pub fn show_error(text: &str) {
    rfd::MessageDialog::new()
        .set_level(rfd::MessageLevel::Error)
        .set_title(TITLE)
        .set_description(text)
        .show();
}
