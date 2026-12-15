// SPDX-License-Identifier: AGPL-3.0-or-later
//! The memory budget of the model process (`spec/worker.md` section 7).
//!
//! The budget is an admission check and a watch, not a limit the kernel enforces: on macOS no process can be given a
//! hard cap on the memory Metal takes. So:
//! - a model whose `minMemoryBytes` is over the budget is never loaded (`Budget::admits_model`; the model list's
//!   selection already leaves it out);
//! - the model process's resident memory is read while it runs, and over the budget its readiness is withdrawn and
//!   the model unloaded (`inference::Supervisor`);
//! - while the system's free memory is under the floor, no job is accepted.
//!
//! Readings come from the system without `unsafe` and without a new dependency: on Linux from `/proc`, on macOS from
//! `/bin/ps` and `/usr/bin/vm_stat`, run by their absolute paths with an empty environment.
//!
//! Linux adds no cgroup limit in this version: setting one needs a cgroup delegated to the worker's user (for example
//! by systemd), which an unprivileged process cannot count on, and moving a process into it needs no `unsafe` but a
//! writable `cgroup.procs` of the common parent. Left for when the worker runs as a systemd unit.

use std::io::{self, Read};
use std::time::{Duration, Instant};

use crate::models::Model;

/// The free memory under which no job is accepted when the owner sets nothing else: 1 GiB.
pub const DEFAULT_FREE_MEMORY_FLOOR: u64 = 1024 * 1024 * 1024;

/// The two numbers the worker keeps to: the model process's memory and the system's free memory.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Budget {
    /// The most memory the model process may hold, in bytes.
    pub memory_bytes: u64,
    /// The least free memory the system must have for a job to be accepted, in bytes.
    pub free_floor_bytes: u64,
}

impl Budget {
    /// Whether a model may be loaded at all: its `minMemoryBytes` is not over the budget.
    pub fn admits_model(&self, model: &Model) -> bool {
        model.min_memory_bytes <= self.memory_bytes
    }

    /// Whether the model process, holding `resident` bytes, is within the budget (at the budget is within it).
    pub fn within(&self, resident: u64) -> bool {
        resident <= self.memory_bytes
    }

    /// Whether a job may be accepted while the system has `free` bytes free (at the floor is enough).
    pub fn free_enough(&self, free: u64) -> bool {
        free >= self.free_floor_bytes
    }
}

/// Where memory readings come from: the system (`SystemMemory`), or a test.
pub trait MemoryReader: Send + Sync {
    /// The resident memory of process `pid`, in bytes.
    fn resident_bytes(&self, pid: u32) -> io::Result<u64>;
    /// The memory the system can give a process without swapping, in bytes.
    fn free_bytes(&self) -> io::Result<u64>;
}

/// The system's own counters.
///
/// - Linux: `VmRSS` of `/proc/<pid>/status`, and `MemAvailable` of `/proc/meminfo` (not `MemFree`, which leaves
///   out the page cache the kernel gives back at once, and would keep a busy machine from ever taking a job).
/// - macOS: `rss` of `/bin/ps -o rss= -p <pid>`, and `vm_stat`'s free, inactive and speculative pages times its page
///   size (free alone has the same fault as Linux's `MemFree`). Memory Metal holds for the GPU may not be part of a
///   process's resident size: the reading can be lower than what the model takes.
#[derive(Debug, Clone, Copy, Default)]
pub struct SystemMemory;

impl MemoryReader for SystemMemory {
    fn resident_bytes(&self, pid: u32) -> io::Result<u64> {
        if cfg!(target_os = "linux") {
            parse_proc_status_rss(&std::fs::read_to_string(format!("/proc/{pid}/status"))?)
        } else if cfg!(target_os = "macos") {
            parse_ps_rss(&run("/bin/ps", &["-o", "rss=", "-p", &pid.to_string()])?)
        } else {
            Err(unsupported())
        }
    }

    fn free_bytes(&self) -> io::Result<u64> {
        if cfg!(target_os = "linux") {
            parse_meminfo_available(&std::fs::read_to_string("/proc/meminfo")?)
        } else if cfg!(target_os = "macos") {
            parse_vm_stat_free(&run("/usr/bin/vm_stat", &[])?)
        } else {
            Err(unsupported())
        }
    }
}

fn unsupported() -> io::Error {
    io::Error::new(io::ErrorKind::Unsupported, "memory is read only on Linux and macOS")
}

