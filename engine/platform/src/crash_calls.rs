//! What each system tells of a crash and can do after it.
#![allow(unsafe_code)]

pub(crate) use system::{
    PreparedProgram, end_process, install, is_debugger_present, report_from_this_thread,
    show_notice, write_to_standard_error,
};

/// The handler stays for the rest of the program: dropping it would take it away.
fn keep_handler(handler: Result<crash_handler::CrashHandler, crash_handler::Error>) {
    match handler {
        Ok(handler) => std::mem::forget(handler),
        Err(error) => log::error!("Crashes of this program are not reported: {error}"),
    }
}

#[cfg(unix)]
mod system {
    use std::ffi::{CString, c_char};
    use std::fmt::Write as _;
    use std::fs::File;
    use std::os::fd::{AsRawFd as _, RawFd};
    use std::os::unix::ffi::OsStrExt as _;

    use crash_handler::{CrashEventResult, CrashHandler, make_crash_event};

    use crate::crash::{Relaunch, Report, WriteFrames, report_crash, start_reporting};

    unsafe extern "C" {
        fn backtrace(frames: *mut *mut libc::c_void, size: i32) -> i32;
        fn backtrace_symbols_fd(frames: *const *mut libc::c_void, size: i32, file: RawFd);
        static environ: *const *mut c_char;
    }

    pub(crate) fn install() {
        // The first call loads a library, which uses the heap.
        let _ = capture_frames();
        // SAFETY: the function below neither uses the heap nor takes a lock, as a signal handler must not.
        let event = unsafe {
            make_crash_event(|context| {
                report_signal(context.siginfo.ssi_signo.cast_signed());
                // The signal comes again with the system's own handling, which ends the program.
                CrashEventResult::Handled(true)
            })
        };
        super::keep_handler(CrashHandler::attach(event));
    }

    fn report_signal(signal: i32) {
        if !start_reporting() {
            return;
        }
        let reason = match signal {
            libc::SIGSEGV => "segmentation fault or stack overflow (SIGSEGV)",
            libc::SIGBUS => "bus error (SIGBUS)",
            libc::SIGFPE => "arithmetic error (SIGFPE)",
            libc::SIGILL => "illegal instruction (SIGILL)",
            libc::SIGTRAP => "breakpoint (SIGTRAP)",
            libc::SIGABRT => "abort (SIGABRT)",
            _ => "fatal signal",
        };
        report_from_this_thread(reason, &write_frames);
    }

    pub(crate) fn report_from_this_thread(reason: &str, write_frames: WriteFrames) {
        _ = report_crash(reason, write_frames, None);
    }

    fn capture_frames() -> ([*mut libc::c_void; 64], i32) {
        let mut frames = [std::ptr::null_mut(); 64];
        // SAFETY: writes no more pointers than the size it is given.
        let count = unsafe { backtrace(frames.as_mut_ptr(), 64) };
        (frames, count)
    }

    fn write_frames(report: &mut Report) -> std::fmt::Result {
        let (frames, count) = capture_frames();
        let report_file = report.file.as_ref().map(File::as_raw_fd);
        for file in [Some(libc::STDERR_FILENO), report_file]
            .into_iter()
            .flatten()
        {
            // SAFETY: the first `count` frames were written above, and the file is open.
            unsafe { backtrace_symbols_fd(frames.as_ptr(), count, file) };
        }
        writeln!(
            report,
            "[FATAL][Crash] frames are module(+offset); `addr2line -f -C -e <module> <offset>` gives function and line"
        )
    }

    pub(crate) fn write_to_standard_error(mut bytes: &[u8]) {
        while !bytes.is_empty() {
            // SAFETY: reads only the bytes of the slice.
            let written =
                unsafe { libc::write(libc::STDERR_FILENO, bytes.as_ptr().cast(), bytes.len()) };
            match usize::try_from(written) {
                Ok(written) if written > 0 => bytes = &bytes[written..],
                _ => return,
            }
        }
    }

    pub(crate) fn end_process() -> ! {
        // The crash is reported, and the handler may be held by another thread that waits for the end.
        // SAFETY: gives the signal back to the system.
        unsafe { libc::signal(libc::SIGABRT, libc::SIG_DFL) };
        // Leaves a core dump where the system is asked for one.
        std::process::abort()
    }

    pub(crate) fn is_debugger_present() -> bool {
        false
    }

    pub(crate) fn show_notice(_text: &str, _report: &str) {}

    pub(crate) struct PreparedProgram {
        _texts: Vec<CString>,
        /// To the texts, with a null at the end.
        arguments: Vec<*mut c_char>,
    }

