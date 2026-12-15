// SPDX-License-Identifier: AGPL-3.0-or-later
//! The model process: `llama-server`, run as a child process and watched (`spec/worker.md` section 8).
//!
//! - **Which binary.** Only `bin/llama-server` in the state directory, never one found on `PATH`, and only when its
//!   SHA-256 is the one pinned for this platform in `build/llama-server.pin`, which is built into the worker
//!   (`EMBEDDED_PIN`). A platform with no pinned digest never starts the process. The file must be a regular file
//!   (not a link), the worker's user's, writable by nobody else, in a `bin/` of the same kind; it is hashed through
//!   the descriptor that opened it. On Linux the process is then started from that same descriptor
//!   (`/proc/self/fd/<n>`); on macOS, which has no way to do so without `unsafe`, it is started by its path, and a
//!   change made to the file by the same user between the hash and the start is not seen.
//! - **Where it listens.** On one Unix socket, `llama.sock` in the state directory (open to its owner only), never
//!   on a network address: llama-server takes a path ending in `.sock` as its `--host`. A TCP port chosen in advance
//!   could be taken by another local process in between, which would then be sent the key and the prompts. The
//!   socket is the only thing the worker makes listen.
//! - **The key.** 32 random bytes, as 64 hex digits, new at every start, given to the process in its environment
//!   (`LLAMA_API_KEY`), never on its command line, where every user of the machine could read it. Its environment
//!   holds nothing else: llama-server reads every option from a `LLAMA_ARG_*` variable too, and none of the worker's
//!   may reach it. The key is in no log, no status and no file.
//! - **Its output.** llama-server can log prompts at some levels: it is started with `--log-disable` and its
//!   standard input, output and error go nowhere.
//! - **Its life.** It runs while the `Supervisor` that started it lives, and is killed when the supervisor is
//!   stopped or dropped. It stays in the worker's process group (`CommandExt::process_group` would be safe, but a
//!   group of its own would hide it from what stops the worker's group: a terminal's Ctrl-C, launchd killing the job's
//!   group, systemd killing its cgroup; and llama-server starts no processes of its own that a group would collect).
//!   A worker killed outright (`SIGKILL`, an out-of-memory kill, or a panic with `panic = "abort"`) runs no `Drop`
//!   and leaves it running: Linux's parent-death signal needs `unsafe` (`pre_exec`). Such a process is not started
//!   beside: its id is kept in `llama.pid` while it runs, and a start (and `leave`) that finds something still
//!   answering on the socket stops and names that id for the owner to stop, rather than unlinking the socket and
//!   loading the model a second time. The worker never kills a process it did not start in this run: a recorded id
//!   may belong to another process by now. When it exits on its own, it is started again after a
//!   back-off of 10 s doubling to 5 min, with at most a quarter added at random, as the relay connection is; the
//!   back-off starts from 10 s again once a process has been ready for 5 min. A process left by a killed worker is
//!   found only while it answers on its socket: one that has not bound it yet, or whose socket was removed by hand,
//!   goes unnoticed, and the next start loads the model a second time beside it.
//! - **Once ready** it is asked `GET /health` every 30 s, with 10 s to answer; three misses in a row (a process that
//!   is alive but no longer answers) count as a crash: readiness is withdrawn, the process is killed and started
//!   again after the back-off. Several misses are needed so that a server busy with a long answer is not killed
//!   mid-job. That a real llama-server answers `/health` within that time while it generates is not measured here;
//!   it is to be checked against the release chosen.
//! - **Memory** (`budget`). Over the budget its readiness is withdrawn and the model is unloaded (the process
//!   stopped), and it is not started again: the same model in the same budget would only grow there again. While
//!   its memory cannot be read it is not ready. While the system's free memory is under the floor, no job is
//!   admitted.

use std::ffi::OsString;
use std::fs::{File, OpenOptions};
use std::io::{self, Read, Write};
use std::os::unix::fs::{FileTypeExt, MetadataExt, PermissionsExt};
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::{Arc, Condvar, Mutex, MutexGuard, PoisonError};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use sha2::{Digest, Sha256};
use zeroize::Zeroizing;

use crate::budget::{Budget, MemoryReader};
use crate::fsutil::{hex, open_regular, remove_own_file, write_own_file};
use crate::models::{Model, ModelsDir, is_sha256};
use crate::statedir::MODEL_PID_FILE;

/// The directory of the state directory that holds the model process's binary.
pub const BIN_DIR: &str = "bin";
/// The model process's binary, in `BIN_DIR`.
pub const SERVER_FILE: &str = "llama-server";
/// The Unix socket the model process listens on, in the state directory.
pub const SOCKET_FILE: &str = "llama.sock";
/// The pin this worker was built with.
pub const EMBEDDED_PIN: &str = include_str!("../build/llama-server.pin");
/// The platforms a pin names, in the order its lines come: `<os>-<arch>` as Rust names them.
pub const PLATFORMS: [&str; 3] = ["linux-aarch64", "linux-x86_64", "macos-aarch64"];
/// The most jobs a worker runs at once (`spec/worker.md` section 5.3).
pub const MAX_SLOTS: u8 = 8;
/// A socket's path must fit `sun_path`: 104 bytes on macOS, 108 on Linux, with the terminating zero.
pub const MAX_SOCKET_PATH: usize = 103;

const KEY_BYTES: usize = 32;
/// llama.cpp reads its context size as a C `int`.
const MAX_CONTEXT: u64 = i32::MAX as u64;
/// The status line of a `/health` answer is read up to this many bytes.
const MAX_STATUS_LINE: usize = 256;

/// The platform this runs on, as a pin names it: `<os>-<arch>`.
pub fn current_platform() -> String {
    format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH)
}

// ---------------------------------------------------------------------------------------------------------------
// The pin

/// A pin file, read strictly: the llama.cpp release and, per platform, the SHA-256 of its `llama-server`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Pin {
    version: Option<String>,
    digests: Vec<(&'static str, Option<String>)>,
}

/// Why a pin was not read, in plain words.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PinError(String);

impl std::fmt::Display for PinError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "the llama-server pin is not of its form: {}", self.0)
    }
}

impl std::error::Error for PinError {}

