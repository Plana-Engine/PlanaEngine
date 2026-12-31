//! How long a thread really ran on a processor, and which threads go first. The rest of the time that passed it waited,
//! or the system ran others.

#![allow(unsafe_code)]

/// Both in the same unit, which only the share of one in the other is good for.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ThreadMoment {
    ran: u64,
    passed: u64,
}

impl ThreadMoment {
    /// Of the calling thread.
    pub fn now() -> Self {
        system::now()
    }

    /// Which part of the time since `earlier` the thread ran, from 0 to 1.
    pub fn share_since(self, earlier: Self) -> f64 {
        let passed = self.passed.saturating_sub(earlier.passed);
        let ran = self.ran.saturating_sub(earlier.ran);
        (ran as f64 / passed.max(1) as f64).min(1.0)
    }
}

/// For others to look at the clock of the thread that made it, for as long as that thread lives.
#[derive(Debug)]
pub struct ThreadClock(system::Thread);

impl ThreadClock {
    pub fn of_this_thread() -> Option<Self> {
        system::Thread::this().map(Self)
    }
    pub fn read(&self) -> ThreadMoment {
        self.0.read()
    }
}

/// From now on the calling thread runs before those of other programs, for threads that a frame waits for. On Linux only
/// an administrator may do that, so nothing changes there.
pub fn go_first() {
    #[cfg(windows)]
    system::go_first();
}

#[cfg(windows)]
mod system {
    use windows::Win32::Foundation::{CloseHandle, HANDLE};
    use windows::Win32::System::Threading::{
        GetCurrentThread, GetCurrentThreadId, OpenThread, SetThreadInformation, SetThreadPriority,
        THREAD_POWER_THROTTLING_CURRENT_VERSION, THREAD_POWER_THROTTLING_EXECUTION_SPEED,
        THREAD_POWER_THROTTLING_STATE, THREAD_PRIORITY_ABOVE_NORMAL,
        THREAD_QUERY_LIMITED_INFORMATION, ThreadPowerThrottling,
    };
    use windows::Win32::System::WindowsProgramming::QueryThreadCycleTime;

    use super::ThreadMoment;

    fn read(thread: HANDLE) -> ThreadMoment {
        let mut ran = 0;
        // SAFETY: the handle is open, and `ran` takes the answer. Reading the counter of cycles changes nothing. Windows
        // counts the cycles of a thread with the same counter.
        unsafe {
            _ = QueryThreadCycleTime(thread, &raw mut ran);
            let passed = core::arch::x86_64::_rdtsc();
            ThreadMoment { ran, passed }
        }
    }

    pub fn go_first() {
        // SAFETY: changes only the calling thread.
        let set = unsafe { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL) };
        if let Err(problem) = set {
            log::warn!("Other programs may delay a thread of the game: {problem}");
        }
        // Never to save power: Windows then prefers the fast cores, also for a game without a window in front.
        let speed = THREAD_POWER_THROTTLING_STATE {
            Version: THREAD_POWER_THROTTLING_CURRENT_VERSION,
            ControlMask: THREAD_POWER_THROTTLING_EXECUTION_SPEED,
            StateMask: 0,
        };
        // SAFETY: changes only the calling thread, and reads the state while it is here.
        let set = unsafe {
            SetThreadInformation(
                GetCurrentThread(),
                ThreadPowerThrottling,
                (&raw const speed).cast(),
                size_of_val(&speed) as u32,
            )
        };
        if let Err(problem) = set {
            log::warn!("Windows may run a thread of the game on slow cores: {problem}");
        }
    }

    pub fn now() -> ThreadMoment {
        // SAFETY: a constant that always means the calling thread.
        read(unsafe { GetCurrentThread() })
    }

    #[derive(Debug)]
    pub struct Thread(HANDLE);

    // SAFETY: every thread of the program may use the handle.
    unsafe impl Send for Thread {}

    impl Thread {
        pub fn this() -> Option<Self> {
            // SAFETY: opens the calling thread, only to ask it. `drop` closes it.
            let thread = unsafe {
                OpenThread(
                    THREAD_QUERY_LIMITED_INFORMATION,
                    false,
                    GetCurrentThreadId(),
                )
            };
            thread.ok().map(Self)
        }
        pub fn read(&self) -> ThreadMoment {
            read(self.0)
        }
    }

    impl Drop for Thread {
        fn drop(&mut self) {
            // SAFETY: `this` opened it, and nothing uses it any more.
            _ = unsafe { CloseHandle(self.0) };
        }
    }
}