/// How long `ps` or `vm_stat` may take. A program that hangs must not hang the supervisor (which then could not be
/// stopped) or a job's admission: past this the reading is an error, which counts as unreadable (fail closed).
pub const PROGRAM_DEADLINE: Duration = Duration::from_secs(2);

/// Run a system program by its absolute path, with an empty environment and no input, and give its output.
fn run(program: &str, args: &[&str]) -> io::Result<String> {
    run_within(program, args, PROGRAM_DEADLINE)
}

/// `run`, ended (killed and reaped) when it takes longer than `deadline`. Its output is read after it exits: `ps -o
/// rss=` and `vm_stat` print far less than a pipe holds, so it never waits on a full pipe.
pub fn run_within(program: &str, args: &[&str], deadline: Duration) -> io::Result<String> {
    let mut child = std::process::Command::new(program)
        .args(args)
        .env_clear()
        .stdin(std::process::Stdio::null())
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::null())
        .spawn()?;
    let until = Instant::now() + deadline;
    let status = loop {
        if let Some(status) = child.try_wait()? {
            break status;
        }
        if Instant::now() >= until {
            let _ = child.kill();
            let _ = child.wait();
            return Err(io::Error::new(
                io::ErrorKind::TimedOut,
                format!("{program} did not finish in {} ms", deadline.as_millis()),
            ));
        }
        std::thread::sleep(Duration::from_millis(5));
    };
    let mut out = Vec::new();
    if let Some(mut stdout) = child.stdout.take() {
        stdout.read_to_end(&mut out)?;
    }
    if !status.success() {
        return Err(io::Error::other(format!("{program} ended with {status}")));
    }
    String::from_utf8(out).map_err(|_| unreadable(program))
}

fn unreadable(what: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, format!("{what}: not of the expected form"))
}

/// A count of KiB as bytes, refusing anything but decimal digits.
fn kib(text: &str, what: &str) -> io::Result<u64> {
    let text = text.trim();
    if text.is_empty() || !text.bytes().all(|b| b.is_ascii_digit()) {
        return Err(unreadable(what));
    }
    text.parse::<u64>()
        .ok()
        .and_then(|value| value.checked_mul(1024))
        .ok_or_else(|| unreadable(what))
}

/// `VmRSS:   12345 kB` of `/proc/<pid>/status`.
pub fn parse_proc_status_rss(text: &str) -> io::Result<u64> {
    proc_field(text, "VmRSS:", "/proc/<pid>/status")
}

/// `MemAvailable:   12345 kB` of `/proc/meminfo`.
pub fn parse_meminfo_available(text: &str) -> io::Result<u64> {
    proc_field(text, "MemAvailable:", "/proc/meminfo")
}

fn proc_field(text: &str, name: &str, what: &str) -> io::Result<u64> {
    let line = text
        .lines()
        .find_map(|line| line.strip_prefix(name))
        .ok_or_else(|| unreadable(what))?;
    let value = line.trim().strip_suffix("kB").ok_or_else(|| unreadable(what))?;
    kib(value, what)
}

/// The one number `ps -o rss= -p <pid>` prints, in KiB.
pub fn parse_ps_rss(text: &str) -> io::Result<u64> {
    let mut lines = text.lines().filter(|line| !line.trim().is_empty());
    let value = lines.next().ok_or_else(|| unreadable("ps"))?;
    if lines.next().is_some() {
        return Err(unreadable("ps"));
    }
    kib(value, "ps")
}

/// `vm_stat`'s free, inactive and speculative pages, times the page size it states in its first line.
pub fn parse_vm_stat_free(text: &str) -> io::Result<u64> {
    let what = "vm_stat";
    let mut lines = text.lines();
    let header = lines.next().ok_or_else(|| unreadable(what))?;
    let page_size = header
        .split_once("page size of ")
        .and_then(|(_, rest)| rest.split_once(" bytes"))
        .map(|(number, _)| number)
        .filter(|number| !number.is_empty() && number.bytes().all(|b| b.is_ascii_digit()))
        .and_then(|number| number.parse::<u64>().ok())
        .filter(|size| *size > 0)
        .ok_or_else(|| unreadable(what))?;
    let pages = |name: &str| -> io::Result<u64> {
        let value = text
            .lines()
            .find_map(|line| line.strip_prefix(name))
            .ok_or_else(|| unreadable(what))?;
        let value = value.trim().strip_suffix('.').ok_or_else(|| unreadable(what))?;
        if value.is_empty() || !value.bytes().all(|b| b.is_ascii_digit()) {
            return Err(unreadable(what));
        }
        value.parse::<u64>().map_err(|_| unreadable(what))
    };
    let (free, inactive, speculative) = (
        pages("Pages free:")?,
        pages("Pages inactive:")?,
        pages("Pages speculative:")?,
    );
    free.checked_add(inactive)
        .and_then(|sum| sum.checked_add(speculative))
        .and_then(|sum| sum.checked_mul(page_size))
        .ok_or_else(|| unreadable(what))
}