impl Pin {
    /// Read a pin. Blank lines and lines starting with `#` are skipped; the rest is exactly `format 1`, then
    /// `version <b and digits | ->`, then one `<platform> <64 lowercase hex | ->` per platform of `PLATFORMS`, in
    /// that order, each word separated by one space. A digest needs a version.
    pub fn parse(text: &str) -> Result<Self, PinError> {
        let error = |why: String| PinError(why);
        let mut lines = text
            .split('\n')
            .enumerate()
            .filter(|(_, line)| !line.is_empty() && !line.starts_with('#'));
        let mut next = |expected: &str| -> Result<(usize, &str), PinError> {
            let (number, line) = lines
                .next()
                .ok_or_else(|| error(format!("it ends before its `{expected}` line")))?;
            let (name, value) = line
                .split_once(' ')
                .ok_or_else(|| error(format!("line {} is not `<name> <value>`", number + 1)))?;
            if name != expected || value.is_empty() || !value.bytes().all(|b| b.is_ascii_graphic()) {
                return Err(error(format!("line {} is not `{expected} <value>`", number + 1)));
            }
            Ok((number + 1, value))
        };
        let (number, format) = next("format")?;
        if format != "1" {
            return Err(error(format!("line {number}: only format 1 is known")));
        }
        let (number, version) = next("version")?;
        let version = match version {
            "-" => None,
            tag if is_release_tag(tag) => Some(tag.to_owned()),
            _ => return Err(error(format!("line {number}: a version is `b` and digits, or `-`"))),
        };
        let mut digests = Vec::with_capacity(PLATFORMS.len());
        for platform in PLATFORMS {
            let (number, digest) = next(platform)?;
            let digest = match digest {
                "-" => None,
                sha if is_sha256(sha) => Some(sha.to_owned()),
                _ => {
                    return Err(error(format!(
                        "line {number}: a digest is 64 lowercase hex digits, or `-`"
                    )));
                }
            };
            if digest.is_some() && version.is_none() {
                return Err(error(format!("line {number}: a digest without a version")));
            }
            digests.push((platform, digest));
        }
        if let Some((number, _)) = lines.next() {
            return Err(error(format!("line {} is more than the form holds", number + 1)));
        }
        Ok(Self { version, digests })
    }

    /// The pin this worker was built with.
    pub fn embedded() -> Result<Self, PinError> {
        Self::parse(EMBEDDED_PIN)
    }

    /// The llama.cpp release, when one is pinned.
    pub fn version(&self) -> Option<&str> {
        self.version.as_deref()
    }

    /// The digest pinned for `platform`, when there is one.
    pub fn digest_for(&self, platform: &str) -> Option<&str> {
        self.digests
            .iter()
            .find(|(name, _)| *name == platform)
            .and_then(|(_, digest)| digest.as_deref())
    }
}

/// `b` followed by 1 to 9 digits, the first not 0: llama.cpp's release tags.
fn is_release_tag(text: &str) -> bool {
    text.strip_prefix('b').is_some_and(|digits| {
        (1..=9).contains(&digits.len()) && digits.bytes().all(|b| b.is_ascii_digit()) && !digits.starts_with('0')
    })
}

// ---------------------------------------------------------------------------------------------------------------
// Why the process is not started

/// Why the model process is not started, in plain words (`Display`).
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum NotStartable {
    /// The pin names no digest for this platform.
    NotPinned { platform: String },
    /// The pin built in is not of its form.
    PinUnreadable(String),
    /// There is no binary.
    Missing { path: PathBuf },
    /// The binary, or its directory, is not private to the worker's user.
    NotPrivate { path: PathBuf, why: &'static str },
    /// The binary is not the pinned one.
    DigestMismatch { platform: String },
    /// The model needs more memory than the budget.
    OverBudget { min_memory: u64, budget: u64 },
    /// A number of slots outside 1 to 8.
    BadSlots(u8),
    /// The model's context times the slots is more than llama.cpp takes.
    ContextTooLarge,
    /// The state directory's path is too long for a socket in it.
    SocketPathTooLong { length: usize },
    /// Something that is not a socket holds the socket's name.
    SocketNameTaken { path: PathBuf },
    /// The state directory's path is not absolute: the process is started in another working directory.
    RelativeStateDir { path: PathBuf },
    /// Something still answers on the socket: a model process a killed worker left; its id when `llama.pid` has it.
    LeftRunning { pid: Option<u32> },
    /// The model file is missing or did not match its digest (and was deleted).
    ModelNotInstalled { sha256: String },
    /// A file operation failed.
    Io(String),
}

impl std::fmt::Display for NotStartable {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::NotPinned { platform } => write!(
                f,
                "no llama-server release is pinned for {platform} in this build, so the model process is never \
                 started"
            ),
            Self::PinUnreadable(why) => write!(f, "{why}; the model process is never started"),
            Self::Missing { path } => write!(
                f,
                "{} is not there; the pinned llama-server release must be installed there",
                path.display()
            ),
            Self::NotPrivate { path, why } => write!(f, "{} {why}, so it is never started", path.display()),
            Self::DigestMismatch { platform } => write!(
                f,
                "{BIN_DIR}/{SERVER_FILE} does not match the pinned digest for {platform}, so it is never started"
            ),
            Self::OverBudget { min_memory, budget } => write!(
                f,
                "the model needs at least {min_memory} bytes of memory and the memory budget is {budget}, so it is \
                 never loaded"
            ),
            Self::BadSlots(slots) => write!(f, "{slots} slots: a worker runs 1 to {MAX_SLOTS} jobs at once"),
            Self::ContextTooLarge => write!(f, "the model's context times the slots is more than llama.cpp takes"),
            Self::SocketPathTooLong { length } => write!(
                f,
                "the model process's socket would have a path of {length} bytes, over the {MAX_SOCKET_PATH} a \
                 socket allows; use a state directory with a shorter path"
            ),
            Self::SocketNameTaken { path } => write!(
                f,
                "{} is there and is not a socket; look at it and remove it by hand",
                path.display()
            ),
            Self::RelativeStateDir { path } => write!(
                f,
                "the state directory {} is not an absolute path, so the model process is never started",
                path.display()
            ),
            Self::LeftRunning { pid: Some(pid) } => write!(
                f,
                "a model process left by a worker that was killed is still running (process {pid}, from \
                 {MODEL_PID_FILE}); stop it (`kill {pid}`) before the worker starts another"
            ),
            Self::LeftRunning { pid: None } => write!(
                f,
                "a model process left by a worker that was killed is still answering on {SOCKET_FILE}, and \
                 {MODEL_PID_FILE} does not name it; stop it before the worker starts another"
            ),
            Self::ModelNotInstalled { sha256 } => write!(
                f,
                "the file of model {sha256} is missing or did not match its digest (it was deleted); it must be \
                 downloaded again"
            ),
            Self::Io(why) => write!(f, "{why}"),
        }
    }
}

impl std::error::Error for NotStartable {}

fn io_error(what: &str, error: &io::Error) -> NotStartable {
    NotStartable::Io(format!("{what}: {error}"))
}

// ---------------------------------------------------------------------------------------------------------------
// The binary

/// `bin/llama-server`, checked against the pin, still open on the descriptor it was hashed through.
#[derive(Debug)]
pub struct VerifiedBinary {
    path: PathBuf,
    file: File,
}

impl VerifiedBinary {
    pub fn path(&self) -> &Path {
        &self.path
    }
}