#[cfg(target_os = "linux")]
mod system {
    use super::ThreadMoment;

    fn nanoseconds(clock: libc::clockid_t) -> u64 {
        let mut time = libc::timespec {
            tv_sec: 0,
            tv_nsec: 0,
        };
        // SAFETY: `time` takes the answer. It stays 0 for the clock of a thread that is gone.
        unsafe { libc::clock_gettime(clock, &raw mut time) };
        time.tv_sec as u64 * 1_000_000_000 + time.tv_nsec as u64
    }

    fn read(clock: libc::clockid_t) -> ThreadMoment {
        ThreadMoment {
            ran: nanoseconds(clock),
            passed: nanoseconds(libc::CLOCK_MONOTONIC),
        }
    }

    pub fn now() -> ThreadMoment {
        read(libc::CLOCK_THREAD_CPUTIME_ID)
    }

    #[derive(Debug)]
    pub struct Thread(libc::clockid_t);

    impl Thread {
        pub fn this() -> Option<Self> {
            let mut clock = 0;
            // SAFETY: `clock` takes the answer for the calling thread, which lives.
            let failed =
                unsafe { libc::pthread_getcpuclockid(libc::pthread_self(), &raw mut clock) };
            (failed == 0).then_some(Self(clock))
        }
        pub fn read(&self) -> ThreadMoment {
            read(self.0)
        }
    }
}

#[cfg(test)]
mod tests {
    use std::hint::black_box;
    use std::thread::sleep;
    use std::time::{Duration, Instant};

    use super::*;

    #[test]
    fn a_thread_that_sleeps_does_not_run() {
        let clock = ThreadClock::of_this_thread().unwrap();
        let (start, start_of_clock) = (ThreadMoment::now(), clock.read());
        sleep(Duration::from_millis(50));
        let slept = ThreadMoment::now();
        assert!(slept.share_since(start) < 0.5);
        assert!(clock.read().share_since(start_of_clock) < 0.5);

        // Other programs may take the processor meanwhile, but not all the time.
        let works_until = Instant::now() + Duration::from_millis(50);
        while Instant::now() < works_until {
            black_box(0);
        }
        assert!(ThreadMoment::now().share_since(slept) > 0.05);
    }

    #[cfg(windows)]
    #[test]
    fn only_the_threads_that_a_frame_waits_for_go_first() {
        use windows::Win32::System::Threading::{
            GetCurrentThread, GetThreadPriority, THREAD_PRIORITY_ABOVE_NORMAL,
            THREAD_PRIORITY_NORMAL,
        };

        use crate::workers::WorkerPool;

        let priority_in = |pool: WorkerPool| {
            let mut priority = 0;
            // SAFETY: only asks about the calling thread.
            let ask = || priority = unsafe { GetThreadPriority(GetCurrentThread()) };
            pool.run("test.wait", "test.ask", ask);
            priority
        };
        let of_frames = priority_in(WorkerPool::for_frames("test frames", 1));
        assert_eq!(of_frames, THREAD_PRIORITY_ABOVE_NORMAL.0);
        let of_others = priority_in(WorkerPool::new("test others", 1));
        assert_eq!(of_others, THREAD_PRIORITY_NORMAL.0);
    }
}
