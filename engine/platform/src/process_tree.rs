//! A child process with all that it starts, and other processes by number, as each system knows them.

use std::process::{ChildStderr, ChildStdin, ChildStdout};

pub(crate) use system::{ProcessTree, is_running, kill};

/// Where a child reads, writes and reports errors.
pub(crate) type Pipes = (Option<ChildStdin>, Option<ChildStdout>, Option<ChildStderr>);

#[cfg(unix)]
mod system {
    use std::os::unix::process::{CommandExt as _, ExitStatusExt as _};
    use std::process::{Child, Command, ExitStatus};

    use plana_core::error::Result;
    use rustix::process::{
        Pid, Signal, WaitId, WaitIdOptions, kill_process, kill_process_group, waitid,
    };

    use super::Pipes;
    use crate::process::{cannot_start, code_of};

    pub(crate) struct ProcessTree(Child);

    impl ProcessTree {
        pub fn start(mut command: Command) -> Result<Self> {
            command.process_group(0);
            let child = command.spawn();
            Ok(Self(child.map_err(|error| cannot_start(&command, &error))?))
        }
        pub fn take_pipes(&mut self) -> Pipes {
            (
                self.0.stdin.take(),
                self.0.stdout.take(),
                self.0.stderr.take(),
            )
        }

        /// Leaves the child unreaped: until that is done its group's number cannot be used again, so `kill` still
        /// reaches processes that the child started and left behind.
        pub fn exit_code(&mut self) -> Option<i32> {
            let options = WaitIdOptions::EXITED | WaitIdOptions::NOHANG | WaitIdOptions::NOWAIT;
            match waitid(WaitId::Pid(Pid::from_child(&self.0)), options) {
                Ok(status) => {
                    let status = status?;
                    let signal = status.terminating_signal();
                    let raw = signal.unwrap_or_else(|| status.exit_status().unwrap_or(0) << 8);
                    Some(code_of(ExitStatus::from_raw(raw)))
                }
                Err(rustix::io::Errno::INTR) => None,
                Err(_) => Some(-1),
            }
        }

        pub fn kill(&mut self) {
            _ = kill_process_group(Pid::from_child(&self.0), Signal::KILL);
            _ = self.0.wait();
        }
    }

    /// A process that only waits for its parent to ask for the exit code has ended.
    pub(crate) fn is_running(process: u32) -> bool {
        let status = std::fs::read_to_string(format!("/proc/{process}/stat")).unwrap_or_default();
        status
            .rsplit_once(')')
            .is_some_and(|(_, state)| !state.starts_with(" Z"))
    }

    pub(crate) fn kill(process: u32) {
        if let Some(process) = Pid::from_raw(process.cast_signed()) {
            _ = kill_process(process, Signal::KILL);
        }
    }
}

#[cfg(windows)]
mod system {
    #![allow(unsafe_code)]

    use std::os::windows::io::{AsRawHandle as _, FromRawHandle as _, OwnedHandle};
    use std::process::Command;

    use plana_core::error::Result;
    use process_wrap::std::{ChildWrapper, CommandWrap, CreationFlags, JobObject, KillOnDrop};
    use windows_sys::Win32::Foundation::WAIT_TIMEOUT;
    use windows_sys::Win32::System::Threading::{
        OpenProcess, PROCESS_SYNCHRONIZE, PROCESS_TERMINATE, TerminateProcess, WaitForSingleObject,
    };

    use super::Pipes;
    use crate::process::{cannot_start, code_of};

    pub(crate) struct ProcessTree(Box<dyn ChildWrapper>);

    impl ProcessTree {
        pub fn start(command: Command) -> Result<Self> {
            const CREATE_NO_WINDOW: u32 = 0x0800_0000;
            let mut wrap = CommandWrap::from(command);
            wrap.wrap(CreationFlags(CREATE_NO_WINDOW))
                .wrap(KillOnDrop)
                .wrap(JobObject);
            let child = wrap.spawn();
            Ok(Self(
                child.map_err(|error| cannot_start(wrap.command(), &error))?,
            ))
        }
        pub fn take_pipes(&mut self) -> Pipes {
            (
                self.0.stdin().take(),
                self.0.stdout().take(),
                self.0.stderr().take(),
            )
        }
        pub fn exit_code(&mut self) -> Option<i32> {
            // Of the child alone: the job's own answer waits for what the child left behind.
            match self.0.inner_mut().try_wait() {
                Ok(status) => status.map(code_of),
                Err(_) => Some(-1),
            }
        }
        pub fn kill(&mut self) {
            _ = self.0.start_kill();
            _ = self.0.inner_mut().wait();
        }
    }

    fn open(process: u32, access: u32) -> Option<OwnedHandle> {
        // SAFETY: takes no pointers. A handle that is not null is ours alone, so it may be closed by its owner here.
        unsafe {
            let handle = OpenProcess(access, 0, process);
            (!handle.is_null()).then(|| OwnedHandle::from_raw_handle(handle))
        }
    }

    pub(crate) fn is_running(process: u32) -> bool {
        // SAFETY: the handle lives until the call has returned.
        open(process, PROCESS_SYNCHRONIZE).is_some_and(
            |handle| unsafe { WaitForSingleObject(handle.as_raw_handle(), 0) } == WAIT_TIMEOUT,
        )
    }

    pub(crate) fn kill(process: u32) {
        if let Some(handle) = open(process, PROCESS_TERMINATE) {
            // SAFETY: the handle lives until the call has returned.
            unsafe { TerminateProcess(handle.as_raw_handle(), 1) };
        }
    }
}