/// Check `bin/llama-server` of `state_dir` against `pin` for this platform.
pub fn verify_binary(state_dir: &Path, pin: &Pin) -> Result<VerifiedBinary, NotStartable> {
    if !state_dir.is_absolute() {
        return Err(NotStartable::RelativeStateDir {
            path: state_dir.to_path_buf(),
        });
    }
    let platform = current_platform();
    let Some(pinned) = pin.digest_for(&platform) else {
        return Err(NotStartable::NotPinned { platform });
    };
    let owner = std::fs::metadata(state_dir)
        .map_err(|e| io_error("the state directory cannot be read", &e))?
        .uid();
    let bin = state_dir.join(BIN_DIR);
    let path = bin.join(SERVER_FILE);
    let not_private = |path: &Path, why| NotStartable::NotPrivate {
        path: path.to_path_buf(),
        why,
    };
    match std::fs::symlink_metadata(&bin) {
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Err(NotStartable::Missing { path }),
        Err(error) => return Err(io_error(&format!("{} cannot be read", bin.display()), &error)),
        Ok(meta) if !meta.file_type().is_dir() => return Err(not_private(&bin, "is a link or not a directory")),
        Ok(meta) if meta.uid() != owner => return Err(not_private(&bin, "belongs to another user")),
        Ok(meta) if meta.permissions().mode() & 0o022 != 0 => {
            return Err(not_private(&bin, "is writable by others"));
        }
        Ok(_) => {}
    }
    let file = match open_regular(&path, OpenOptions::new().read(true)) {
        Ok(file) => file,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Err(NotStartable::Missing { path }),
        Err(error) if error.kind() == io::ErrorKind::InvalidInput => {
            return Err(not_private(&path, "is a link or not a regular file"));
        }
        Err(error) => return Err(io_error(&format!("{} cannot be opened", path.display()), &error)),
    };
    let meta = file
        .metadata()
        .map_err(|e| io_error(&format!("{} cannot be read", path.display()), &e))?;
    if meta.uid() != owner {
        return Err(not_private(&path, "belongs to another user"));
    }
    if meta.permissions().mode() & 0o022 != 0 {
        return Err(not_private(&path, "is writable by others"));
    }
    if meta.permissions().mode() & 0o100 == 0 {
        return Err(not_private(&path, "cannot be run by its owner"));
    }
    let mut hasher = Sha256::new();
    let mut reader = &file;
    let mut buffer = vec![0u8; 64 * 1024];
    loop {
        let read = reader
            .read(&mut buffer)
            .map_err(|e| io_error(&format!("{} cannot be read", path.display()), &e))?;
        let Some(chunk) = buffer.get(..read) else { break };
        if chunk.is_empty() {
            break;
        }
        hasher.update(chunk);
    }
    if hex(&hasher.finalize()) != pinned {
        return Err(NotStartable::DigestMismatch { platform });
    }
    Ok(VerifiedBinary { path, file })
}

/// What `status` says of the model process's binary: `None` when the pinned binary is in place, or why the model
/// process would not be started. Reads the binary (tens of MB), not the model.
pub fn binary_status(state_dir: &Path) -> Option<String> {
    match Pin::embedded() {
        Err(error) => Some(NotStartable::PinUnreadable(error.to_string()).to_string()),
        Ok(pin) => verify_binary(state_dir, &pin).err().map(|why| why.to_string()),
    }
}

/// The command that starts the binary: from the descriptor it was hashed through where the platform allows it
/// without `unsafe` (Linux, through `/proc/self/fd`), else by its path.
fn command_for(binary: &VerifiedBinary) -> Command {
    #[cfg(target_os = "linux")]
    {
        use std::os::fd::AsRawFd;
        use std::os::unix::process::CommandExt;
        if Path::new("/proc/self/fd").is_dir() {
            let mut command = Command::new(format!("/proc/self/fd/{}", binary.file.as_raw_fd()));
            command.arg0(SERVER_FILE);
            return command;
        }
    }
    let _ = &binary.file;
    Command::new(&binary.path)
}

// ---------------------------------------------------------------------------------------------------------------
// The command line

/// llama-server's arguments (its options as of the llama.cpp documentation, `tools/server/README.md`): the socket
/// as `--host`, no `--port`; the model; the context of all slots together (`n_ctx` each, the KV buffer not shared,
/// so each slot gets exactly `n_ctx`); the slots; the chat template engine; no web page; no network access; no log.
pub fn server_args(socket: &Path, model: &Path, n_ctx: u64, slots: u8) -> Result<Vec<OsString>, NotStartable> {
    if !(1..=MAX_SLOTS).contains(&slots) {
        return Err(NotStartable::BadSlots(slots));
    }
    let total = n_ctx
        .checked_mul(u64::from(slots))
        .filter(|total| *total > 0 && *total <= MAX_CONTEXT)
        .ok_or(NotStartable::ContextTooLarge)?;
    let mut args: Vec<OsString> = Vec::with_capacity(13);
    args.push("--host".into());
    args.push(socket.as_os_str().to_owned());
    args.push("--model".into());
    args.push(model.as_os_str().to_owned());
    for word in [
        "--ctx-size".to_owned(),
        total.to_string(),
        "--parallel".to_owned(),
        slots.to_string(),
        "--no-kv-unified".to_owned(),
        "--jinja".to_owned(),
        "--no-webui".to_owned(),
        "--offline".to_owned(),
        "--log-disable".to_owned(),
    ] {
        args.push(word.into());
    }
    Ok(args)
}

// ---------------------------------------------------------------------------------------------------------------
// The endpoint

/// Where to send a request to the model process, and its key. Handed out only while the process is ready
/// (`Supervisor::admit`, `Supervisor::endpoint`); a new start has a new key, so an endpoint from before a restart
/// is refused by the new process.
///
/// A job is cancelled by dropping its response, which closes its connection. That llama-server then stops
/// generating for that slot is what its server is built to do, but is not in the documentation read for this version
/// and is not tested here: it is to be checked against the release chosen. The whole model is unloaded with
/// `Supervisor::stop`.
pub struct Endpoint {
    socket: PathBuf,
    key: Zeroizing<String>,
}

impl std::fmt::Debug for Endpoint {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("Endpoint")
            .field("socket", &self.socket)
            .field("key", &"<withheld>")
            .finish()
    }
}

impl Endpoint {
    /// The Unix socket the process listens on.
    pub fn socket(&self) -> &Path {
        &self.socket
    }

    /// The address of `path` (starting with `/`) for a client made by `client`: the host is not used, the socket is.
    pub fn url(&self, path: &str) -> String {
        format!("http://localhost{path}")
    }

    /// The `Authorization` header that carries the key, marked sensitive (left out of reqwest's `Debug`).
    pub fn authorization(&self) -> reqwest::header::HeaderValue {
        let text = Zeroizing::new(format!("Bearer {}", self.key.as_str()));
        let mut value = reqwest::header::HeaderValue::from_str(&text)
            .unwrap_or_else(|_| reqwest::header::HeaderValue::from_static(""));
        value.set_sensitive(true);
        value
    }

    /// A client that reaches the process over its socket, follows no redirect and uses no proxy.
    ///
    /// `stall` bounds connecting, waiting for the answer's headers and each read of its body (reqwest's blocking
    /// `timeout` is applied per operation, not to the whole answer): it limits how long the process may be silent,
    /// not how long an answer may stream. It is given here, never left to reqwest's default of 30 s, which would end a
    /// long answer that has a pause. A cancel is seen between reads, so at most `stall` late.
    pub fn client(&self, stall: Duration) -> Result<reqwest::blocking::Client, String> {
        reqwest::blocking::Client::builder()
            .unix_socket(self.socket.clone())
            .timeout(stall)
            .redirect(reqwest::redirect::Policy::none())
            .no_proxy()
            .build()
            .map_err(|_| "the client for the model process cannot be built".to_owned())
    }