    // SAFETY: the pointers lead to texts of its own, which are only read.
    unsafe impl Send for PreparedProgram {}
    // SAFETY: as above.
    unsafe impl Sync for PreparedProgram {}

    impl PreparedProgram {
        pub fn new(relaunch: &Relaunch) -> Self {
            let program = relaunch.program.as_os_str().as_bytes();
            let arguments = relaunch.arguments.iter().map(String::as_bytes);
            // An argument never holds a zero, where the system would cut it off.
            let texts: Vec<_> = std::iter::once(program)
                .chain(arguments)
                .map(|text| CString::new(text).unwrap_or_default())
                .collect();
            let mut arguments: Vec<_> = texts.iter().map(|text| text.as_ptr().cast_mut()).collect();
            arguments.push(std::ptr::null_mut());
            Self {
                _texts: texts,
                arguments,
            }
        }

        pub fn start(&self) -> std::io::Result<()> {
            // SAFETY: the arguments end with a null and lead to texts that live as long as `self`; the mask is set
            // before it is used. A started process keeps the signal mask, and signals are blocked while one is handled.
            let error = unsafe {
                let mut no_signals = std::mem::zeroed();
                libc::sigemptyset(&raw mut no_signals);
                libc::pthread_sigmask(
                    libc::SIG_SETMASK,
                    &raw const no_signals,
                    std::ptr::null_mut(),
                );
                libc::posix_spawn(
                    &mut 0,
                    self.arguments[0],
                    std::ptr::null(),
                    std::ptr::null(),
                    self.arguments.as_ptr(),
                    environ,
                )
            };
            if error == 0 {
                Ok(())
            } else {
                Err(std::io::Error::from_raw_os_error(error))
            }
        }
    }
}

#[cfg(windows)]
mod system {
    use std::ffi::c_void;
    use std::fmt::Write as _;
    use std::fs::File;
    use std::io::{Error, Write as _};
    use std::os::windows::io::AsRawHandle as _;
    use std::process::Command;

    use crash_handler::{CrashContext, CrashHandler, ExceptionCode, make_crash_event};
    use windows_sys::Win32::Foundation::{
        EXCEPTION_ACCESS_VIOLATION, EXCEPTION_ARRAY_BOUNDS_EXCEEDED, EXCEPTION_BREAKPOINT,
        EXCEPTION_ILLEGAL_INSTRUCTION, EXCEPTION_IN_PAGE_ERROR, EXCEPTION_INT_DIVIDE_BY_ZERO,
        EXCEPTION_PRIV_INSTRUCTION, EXCEPTION_STACK_OVERFLOW, S_FALSE, STATUS_HEAP_CORRUPTION,
    };
    use windows_sys::Win32::System::Diagnostics::Debug::{
        CONTEXT_ALL_AMD64, EXCEPTION_POINTERS, IsDebuggerPresent, IsProcessSnapshotCallback,
        MINIDUMP_CALLBACK_INFORMATION, MINIDUMP_CALLBACK_INPUT, MINIDUMP_CALLBACK_OUTPUT,
        MINIDUMP_EXCEPTION_INFORMATION, MiniDumpWithIndirectlyReferencedMemory,
        MiniDumpWithThreadInfo, MiniDumpWithUnloadedModules, MiniDumpWriteDump, SymCleanup,
        SymInitializeW, SymLoadModuleExW,
    };
    use windows_sys::Win32::System::Diagnostics::ProcessSnapshotting::{
        PSS_CAPTURE_THREAD_CONTEXT, PSS_CAPTURE_THREADS, PSS_CAPTURE_VA_CLONE,
        PSS_CREATE_BREAKAWAY_OPTIONAL, PSS_CREATE_USE_VM_ALLOCATIONS, PssCaptureSnapshot,
        PssFreeSnapshot,
    };
    use windows_sys::Win32::System::LibraryLoader::GetModuleHandleW;
    use windows_sys::Win32::System::RemoteDesktop::{
        WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSSendMessageW,
    };
    use windows_sys::Win32::System::Threading::{GetCurrentProcess, TerminateProcess};
    use windows_sys::Win32::UI::WindowsAndMessaging::{MB_ICONERROR, MB_OK};

    use crate::crash::{Relaunch, Report, WriteFrames, report_crash, start_reporting};

    pub(crate) fn install() {
        load_what_finds_names();
        // SAFETY: the crashed thread goes no further, so nothing uses what the crash left broken. The report itself may
        // fail where the heap is broken; the minidump is written by then.
        let event = unsafe {
            make_crash_event(|context| {
                if start_reporting() {
                    report_exception(context);
                }
                end_process()
            })
        };
        super::keep_handler(CrashHandler::attach(event));
    }