#[cfg(test)]
#[allow(clippy::unwrap_used, clippy::expect_used, clippy::panic, clippy::indexing_slicing)]
mod tests {
    use super::*;

    fn model(min_memory: u64) -> Model {
        Model {
            name: "m".to_owned(),
            sha256: "a".repeat(64),
            bytes: 1,
            license: "mit".to_owned(),
            min_memory_bytes: min_memory,
            n_ctx: 1,
        }
    }

    #[test]
    fn the_budget_admits_at_its_limit_and_not_a_byte_over() {
        let budget = Budget {
            memory_bytes: 100,
            free_floor_bytes: 50,
        };
        assert!(budget.admits_model(&model(100)));
        assert!(!budget.admits_model(&model(101)));
        assert!(budget.within(100));
        assert!(!budget.within(101));
        assert!(budget.free_enough(50));
        assert!(!budget.free_enough(49));
    }

    #[test]
    fn proc_files_are_read_for_their_one_field() {
        let status = "Name:\tllama-server\nVmPeak:\t  999 kB\nVmRSS:\t   12345 kB\nThreads:\t4\n";
        assert_eq!(parse_proc_status_rss(status).unwrap(), 12345 * 1024);
        let meminfo = "MemTotal:       16000000 kB\nMemFree:          100 kB\nMemAvailable:    8000000 kB\n";
        assert_eq!(parse_meminfo_available(meminfo).unwrap(), 8_000_000 * 1024);
        for bad in [
            "",
            "VmRSS:\t12345\n",
            "VmRSS:\t-1 kB\n",
            "VmRSS:\t1.5 kB\n",
            "VmRSS:\t kB\n",
        ] {
            assert!(parse_proc_status_rss(bad).is_err(), "{bad:?}");
        }
        assert!(parse_meminfo_available("MemFree: 100 kB\n").is_err());
        assert!(parse_meminfo_available("MemAvailable: 99999999999999999999 kB\n").is_err());
    }

    #[test]
    fn ps_gives_one_number_of_kib() {
        assert_eq!(parse_ps_rss("  4096\n").unwrap(), 4096 * 1024);
        for bad in ["", "\n", "abc\n", "1\n2\n", "-5\n"] {
            assert!(parse_ps_rss(bad).is_err(), "{bad:?}");
        }
    }

    #[test]
    fn vm_stat_counts_free_inactive_and_speculative_pages() {
        let text = "Mach Virtual Memory Statistics: (page size of 16384 bytes)\n\
                    Pages free:                               10.\n\
                    Pages active:                            500.\n\
                    Pages inactive:                           20.\n\
                    Pages speculative:                         3.\n\
                    Pages wired down:                        100.\n";
        assert_eq!(parse_vm_stat_free(text).unwrap(), 33 * 16384);
        let no_size = text.replace("(page size of 16384 bytes)", "");
        assert!(parse_vm_stat_free(&no_size).is_err());
        let no_inactive = text.replace("Pages inactive:", "Pages other:");
        assert!(parse_vm_stat_free(&no_inactive).is_err());
        let not_a_number = text.replace("10.", "ten.");
        assert!(parse_vm_stat_free(&not_a_number).is_err());
        assert!(parse_vm_stat_free("").is_err());
    }

    #[test]
    fn a_program_that_hangs_is_ended_at_its_deadline() {
        let started = Instant::now();
        let error = run_within("/bin/sleep", &["5"], Duration::from_millis(200)).unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::TimedOut);
        assert!(started.elapsed() < Duration::from_secs(2), "{:?}", started.elapsed());
        assert_eq!(run_within("/bin/echo", &["12"], PROGRAM_DEADLINE).unwrap(), "12\n");
        assert!(run_within("/bin/sh", &["-c", "exit 3"], PROGRAM_DEADLINE).is_err());
    }

    #[test]
    fn the_system_reader_reads_this_process_and_this_machine() {
        let resident = SystemMemory.resident_bytes(std::process::id()).unwrap();
        assert!(resident > 0);
        assert!(SystemMemory.free_bytes().unwrap() > 0);
    }
}