    /// The same, async, for a job (`jobs`): `stall` bounds connecting and each read of the answer, not its length.
    /// A job is cancelled by dropping its future, which drops the response and closes the connection at once.
    pub fn async_client(&self, stall: Duration) -> Result<reqwest::Client, String> {
        reqwest::Client::builder()
            .unix_socket(self.socket.clone())
            .connect_timeout(stall.min(Duration::from_secs(10)))
            .read_timeout(stall)
            .redirect(reqwest::redirect::Policy::none())
            .no_proxy()
            .build()
            .map_err(|_| "the client for the model process cannot be built".to_owned())
    }
}

/// A fresh key: 32 random bytes as 64 lowercase hex digits.
fn new_key() -> Result<Zeroizing<String>, NotStartable> {
    let mut random = Zeroizing::new([0u8; KEY_BYTES]);
    getrandom::fill(random.as_mut()).map_err(|_| NotStartable::Io("no random bytes for the key".to_owned()))?;
    Ok(Zeroizing::new(hex(random.as_ref())))
}

// ---------------------------------------------------------------------------------------------------------------
// Timing

/// How often and how long the supervisor waits. `Timing::contract()` is what the worker uses.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Timing {
    /// How often the process and its memory are looked at.
    pub poll: Duration,
    /// How long one `/health` request may take.
    pub health_timeout: Duration,
    /// How long the model may take to load before the start counts as failed.
    pub load_timeout: Duration,
    /// The first back-off after a crash.
    pub backoff_base: Duration,
    /// The longest back-off.
    pub backoff_cap: Duration,
    /// How long a process must have been ready for the back-off to start from `backoff_base` again.
    pub stable: Duration,
    /// Once ready, how often `/health` is asked.
    pub watch_every: Duration,
    /// Once ready, how long `/health` may take; `WATCH_MISSES` misses in a row count as a crash.
    pub watch_timeout: Duration,
}

/// Unanswered `/health` requests in a row, once ready, that count as a crash.
pub const WATCH_MISSES: u32 = 3;

impl Timing {
    pub const fn contract() -> Self {
        Self {
            poll: Duration::from_secs(1),
            health_timeout: Duration::from_secs(2),
            load_timeout: Duration::from_secs(10 * 60),
            backoff_base: Duration::from_secs(10),
            backoff_cap: Duration::from_secs(5 * 60),
            stable: Duration::from_secs(5 * 60),
            watch_every: Duration::from_secs(30),
            watch_timeout: Duration::from_secs(10),
        }
    }
}

impl Default for Timing {
    fn default() -> Self {
        Self::contract()
    }
}

impl Timing {
    /// The back-off after `failures` crashes in a row before this one (0 for the first): the base, doubled that many
    /// times, at most the cap. The random addition (`with_jitter`) comes on top.
    pub fn backoff(&self, failures: u32) -> Duration {
        let factor = 2u32.checked_pow(failures.min(31)).unwrap_or(u32::MAX);
        self.backoff_base
            .checked_mul(factor)
            .unwrap_or(self.backoff_cap)
            .min(self.backoff_cap)
    }
}

/// `wait` plus at most a quarter of it, at random.
pub fn with_jitter(wait: Duration) -> Duration {
    let mut random = [0u8; 4];
    let fraction = match getrandom::fill(&mut random) {
        Ok(()) => f64::from(u32::from_le_bytes(random)) / f64::from(u32::MAX),
        Err(_) => 0.0,
    };
    wait + wait.div_f64(4.0).mul_f64(fraction)
}

// ---------------------------------------------------------------------------------------------------------------
// The supervisor

/// What the model process can do now: what `ready` reports (`spec/worker.md` section 5.3), or why not.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Status {
    Ready {
        /// The model's SHA-256.
        model: String,
        slots: u8,
        /// The context of each slot, in tokens.
        ctx: u64,
    },
    NotReady {
        reason: String,
    },
}

/// Why a job is not admitted now, in plain words.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum NotAdmitted {
    /// The model process is not ready, and why.
    NotReady(String),
    /// The system's free memory is under the floor.
    LowMemory { free: u64, floor: u64 },
    /// The system's free memory cannot be read.
    MemoryUnreadable,
}

impl std::fmt::Display for NotAdmitted {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::NotReady(why) => write!(f, "the model is not ready: {why}"),
            Self::LowMemory { free, floor } => write!(
                f,
                "the system has {free} bytes of free memory, under the floor of {floor}, so no job is taken"
            ),
            Self::MemoryUnreadable => write!(f, "the system's free memory cannot be read, so no job is taken"),
        }
    }
}

impl std::error::Error for NotAdmitted {}

enum Phase {
    /// Being started or loading; the words say which.
    Starting(&'static str),
    Ready(Arc<Endpoint>),
    NotReady(String),
    /// The supervisor gave up (or was stopped), and why; nothing is started again by it. `for_good` when the model
    /// went over its memory budget: the same model in the same budget would only grow there again.
    Ended {
        why: String,
        for_good: bool,
    },
}

struct Inner {
    stop: bool,
    phase: Phase,
    pid: Option<u32>,
}

struct Shared {
    inner: Mutex<Inner>,
    wake: Condvar,
}

impl Shared {
    fn lock(&self) -> MutexGuard<'_, Inner> {
        self.inner.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn stopping(&self) -> bool {
        self.lock().stop
    }

    fn set(&self, phase: Phase) {
        self.lock().phase = phase;
    }

    fn set_pid(&self, pid: Option<u32>) {
        self.lock().pid = pid;
    }

    /// Wait `wait`, or less if asked to stop; whether it was asked to stop.
    fn sleep(&self, wait: Duration) -> bool {
        let guard = self.lock();
        let (guard, _) = self
            .wake
            .wait_timeout_while(guard, wait, |inner| !inner.stop)
            .unwrap_or_else(PoisonError::into_inner);
        guard.stop
    }
}

/// Everything one start needs.
struct Plan {
    state_dir: PathBuf,
    pin: Pin,
    model: Model,
    models: ModelsDir,
    slots: u8,
    socket: PathBuf,
    budget: Budget,
    reader: Arc<dyn MemoryReader>,
    timing: Timing,
}

/// Runs the model process and watches it. The relay connection asks `admit` before each job and `status` for
/// `ready`.
pub struct Supervisor {
    shared: Arc<Shared>,
    thread: Mutex<Option<JoinHandle<()>>>,
    reader: Arc<dyn MemoryReader>,
    budget: Budget,
    model: String,
    slots: u8,
    ctx: u64,
}

impl std::fmt::Debug for Supervisor {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("Supervisor")
            .field("status", &self.status())
            .finish_non_exhaustive()
    }
}