    /// Windows loads libraries with the help of threads that use the heap. After a crash inside the heap, whose lock the
    /// crashed thread keeps, they would wait forever. So the names of one module are looked up before.
    fn load_what_finds_names() {
        let library = windows_sys::w!("ntdll.dll");
        // SAFETY: the texts end with a zero, the module is never unloaded, and nothing else has looked up names yet.
        unsafe {
            let process = GetCurrentProcess();
            if SymInitializeW(process, std::ptr::null(), 0) == 0 {
                return;
            }
            let module = GetModuleHandleW(library);
            SymLoadModuleExW(
                process,
                std::ptr::null_mut(),
                library,
                std::ptr::null(),
                module as u64,
                0,
                std::ptr::null(),
                0,
            );
            SymCleanup(process);
        }
    }

    /// Where the crashed thread was, without the names, which take much stack to find.
    struct Frames {
        addresses: [usize; 64],
        count: usize,
    }

    impl Frames {
        fn of_this_thread() -> Self {
            let mut frames = Self {
                addresses: [0; 64],
                count: 0,
            };
            // SAFETY: walks only this thread's stack, which needs no lock.
            unsafe {
                backtrace::trace_unsynchronized(|frame| {
                    frames.addresses[frames.count] = frame.ip() as usize;
                    frames.count += 1;
                    frames.count < frames.addresses.len()
                });
            }
            frames
        }

        fn write(&self, report: &mut Report) -> std::fmt::Result {
            for (index, address) in self.addresses[..self.count].iter().enumerate() {
                write!(report, "  #{index:<2} 0x{address:x}")?;
                let mut written = Ok(());
                backtrace::resolve(*address as *mut c_void, |symbol| {
                    let name = symbol.name();
                    written = name.map_or(Ok(()), |name| write!(report, " {name:#}"));
                    if let (Some(file), Some(line)) = (symbol.filename(), symbol.lineno()) {
                        written =
                            written.and_then(|()| write!(report, " ({}:{line})", file.display()));
                    }
                });
                written?;
                writeln!(report)?;
            }
            Ok(())
        }
    }

    /// The exception of the thread with this number, for the minidump.
    #[derive(Clone, Copy)]
    struct Crash {
        thread: u32,
        exception: *mut EXCEPTION_POINTERS,
    }

    // SAFETY: the crashed thread waits while another one reads its exception.
    unsafe impl Send for Crash {}
    // SAFETY: as above.
    unsafe impl Sync for Crash {}

    fn report_exception(context: &CrashContext) {
        let frames = Frames::of_this_thread();
        let crash = Crash {
            thread: context.thread_id,
            exception: context.exception_pointers.cast_mut().cast(),
        };
        let reason = describe(context.exception_code, crash.exception);
        let report = || {
            let write_dump = |path: &str| write_minidump(path, Some(crash));
            _ = report_crash(&reason, &|report| frames.write(report), Some(&write_dump));
        };
        if context.exception_code == EXCEPTION_STACK_OVERFLOW {
            // There is no stack left here. Other crashes stay on their thread, which may hold the heap's lock.
            std::thread::scope(|scope| {
                scope.spawn(report);
            });
        } else {
            report();
        }
    }

    fn describe(code: i32, exception: *const EXCEPTION_POINTERS) -> String {
        let name = match code {
            EXCEPTION_ACCESS_VIOLATION | EXCEPTION_IN_PAGE_ERROR => {
                return describe_access(exception);
            }
            EXCEPTION_BREAKPOINT => "breakpoint",
            EXCEPTION_STACK_OVERFLOW => "stack overflow",
            EXCEPTION_INT_DIVIDE_BY_ZERO => "integer divide by zero",
            EXCEPTION_ILLEGAL_INSTRUCTION => "illegal instruction",
            EXCEPTION_ARRAY_BOUNDS_EXCEEDED => "array bounds exceeded",
            EXCEPTION_PRIV_INSTRUCTION => "privileged instruction",
            STATUS_HEAP_CORRUPTION => "heap corruption",
            code if code == ExceptionCode::Abort as i32 => "abort() called",
            code if code == ExceptionCode::InvalidParameter as i32 => {
                "invalid parameter passed to a C runtime function"
            }
            code if code == ExceptionCode::Purecall as i32 => "pure virtual function called",
            code => return format!("exception 0x{code:08x}"),
        };
        name.to_owned()
    }

    fn describe_access(exception: *const EXCEPTION_POINTERS) -> String {
        // SAFETY: the system gives the record with every exception, and it lives until the handler returns.
        let information = unsafe { (*(*exception).ExceptionRecord).ExceptionInformation };
        let operation = match information[0] {
            1 => "write",
            8 => "execute",
            _ => "read",
        };
        format!(
            "access violation ({operation} of address 0x{:x})",
            information[1]
        )
    }