impl Supervisor {
    /// Check what can be checked at once (the slots, the context, the budget against the model, the socket's path,
    /// the binary against `pin`) and start the model process on its own thread. The model file is checked (a full
    /// hash) at every start, on that thread, so this returns before it loads. Call with the state directory's lock
    /// held, and with `Pin::embedded()` outside tests.
    pub fn start(
        state_dir: &Path,
        pin: &Pin,
        model: Model,
        slots: u8,
        budget: Budget,
        reader: Arc<dyn MemoryReader>,
        timing: Timing,
    ) -> Result<Self, NotStartable> {
        if !state_dir.is_absolute() {
            return Err(NotStartable::RelativeStateDir {
                path: state_dir.to_path_buf(),
            });
        }
        let socket = state_dir.join(SOCKET_FILE);
        let length = socket.as_os_str().len();
        if length > MAX_SOCKET_PATH {
            return Err(NotStartable::SocketPathTooLong { length });
        }
        server_args(&socket, Path::new("m"), model.n_ctx, slots)?;
        if !budget.admits_model(&model) {
            return Err(NotStartable::OverBudget {
                min_memory: model.min_memory_bytes,
                budget: budget.memory_bytes,
            });
        }
        let binary = verify_binary(state_dir, pin)?;
        // Said at once rather than on the thread: a process left running, or something else at the socket's name.
        check_socket_name(state_dir)?;
        let models = ModelsDir::prepare(state_dir).map_err(|e| io_error("the models directory", &e))?;
        let shared = Arc::new(Shared {
            inner: Mutex::new(Inner {
                stop: false,
                phase: Phase::Starting("checking the model file"),
                pid: None,
            }),
            wake: Condvar::new(),
        });
        let (sha256, ctx) = (model.sha256.clone(), model.n_ctx);
        let plan = Plan {
            state_dir: state_dir.to_path_buf(),
            pin: pin.clone(),
            model,
            models,
            slots,
            socket,
            budget,
            reader: Arc::clone(&reader),
            timing,
        };
        let thread_shared = Arc::clone(&shared);
        let thread = std::thread::Builder::new()
            .name("llama-server".to_owned())
            .spawn(move || supervise(&thread_shared, &plan, binary))
            .map_err(|e| io_error("the supervisor thread cannot be started", &e))?;
        Ok(Self {
            shared,
            thread: Mutex::new(Some(thread)),
            reader,
            budget,
            model: sha256,
            slots,
            ctx,
        })
    }

    /// What `ready` reports now, or why the worker is not ready.
    pub fn status(&self) -> Status {
        match &self.shared.lock().phase {
            Phase::Ready(_) => Status::Ready {
                model: self.model.clone(),
                slots: self.slots,
                ctx: self.ctx,
            },
            Phase::Starting(what) => Status::NotReady {
                reason: format!("the model process is {what}"),
            },
            Phase::NotReady(why) | Phase::Ended { why, .. } => Status::NotReady { reason: why.clone() },
        }
    }

    /// Why the supervisor ended, while it has: it starts nothing again by itself. `Some((why, true))` when the model
    /// went over its memory budget, which no restart helps; `Some((why, false))` for any other end (a model file
    /// missing or not matching its digest, a binary that does not match its pin, ...), which a new supervisor may
    /// get past once the cause is gone.
    pub fn ended(&self) -> Option<(String, bool)> {
        match &self.shared.lock().phase {
            Phase::Ended { why, for_good } => Some((why.clone(), *for_good)),
            _ => None,
        }
    }

    /// Where to send a request while the process is ready.
    pub fn endpoint(&self) -> Option<Arc<Endpoint>> {
        match &self.shared.lock().phase {
            Phase::Ready(endpoint) => Some(Arc::clone(endpoint)),
            _ => None,
        }
    }

    /// Whether a job may be taken now: the process is ready and the system's free memory is at the floor or over.
    /// Gives the endpoint to send it to.
    pub fn admit(&self) -> Result<Arc<Endpoint>, NotAdmitted> {
        let endpoint = match self.endpoint() {
            Some(endpoint) => endpoint,
            None => {
                let reason = match self.status() {
                    Status::NotReady { reason } => reason,
                    Status::Ready { .. } => "it was being restarted".to_owned(),
                };
                return Err(NotAdmitted::NotReady(reason));
            }
        };
        let free = self.reader.free_bytes().map_err(|_| NotAdmitted::MemoryUnreadable)?;
        if !self.budget.free_enough(free) {
            return Err(NotAdmitted::LowMemory {
                free,
                floor: self.budget.free_floor_bytes,
            });
        }
        Ok(endpoint)
    }

    /// The model process's id while one runs.
    pub fn child_pid(&self) -> Option<u32> {
        self.shared.lock().pid
    }

    /// Stop the model process (unload the model) and wait for it; nothing is started again.
    pub fn stop(&self) {
        self.shutdown();
    }

    fn shutdown(&self) {
        {
            let mut inner = self.shared.lock();
            inner.stop = true;
        }
        self.shared.wake.notify_all();
        let thread = self.thread.lock().unwrap_or_else(PoisonError::into_inner).take();
        if let Some(thread) = thread {
            let _ = thread.join();
        }
    }
}

impl Drop for Supervisor {
    fn drop(&mut self) {
        self.shutdown();
    }
}

/// How one start ended.
enum Outcome {
    /// Asked to stop.
    Stopped,
    /// Over the memory budget: unloaded for good.
    OverBudget { resident: u64 },
    /// It exited, did not start, or did not load in time; `stable` when it had been ready long enough.
    Failed { why: String, stable: bool },
    /// Something a person must fix.
    Ended(NotStartable),
}

fn supervise(shared: &Shared, plan: &Plan, first: VerifiedBinary) {
    let mut failures: u32 = 0;
    let mut binary = Some(first);
    let mut for_good = false;
    let end = loop {
        if shared.stopping() {
            break "the model process is stopped".to_owned();
        }
        shared.set(Phase::Starting("checking the model file"));
        let checked = match binary.take() {
            Some(checked) => Ok(checked),
            None => verify_binary(&plan.state_dir, &plan.pin),
        };
        let checked = match checked {
            Ok(checked) => checked,
            Err(why) => break why.to_string(),
        };
        let model_path = match plan.models.verify_installed(&plan.model, &mut || shared.stopping()) {
            Ok(Some(path)) => path,
            Ok(None) => {
                break NotStartable::ModelNotInstalled {
                    sha256: plan.model.sha256.clone(),
                }
                .to_string();
            }
            Err(_) if shared.stopping() => break "the model process is stopped".to_owned(),
            Err(error) => break io_error("the model file cannot be checked", &error).to_string(),
        };
        match run_once(shared, plan, &checked, &model_path) {
            Outcome::Stopped => break "the model process is stopped".to_owned(),
            Outcome::OverBudget { resident } => {
                for_good = true;
                break format!(
                    "the model process held {resident} bytes, over the memory budget of {}; the model was \
                     unloaded and is not loaded again",
                    plan.budget.memory_bytes
                );
            }
            Outcome::Ended(why) => break why.to_string(),
            Outcome::Failed { why, stable } => {
                if stable {
                    failures = 0;
                }
                let wait = with_jitter(plan.timing.backoff(failures));
                failures = failures.saturating_add(1);
                shared.set(Phase::NotReady(format!(
                    "{why}; starting it again in {} s",
                    wait.as_secs_f64().ceil()
                )));
                if shared.sleep(wait) {
                    break "the model process is stopped".to_owned();
                }
            }
        }
    };
    shared.set_pid(None);
    shared.set(Phase::Ended { why: end, for_good });
}

fn run_once(shared: &Shared, plan: &Plan, binary: &VerifiedBinary, model_path: &Path) -> Outcome {
    if let Err(why) = remove_stale_socket(&plan.state_dir) {
        return Outcome::Ended(why);
    }
    let key = match new_key() {
        Ok(key) => key,
        Err(why) => return Outcome::Ended(why),
    };
    let args = match server_args(&plan.socket, model_path, plan.model.n_ctx, plan.slots) {
        Ok(args) => args,
        Err(why) => return Outcome::Ended(why),
    };
    let mut command = command_for(binary);
    command
        .args(args)
        .env_clear()
        .env("LLAMA_API_KEY", key.as_str())
        .current_dir(&plan.state_dir)
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null());
    let spawned = command.spawn();
    drop(command);
    let mut child = match spawned {
        Ok(child) => child,
        Err(error) => {
            return Outcome::Failed {
                why: format!("the model process could not be started ({})", error.kind()),
                stable: false,
            };
        }
    };
    let pid = child.id();
    shared.set_pid(Some(pid));
    if let Err(error) = write_own_file(&plan.state_dir.join(MODEL_PID_FILE), format!("{pid}\n").as_bytes()) {
        // Without the record a process left by a crash of this worker could not be named: do not run one.
        stop_child(&mut child);
        shared.set_pid(None);
        let _ = remove_socket(&plan.socket);
        return Outcome::Ended(io_error(&format!("{MODEL_PID_FILE} cannot be written"), &error));
    }
    shared.set(Phase::Starting("loading the model"));
    let endpoint = Arc::new(Endpoint {
        socket: plan.socket.clone(),
        key,
    });
    let started = Instant::now();
    let mut ready_since: Option<Instant> = None;
    let mut watched = Instant::now();
    let mut misses: u32 = 0;
    let outcome = loop {
        if shared.stopping() {
            break Outcome::Stopped;
        }
        match child.try_wait() {
            Ok(Some(status)) => {
                break Outcome::Failed {
                    why: format!("the model process exited ({status})"),
                    stable: ready_since.is_some_and(|since| since.elapsed() >= plan.timing.stable),
                };
            }
            Ok(None) => {}
            Err(error) => {
                break Outcome::Failed {
                    why: format!("the model process cannot be watched ({})", error.kind()),
                    stable: false,
                };
            }
        }
        let memory_read = match plan.reader.resident_bytes(pid) {
            Ok(resident) if !plan.budget.within(resident) => break Outcome::OverBudget { resident },
            Ok(_) => true,
            Err(_) => false,
        };
        if ready_since.is_some() && watched.elapsed() >= plan.timing.watch_every {
            watched = Instant::now();
            if healthy(&plan.socket, plan.timing.watch_timeout) {
                misses = 0;
            } else {
                misses = misses.saturating_add(1);
                if misses >= WATCH_MISSES {
                    break Outcome::Failed {
                        why: format!("the model process stopped answering ({WATCH_MISSES} health checks in a row)"),
                        stable: ready_since.is_some_and(|since| since.elapsed() >= plan.timing.stable),
                    };
                }
            }
        }
        if ready_since.is_none() {
            if healthy(&plan.socket, plan.timing.health_timeout) {
                ready_since = Some(Instant::now());
                watched = Instant::now();
            } else if started.elapsed() >= plan.timing.load_timeout {
                break Outcome::Failed {
                    why: format!(
                        "the model process did not finish loading in {} s",
                        plan.timing.load_timeout.as_secs()
                    ),
                    stable: false,
                };
            }
        }
        shared.set(match (ready_since, memory_read) {
            (Some(_), true) => Phase::Ready(Arc::clone(&endpoint)),
            (Some(_), false) => {
                Phase::NotReady("the model process's memory cannot be read, so no job is taken until it can".to_owned())
            }
            (None, _) => Phase::Starting("loading the model"),
        });
        if shared.sleep(plan.timing.poll) {
            break Outcome::Stopped;
        }
    };
    // Readiness is withdrawn before the process is stopped, so no job is handed an endpoint about to go.
    shared.set(Phase::Starting("being stopped"));
    stop_child(&mut child);
    shared.set_pid(None);
    let _ = remove_socket(&plan.socket);
    let _ = remove_own_file(&plan.state_dir.join(MODEL_PID_FILE));
    outcome
}

fn stop_child(child: &mut Child) {
    // SIGKILL: llama-server keeps nothing that needs a clean exit. Sending SIGTERM would need `unsafe` or a
    // `kill` program.
    let _ = child.kill();
    let _ = child.wait();
}

/// Remove what a worker that died left of its model process in `state_dir`: the socket, when nothing answers on it
/// any more, and `llama.pid` (for `leave`, and before every start). A process still answering is `LeftRunning`, and
/// nothing is removed; anything but a socket at the socket's name is refused, never removed.
pub fn remove_leftover_socket(state_dir: &Path) -> Result<(), NotStartable> {
    remove_stale_socket(state_dir)
}

fn remove_stale_socket(state_dir: &Path) -> Result<(), NotStartable> {
    check_socket_name(state_dir)?;
    remove_socket(&state_dir.join(SOCKET_FILE))?;
    remove_own_file(&state_dir.join(MODEL_PID_FILE))
        .map(|_| ())
        .map_err(|e| io_error(&format!("{MODEL_PID_FILE} cannot be removed"), &e))
}

/// That nothing still answers on the socket and that nothing but a socket holds its name. A socket nothing listens
/// on (connecting is refused) is a leftover, to be removed.
fn check_socket_name(state_dir: &Path) -> Result<(), NotStartable> {
    let path = state_dir.join(SOCKET_FILE);
    match std::fs::symlink_metadata(&path) {
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(error) => Err(io_error(&format!("{} cannot be read", path.display()), &error)),
        Ok(meta) if !meta.file_type().is_socket() => Err(NotStartable::SocketNameTaken { path }),
        Ok(_) => match probe(&path, PROBE_DEADLINE) {
            // Nothing listens: a leftover. Anything else (an answer, or no word within the deadline) is a process
            // that may still be there, and the socket is never unlinked under it.
            Probe::Refused => Ok(()),
            Probe::Answered | Probe::NoWord => Err(NotStartable::LeftRunning {
                pid: recorded_pid(state_dir),
            }),
        },
    }
}

/// How long a connect to a socket left at the socket's name may take.
const PROBE_DEADLINE: Duration = Duration::from_secs(2);

enum Probe {
    Answered,
    Refused,
    NoWord,
}

/// Connect to `path`, waiting at most `deadline` for the result.
fn probe(path: &Path, deadline: Duration) -> Probe {
    match connect_within(path, deadline) {
        Some(Ok(_)) => Probe::Answered,
        Some(Err(_)) => Probe::Refused,
        None => Probe::NoWord,
    }
}