    pub(crate) fn report_from_this_thread(reason: &str, write_frames: WriteFrames) {
        let write_dump = |path: &str| write_minidump(path, None);
        _ = report_crash(reason, write_frames, Some(&write_dump));
    }

    /// Of a copy of the process: to look at the process itself Windows stops its other threads, and waits forever where one
    /// of them holds the heap's lock.
    fn write_minidump(path: &str, crash: Option<Crash>) -> std::io::Result<()> {
        let file = File::create(path)?;
        let exception = crash.map(|crash| MINIDUMP_EXCEPTION_INFORMATION {
            ThreadId: crash.thread,
            ExceptionPointers: crash.exception,
            ClientPointers: 0,
        });
        let exception = exception
            .as_ref()
            .map_or(std::ptr::null(), std::ptr::from_ref);
        let kind = MiniDumpWithIndirectlyReferencedMemory
            | MiniDumpWithThreadInfo
            | MiniDumpWithUnloadedModules;
        let of_a_snapshot = MINIDUMP_CALLBACK_INFORMATION {
            CallbackRoutine: Some(say_that_it_is_a_snapshot),
            CallbackParam: std::ptr::null_mut(),
        };
        let mut snapshot = std::ptr::null_mut();
        // SAFETY: the file and what the pointers lead to live until the calls have returned.
        unsafe {
            let error = PssCaptureSnapshot(
                GetCurrentProcess(),
                PSS_CAPTURE_VA_CLONE
                    | PSS_CAPTURE_THREADS
                    | PSS_CAPTURE_THREAD_CONTEXT
                    | PSS_CREATE_BREAKAWAY_OPTIONAL
                    | PSS_CREATE_USE_VM_ALLOCATIONS,
                CONTEXT_ALL_AMD64,
                &raw mut snapshot,
            );
            if error != 0 {
                return Err(Error::from_raw_os_error(error.cast_signed()));
            }
            let written = MiniDumpWriteDump(
                snapshot,
                std::process::id(),
                file.as_raw_handle(),
                kind,
                exception,
                std::ptr::null(),
                &raw const of_a_snapshot,
            );
            let error = Error::last_os_error();
            PssFreeSnapshot(GetCurrentProcess(), snapshot);
            if written == 0 { Err(error) } else { Ok(()) }
        }
    }

    unsafe extern "system" fn say_that_it_is_a_snapshot(
        _: *mut c_void,
        question: *const MINIDUMP_CALLBACK_INPUT,
        answer: *mut MINIDUMP_CALLBACK_OUTPUT,
    ) -> i32 {
        // SAFETY: Windows gives both for the time of the call.
        unsafe {
            if (*question).CallbackType == IsProcessSnapshotCallback as u32 {
                (*answer).Anonymous.Status = S_FALSE;
            }
        }
        1
    }

    pub(crate) fn write_to_standard_error(bytes: &[u8]) {
        _ = std::io::stderr().write_all(bytes);
    }

    pub(crate) fn end_process() -> ! {
        // SAFETY: takes no pointers. Nothing of a crashed program runs any more, not even what runs at its exit.
        unsafe { TerminateProcess(GetCurrentProcess(), 3) };
        std::process::abort()
    }

    pub(crate) fn is_debugger_present() -> bool {
        // SAFETY: only asks the system.
        unsafe { IsDebuggerPresent() != 0 }
    }

    /// Windows shows the box for the process, which ends without waiting for an answer.
    pub(crate) fn show_notice(text: &str, report: &str) {
        let title: Vec<u16> = "Plana Engine".encode_utf16().collect();
        let text: Vec<u16> = format!("{text}\n\n{report}").encode_utf16().collect();
        let size_bytes = |text: &[u16]| size_of_val(text) as u32;
        // SAFETY: the texts live until the call has returned, and their sizes are their own.
        unsafe {
            WTSSendMessageW(
                WTS_CURRENT_SERVER_HANDLE,
                WTS_CURRENT_SESSION,
                title.as_ptr(),
                size_bytes(&title),
                text.as_ptr(),
                size_bytes(&text),
                MB_OK | MB_ICONERROR,
                0,
                &mut 0,
                0,
            );
        }
    }

    pub(crate) struct PreparedProgram(Relaunch);

    impl PreparedProgram {
        pub fn new(relaunch: &Relaunch) -> Self {
            Self(relaunch.clone())
        }
        pub fn start(&self) -> std::io::Result<()> {
            Command::new(&self.0.program)
                .args(&self.0.arguments)
                .spawn()
                .map(|_| ())
        }
    }
}