/// Connect to `path` on a helper thread and wait at most `deadline` for the result, `None` when none came in time:
/// on Linux a connect to a Unix socket whose queue is full waits until a connection is accepted or the listener
/// closes. A thread that does not finish in time is left to end on its own, and a connection it makes then is closed.
fn connect_within(path: &Path, deadline: Duration) -> Option<io::Result<UnixStream>> {
    let (sender, receiver) = std::sync::mpsc::channel();
    let path = path.to_path_buf();
    std::thread::Builder::new()
        .name("socket-probe".to_owned())
        .spawn(move || {
            let _ = sender.send(UnixStream::connect(&path));
        })
        .ok()?;
    receiver.recv_timeout(deadline).ok()
}

/// The id `llama.pid` holds, when it holds one decimal number and is a regular file.
pub fn recorded_pid(state_dir: &Path) -> Option<u32> {
    let file = open_regular(&state_dir.join(MODEL_PID_FILE), OpenOptions::new().read(true)).ok()?;
    let mut text = String::new();
    (&file).take(32).read_to_string(&mut text).ok()?;
    let digits = text.strip_suffix('\n')?;
    if digits.is_empty() || !digits.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    digits.parse().ok()
}

/// What `status` says of a model process a killed worker left: `None` when nothing answers on the socket. Call only
/// when no worker runs (the running worker's own process answers there).
pub fn left_running_status(state_dir: &Path) -> Option<String> {
    check_socket_name(state_dir).err().and_then(|why| match why {
        NotStartable::LeftRunning { .. } => Some(why.to_string()),
        _ => None,
    })
}

/// Remove a socket left at the socket's name. Anything else there is refused, never removed.
fn remove_socket(path: &Path) -> Result<(), NotStartable> {
    match std::fs::symlink_metadata(path) {
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(error) => Err(io_error(&format!("{} cannot be read", path.display()), &error)),
        Ok(meta) if meta.file_type().is_socket() => match std::fs::remove_file(path) {
            Ok(()) => Ok(()),
            Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(()),
            Err(error) => Err(io_error(&format!("{} cannot be removed", path.display()), &error)),
        },
        Ok(_) => Err(NotStartable::SocketNameTaken {
            path: path.to_path_buf(),
        }),
    }
}

/// Whether the process answers `GET /health` with 200 (the model is loaded; 503 while it loads). `/health` needs no
/// key, so none is sent.
fn healthy(socket: &Path, timeout: Duration) -> bool {
    // One deadline for the connect, the request and the status line: a connect can wait on a full queue, and a
    // timeout per read would let an answer that trickles in run on.
    let deadline = Instant::now() + timeout;
    let left = || {
        deadline
            .checked_duration_since(Instant::now())
            .filter(|left| !left.is_zero())
    };
    let Some(Ok(mut stream)) = connect_within(socket, timeout) else {
        return false;
    };
    let Some(first) = left() else {
        return false;
    };
    if stream.set_read_timeout(Some(first)).is_err() || stream.set_write_timeout(Some(first)).is_err() {
        return false;
    }
    if stream
        .write_all(b"GET /health HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n")
        .is_err()
    {
        return false;
    }
    let mut line = Vec::with_capacity(MAX_STATUS_LINE);
    let mut byte = [0u8; 1];
    while line.len() < MAX_STATUS_LINE && !line.ends_with(b"\r\n") {
        let Some(left) = left() else {
            return false;
        };
        // Shortened to what is left before each read. macOS refuses a new timeout once the peer has closed its end
        // (a read then does not wait), so a refusal keeps the one set before.
        let _ = stream.set_read_timeout(Some(left));
        match stream.read(&mut byte) {
            Ok(1) => line.extend_from_slice(&byte),
            _ => return false,
        }
    }
    line.starts_with(b"HTTP/1.1 200 ") || line.starts_with(b"HTTP/1.0 200 ")
}

#[cfg(test)]
#[allow(clippy::unwrap_used, clippy::expect_used, clippy::panic, clippy::indexing_slicing)]
mod tests {
    use super::*;

    fn pin_with(version: &str, digests: [&str; 3]) -> String {
        let mut text = format!("format 1\nversion {version}\n");
        for (platform, digest) in PLATFORMS.iter().zip(digests) {
            text.push_str(&format!("{platform} {digest}\n"));
        }
        text
    }

    #[test]
    fn the_embedded_pin_is_of_its_form() {
        assert!(Pin::embedded().is_ok());
    }

    #[test]
    fn a_pin_is_read_strictly() {
        let sha = "a".repeat(64);
        let pin = Pin::parse(&format!("# note\n\n{}", pin_with("b4500", ["-", &sha, "-"]))).unwrap();
        assert_eq!(pin.version(), Some("b4500"));
        assert_eq!(pin.digest_for("linux-x86_64"), Some(sha.as_str()));
        assert_eq!(pin.digest_for("linux-aarch64"), None);
        assert_eq!(pin.digest_for("windows-x86_64"), None);
        let none = Pin::parse(&pin_with("-", ["-", "-", "-"])).unwrap();
        assert_eq!(none.version(), None);

        let bad = [
            String::new(),
            pin_with("b4500", ["-", &sha, "-"]).replace("format 1", "format 2"),
            pin_with("4500", ["-", "-", "-"]),
            pin_with("b04500", ["-", "-", "-"]),
            pin_with("b", ["-", "-", "-"]),
            pin_with("-", ["-", &sha, "-"]),
            pin_with("b1", ["-", &sha.to_uppercase(), "-"]),
            pin_with("b1", ["-", &"a".repeat(63), "-"]),
            pin_with("b1", ["-", "-", "-"]).replace("linux-x86_64 -\n", ""),
            pin_with("b1", ["-", "-", "-"])
                .replace("linux-aarch64 -\nlinux-x86_64 -\n", "linux-x86_64 -\nlinux-aarch64 -\n"),
            format!("{}macos-x86_64 -\n", pin_with("b1", ["-", "-", "-"])),
            pin_with("b1", ["-", "-", "-"]).replace("version b1", "version  b1"),
            pin_with("b1", ["-", "-", "-"]).replace("version b1", "version b1 "),
            pin_with("b1", ["-", "-", "-"]).replace("version b1", "version\tb1"),
            pin_with("b1", ["-", "-", "-"]).replace('\n', "\r\n"),
        ];
        for text in bad {
            assert!(Pin::parse(&text).is_err(), "{text:?}");
        }
    }

    #[test]
    fn the_back_off_is_10_seconds_doubling_to_5_minutes() {
        let timing = Timing::contract();
        let waits: Vec<u64> = (0..7).map(|n| timing.backoff(n).as_secs()).collect();
        assert_eq!(waits, vec![10, 20, 40, 80, 160, 300, 300]);
        assert_eq!(timing.backoff(u32::MAX).as_secs(), 300);
        for _ in 0..100 {
            let wait = with_jitter(Duration::from_secs(40));
            assert!(
                wait >= Duration::from_secs(40) && wait <= Duration::from_secs(50),
                "{wait:?}"
            );
        }
    }

    #[test]
    fn the_arguments_hold_the_socket_and_no_network_address_or_key() {
        let args = server_args(Path::new("/s/llama.sock"), Path::new("/s/models/x"), 16384, 2).unwrap();
        let words: Vec<&str> = args.iter().map(|a| a.to_str().unwrap_or("")).collect();
        assert_eq!(
            words,
            [
                "--host",
                "/s/llama.sock",
                "--model",
                "/s/models/x",
                "--ctx-size",
                "32768",
                "--parallel",
                "2",
                "--no-kv-unified",
                "--jinja",
                "--no-webui",
                "--offline",
                "--log-disable"
            ]
        );
        assert_eq!(
            server_args(Path::new("s"), Path::new("m"), 1, 0),
            Err(NotStartable::BadSlots(0))
        );
        assert_eq!(
            server_args(Path::new("s"), Path::new("m"), 1, 9),
            Err(NotStartable::BadSlots(9))
        );
        assert_eq!(
            server_args(Path::new("s"), Path::new("m"), 0, 1),
            Err(NotStartable::ContextTooLarge)
        );
        assert_eq!(
            server_args(Path::new("s"), Path::new("m"), MAX_CONTEXT / 2 + 1, 2),
            Err(NotStartable::ContextTooLarge)
        );
    }

    #[test]
    fn a_key_is_64_hex_digits_and_new_each_time() {
        let first = new_key().unwrap();
        let second = new_key().unwrap();
        assert_eq!(first.len(), 64);
        assert!(first.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b)));
        assert_ne!(first.as_str(), second.as_str());
        let endpoint = Endpoint {
            socket: PathBuf::from("/s"),
            key: first.clone(),
        };
        assert!(!format!("{endpoint:?}").contains(first.as_str()));
        assert!(endpoint.authorization().is_sensitive());
    }

    #[test]
    fn something_else_at_the_socket_s_name_is_never_removed() {
        let dir = std::env::temp_dir().join(format!("sgw-sock-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir(&dir).unwrap();
        let path = dir.join(SOCKET_FILE);
        std::fs::write(&path, b"x").unwrap();
        assert!(matches!(
            remove_socket(&path),
            Err(NotStartable::SocketNameTaken { .. })
        ));
        assert!(path.exists());
        std::fs::remove_file(&path).unwrap();
        let listener = std::os::unix::net::UnixListener::bind(&path).unwrap();
        drop(listener);
        assert!(remove_socket(&path).is_ok());
        assert!(std::fs::symlink_metadata(&path).is_err());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    /// `healthy` on a thread of its own, waited for at most `wait`: `None` when it had not returned by then.
    fn healthy_within(path: &Path, timeout: Duration, wait: Duration) -> Option<(bool, Duration)> {
        let (sender, receiver) = std::sync::mpsc::channel();
        let path = path.to_path_buf();
        std::thread::spawn(move || {
            let began = Instant::now();
            let answer = healthy(&path, timeout);
            let _ = sender.send((answer, began.elapsed()));
        });
        receiver.recv_timeout(wait).ok()
    }

    #[test]
    fn a_health_answer_that_trickles_in_is_given_up_at_the_probe_s_deadline() {
        let dir = std::env::temp_dir().join(format!("sgw-health-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir(&dir).unwrap();
        let path = dir.join(SOCKET_FILE);
        let listener = std::os::unix::net::UnixListener::bind(&path).unwrap();
        let server = std::thread::spawn(move || {
            // The first answers its status line one byte every 100 ms, each within the probe's 300 ms; the second
            // at once.
            for delay in [Duration::from_millis(100), Duration::ZERO] {
                let Ok((mut stream, _)) = listener.accept() else { return };
                let mut request = [0u8; 256];
                let _ = stream.read(&mut request);
                for byte in b"HTTP/1.1 200 OK\r\n\r\n" {
                    if stream.write_all(&[*byte]).is_err() {
                        break;
                    }
                    std::thread::sleep(delay);
                }
            }
        });
        let (answer, took) = healthy_within(&path, Duration::from_millis(300), Duration::from_secs(10)).unwrap();
        assert!(!answer, "a status line that took {took:?} counted");
        assert!(took < Duration::from_secs(1), "{took:?}");
        // One that answers within the deadline still counts (the server may still be writing to the first for up to
        // 2 s: a write to a closed peer need not fail at once).
        let (answer, _) = healthy_within(&path, Duration::from_secs(5), Duration::from_secs(10)).unwrap();
        assert!(answer);
        let _ = server.join();
        std::fs::remove_dir_all(&dir).unwrap();
    }

    /// On Linux a connect to a Unix socket whose queue is full waits until a connection is accepted (macOS refuses
    /// it at once, so there is nothing to show there).
    #[cfg(target_os = "linux")]
    #[test]
    fn a_health_probe_to_a_socket_whose_queue_is_full_ends_at_its_deadline() {
        let dir = std::env::temp_dir().join(format!("sgw-queue-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir(&dir).unwrap();
        let path = dir.join(SOCKET_FILE);
        // Filling the queue holds one file per place in it (`net.core.somaxconn`), while the other tests of this
        // binary run beside it: skipped, before anything is opened, unless this process may open that many and more.
        let queue: u64 = std::fs::read_to_string("/proc/sys/net/core/somaxconn")
            .ok()
            .and_then(|text| text.trim().parse().ok())
            .unwrap_or(u64::MAX);
        let open_files: u64 = std::fs::read_to_string("/proc/self/limits")
            .ok()
            .and_then(|text| {
                let line = text.lines().find(|line| line.starts_with("Max open files"))?.to_owned();
                match line.split_whitespace().nth(3)? {
                    "unlimited" => Some(u64::MAX),
                    soft => soft.parse().ok(),
                }
            })
            .unwrap_or(0);
        if open_files < queue.saturating_add(2048) {
            eprintln!("skipped: a queue of {queue} cannot be filled with at most {open_files} open files");
            std::fs::remove_dir_all(&dir).unwrap();
            return;
        }
        // Never accepts.
        let listener = std::os::unix::net::UnixListener::bind(&path).unwrap();
        let mut held = Vec::new();
        loop {
            match connect_within(&path, Duration::from_secs(1)) {
                Some(Ok(stream)) => held.push(stream),
                Some(Err(error)) if error.raw_os_error() == Some(24) => {
                    // EMFILE: the queue (`net.core.somaxconn`) is longer than this process may open files for.
                    eprintln!("skipped: the socket's queue could not be filled ({error})");
                    std::fs::remove_dir_all(&dir).unwrap();
                    return;
                }
                Some(Err(error)) => panic!("{error}"),
                None => break,
            }
        }
        let probed = healthy_within(&path, Duration::from_millis(300), Duration::from_secs(5));
        // The connects still waiting end with the listener.
        drop(listener);
        drop(held);
        let (answer, took) = probed.expect("the probe was still waiting to connect after 5 s");
        assert!(!answer);
        assert!(took < Duration::from_secs(1), "{took:?}");
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
