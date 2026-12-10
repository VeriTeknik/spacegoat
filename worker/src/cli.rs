// SPDX-License-Identifier: AGPL-3.0-or-later
//! The command line: `enroll`, `run`, `status`, `pause`, `drain`, `leave`.
//!
//! Every command takes `--state-dir DIR`; without it the state directory is `~/Library/Application
//! Support/spacegoat-worker` on macOS, and `$XDG_STATE_HOME/spacegoat-worker` (or `~/.local/state/spacegoat-worker`)
//! elsewhere. Every command checks it the same way, with the same words (`statedir::check`).
//!
//! - `enroll --base-url URL --relay URL [--accept-consent VERSION]`: shows the consent text and asks for it (or takes
//!   `--accept-consent` naming the current version, for a run with no person at the keyboard), then creates the state
//!   directory if it is missing, records the consent, makes the key if there is none (an existing key is kept, never
//!   replaced) and records the two addresses. A consent already recorded for the current text and the same addresses
//!   is not asked again; other addresses are asked for again, and refused while the worker is paired (`worker.id`).
//!   Then it pairs with the panel (`enroll` module): it shows a pairing code and the fingerprint, asks the panel until
//!   a person there confirms, and records the `workerId` it is given (`worker.id`). It holds the state directory's
//!   lock while it waits. A worker that is paired already is not paired again. SIGTERM or SIGINT stop the waiting
//!   (exit 1): the key, the consent and the pairing code stay (`pairing.code`, deleted once paired), and `enroll`
//!   again shows the same code.
//! - `run`: holds the lock, keeps the model list and the model process current (`engine`) and works for the relay
//!   (`relay`, `jobs`) until SIGTERM or SIGINT (exit 0), until a `drain` asked of it is done (exit 0), or until the
//!   relay says the worker is revoked (exit 1). It refuses a worker that is not enrolled, not paired, or whose consent
//!   is to another text.
//! - `status`: prints the state as JSON (see `status`); it changes nothing.
//! - `pause [--off]`, `drain [--off]`: leave (or remove) the marker the running worker reads (`config` module). A
//!   marker is left only where a key is: with none, no worker is there to ask (exit 1).
//! - `leave [--yes]`: asks, then deletes the key, the worker id, the downloaded models, the model list and the highest
//!   `seq` taken, the control marker and the consent. It keeps `config.json` (two addresses, nothing secret) and the lock file. The hub service is not told:
//!   the panel lists the worker until it is revoked there.
//!
//! Exit codes, decided in one place: 0 success; 1 the command ran and did not do it (no consent given, pairing
//! stopped before the panel confirmed, `leave` not confirmed, a file it could not write, a worker the relay says is
//! revoked); 2 it could not start (usage, the state directory or a file of the worker's own in it, another worker
//! holding the lock, a worker that is not enrolled or not paired). The private key is never printed, nor
//! the content of any file.

use std::ffi::OsString;
use std::fmt::Display;
use std::io::{BufRead, Write};
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::Duration;

use crate::config::{self, Config, Mode};
use crate::consent;
use crate::enroll::{self, Outcome, Pairing};
use crate::inference;
use crate::keystore::{self, FileKeyStore, KeyStoreError};
use crate::models;
use crate::statedir::{
    self, Access, CONFIG_FILE, CONSENT_FILE, CONTROL_FILE, ID_FILE, KEY_FILE, LIST_FILE, LIST_REFUSAL_FILE,
    LIST_SEQ_FILE, MODELS_DIR, PAIRING_CODE_FILE, StateDirError,
};
use crate::{budget, engine, relay};

pub const USAGE: &str = "usage: spacegoat-worker [-h] [--version] {enroll,run,status,pause,drain,leave} ...

commands:
  enroll --base-url URL --relay URL [--accept-consent VERSION]
                    agree to what the worker shares, make its key, record where it connects
                    and pair it with the panel
  run               work for the relay until stopped (SIGTERM or SIGINT), until a drain is done,
                    or until the relay says this worker is revoked (exit status 1)
  status            print where the worker stands, as JSON
  pause [--off]     ask the running worker to take no new job (--off: take jobs again)
  drain [--off]     ask it to finish its open jobs and stop (--off: withdraw the request)
  leave [--yes]     delete the key, the worker id, the models, the model list and the consent

every command takes --state-dir DIR (default: ~/Library/Application Support/spacegoat-worker on macOS,
$XDG_STATE_HOME/spacegoat-worker or ~/.local/state/spacegoat-worker elsewhere)

exit status: 0 success, 1 the command ran and did not do it, 2 it could not start
";

/// Success.
pub const EXIT_OK: u8 = 0;
/// The command ran and did not do what was asked.
pub const EXIT_FAILED: u8 = 1;
/// The command could not start.
pub const EXIT_USAGE: u8 = 2;

/// How often `run` looks at the stop flag.
const STOP_POLL: Duration = Duration::from_millis(100);
/// The longest `run` waits for the relay connection's blocking tasks when it stops.
const RUNTIME_SHUTDOWN: Duration = Duration::from_secs(5);

/// What `run` is started with besides the contract's values: tests give their own model process pin, memory readings,
/// clock and shorter waits. The binary uses `Default`: the embedded pin, the system's memory and clock, the contract's
/// waits.
#[derive(Clone, Default)]
pub struct RunSetup {
    /// The pin the model process's binary is checked against; `None` is `inference::Pin::embedded()`.
    pub pin: Option<inference::Pin>,
    /// Where memory is read; `None` is `budget::SystemMemory`.
    pub memory: Option<Arc<dyn budget::MemoryReader>>,
    /// The clock the model list is judged with; `None` is the system's.
    pub clock: Option<engine::Clock>,
    pub relay: relay::Timing,
    pub model_process: inference::Timing,
    pub downloads: models::Limits,
    pub manager: engine::ManagerTiming,
}

impl std::fmt::Debug for RunSetup {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("RunSetup")
            .field("pin", &self.pin)
            .field("relay", &self.relay)
            .field("model_process", &self.model_process)
            .field("downloads", &self.downloads)
            .field("manager", &self.manager)
            .finish_non_exhaustive()
    }
}

/// How a command line is run: by the binary (`run`), or by a test or an embedding program (`run_with`).
#[derive(Debug, Clone)]
pub struct Options {
    /// `run`, and `enroll` while it waits for the panel, return once this is set; `run` (the function) sets it on
    /// SIGTERM and SIGINT.
    pub stop: Arc<AtomicBool>,
    /// The user the state directory must belong to; `None` is the user this process runs as. Tests set another to
    /// see the refusal; the binary never does.
    #[doc(hidden)]
    pub expected_owner: Option<u32>,
    /// Plain `http` and `ws` to 127.0.0.1 or [::1], for a fake panel and relay in tests. The binary never sets it,
    /// and no command line option does: a release build talks `https` and `wss` only.
    #[doc(hidden)]
    pub allow_loopback_http: bool,
    /// Whether `enroll` pairs, and with which waits. The binary pairs with the contract's (`Pairing::default`);
    /// tests shorten the waits, or skip pairing to test the steps before it without a network.
    #[doc(hidden)]
    pub pairing: Pairing,
    /// Trust the published test key this build embeds in place of the official model list key
    /// (`models::OFFICIAL_LIST_KEY_IS_PLACEHOLDER`). Tests sign lists with it; the binary never sets it, so a build
    /// without an official key takes only lists signed with a `trustedListKey` from `config.json`.
    #[doc(hidden)]
    pub trust_test_list_key: bool,
    /// What `run` is started with (`RunSetup`); the binary uses the default.
    #[doc(hidden)]
    pub run: RunSetup,
}

impl Default for Options {
    fn default() -> Self {
        Self {
            stop: Arc::new(AtomicBool::new(false)),
            expected_owner: None,
            allow_loopback_http: false,
            pairing: Pairing::default(),
            trust_test_list_key: false,
            run: RunSetup::default(),
        }
    }
}

/// Run the command line `args` (without the program name), with SIGTERM and SIGINT handlers for `run`.
pub fn run(
    args: impl IntoIterator<Item = OsString>,
    stdin: &mut dyn BufRead,
    stdout: &mut dyn Write,
    stderr: &mut dyn Write,
) -> u8 {
    execute(args, stdin, stdout, stderr, Options::default(), true)
}

/// The same with the given options and with SIGTERM and SIGINT handlers: for a test program that runs the worker as
/// its own process (`examples/test-worker.rs`).
#[doc(hidden)]
pub fn run_with_signals(
    args: impl IntoIterator<Item = OsString>,
    stdin: &mut dyn BufRead,
    stdout: &mut dyn Write,
    stderr: &mut dyn Write,
    options: Options,
) -> u8 {
    execute(args, stdin, stdout, stderr, options, true)
}

/// The same without signal handlers: `run` stops when `options.stop` is set.
pub fn run_with(
    args: impl IntoIterator<Item = OsString>,
    stdin: &mut dyn BufRead,
    stdout: &mut dyn Write,
    stderr: &mut dyn Write,
    options: Options,
) -> u8 {
    execute(args, stdin, stdout, stderr, options, false)
}

/// Say why the command could not start; its exit code.
fn could_not_start(stderr: &mut dyn Write, reason: impl Display) -> u8 {
    let _ = writeln!(stderr, "{reason}");
    EXIT_USAGE
}

/// Say why the command, once started, did not do it; its exit code.
fn failed(stderr: &mut dyn Write, reason: impl Display) -> u8 {
    let _ = writeln!(stderr, "{reason}");
    EXIT_FAILED
}

/// Write `text` to standard output whole and flush it.
fn emit(stdout: &mut dyn Write, text: &str) -> std::io::Result<()> {
    stdout.write_all(text.as_bytes())?;
    stdout.flush()
}

#[derive(Debug, PartialEq, Eq)]
enum Command {
    Help,
    Version,
    Enroll {
        state_dir: PathBuf,
        base_url: String,
        relay: String,
        accept_consent: Option<String>,
    },
    Run {
        state_dir: PathBuf,
    },
    Status {
        state_dir: PathBuf,
    },
    Control {
        state_dir: PathBuf,
        mode: Mode,
        off: bool,
    },
    Leave {
        state_dir: PathBuf,
        yes: bool,
    },
}

fn execute(
    args: impl IntoIterator<Item = OsString>,
    stdin: &mut dyn BufRead,
    stdout: &mut dyn Write,
    stderr: &mut dyn Write,
    options: Options,
    signals: bool,
) -> u8 {
    let command = match parse(args, default_state_dir()) {
        Ok(command) => command,
        Err(reason) => return could_not_start(stderr, format!("{USAGE}spacegoat-worker: error: {reason}")),
    };
    let owner = options.expected_owner;
    match command {
        Command::Help => match emit(stdout, USAGE) {
            Ok(()) => EXIT_OK,
            Err(error) => failed(stderr, error),
        },
        Command::Version => match emit(stdout, concat!("spacegoat-worker ", env!("CARGO_PKG_VERSION"), "\n")) {
            Ok(()) => EXIT_OK,
            Err(error) => failed(stderr, error),
        },
        Command::Enroll {
            state_dir,
            base_url,
            relay,
            accept_consent,
        } => {
            let request = EnrollRequest {
                state_dir: &state_dir,
                base_url: &base_url,
                relay: &relay,
                accept_consent: accept_consent.as_deref(),
                owner,
                allow_loopback_http: options.allow_loopback_http,
                pairing: options.pairing,
                stop: &options.stop,
                signals,
            };
            enroll(&request, stdin, stdout, stderr)
        }
        Command::Run { state_dir } => run_worker(&state_dir, &options, signals, stderr),
        Command::Status { state_dir } => status(&state_dir, owner, options.trust_test_list_key, stdout, stderr),
        Command::Control { state_dir, mode, off } => control(&state_dir, mode, off, owner, stdout, stderr),
        Command::Leave { state_dir, yes } => leave(&state_dir, yes, owner, stdin, stdout, stderr),
    }
}

/// The state directory used without `--state-dir` (see the module); `None` when the environment names no home.
fn default_state_dir() -> Option<PathBuf> {
    let home = std::env::var_os("HOME")
        .filter(|home| !home.is_empty())
        .map(PathBuf::from);
    if cfg!(target_os = "macos") {
        return home.map(|home| home.join("Library/Application Support/spacegoat-worker"));
    }
    match std::env::var_os("XDG_STATE_HOME").filter(|dir| !dir.is_empty()) {
        // The XDG rule: a relative path there is invalid and is ignored.
        Some(dir) if Path::new(&dir).is_absolute() => Some(PathBuf::from(dir).join("spacegoat-worker")),
        _ => home.map(|home| home.join(".local/state/spacegoat-worker")),
    }
}

fn parse(args: impl IntoIterator<Item = OsString>, default_state_dir: Option<PathBuf>) -> Result<Command, String> {
    let mut args = args
        .into_iter()
        .map(|arg| arg.into_string().map_err(|_| "arguments must be UTF-8 text".to_owned()))
        .collect::<Result<Vec<String>, String>>()?
        .into_iter();
    let command = match args.next() {
        None => return Err("a command is required (enroll, run, status, pause, drain or leave)".to_owned()),
        Some(first) => first,
    };
    // What each command takes: the option names, and whether each takes a value.
    let takes: &[(&str, bool)] = match command.as_str() {
        "-h" | "--help" => return Ok(Command::Help),
        "--version" => return Ok(Command::Version),
        "enroll" => &[
            ("--state-dir", true),
            ("--base-url", true),
            ("--relay", true),
            ("--accept-consent", true),
        ],
        "run" | "status" => &[("--state-dir", true)],
        "pause" | "drain" => &[("--state-dir", true), ("--off", false)],
        "leave" => &[("--state-dir", true), ("--yes", false)],
        other if other.starts_with('-') => return Err(format!("unknown option {}", shown(other))),
        other => return Err(format!("unknown command {}", shown(other))),
    };
    let mut given: Vec<(&str, String)> = Vec::new();
    while let Some(arg) = args.next() {
        if arg == "-h" || arg == "--help" {
            return Ok(Command::Help);
        }
        let (name, inline) = match arg.split_once('=') {
            Some((name, value)) if name.starts_with("--") => (name.to_owned(), Some(value.to_owned())),
            _ => (arg.clone(), None),
        };
        let Some((option, needs_value)) = takes.iter().find(|(known, _)| *known == name) else {
            return Err(if name.starts_with('-') {
                format!("unknown option {}", shown(&name))
            } else {
                format!("unexpected argument {}", shown(&name))
            });
        };
        if given.iter().any(|(seen, _)| seen == option) {
            return Err(format!("{option} is given twice"));
        }
        let value = match (needs_value, inline) {
            (true, Some(value)) => value,
            (true, None) => match args.next() {
                Some(value) if !value.starts_with('-') => value,
                _ => return Err(format!("{option} needs a value")),
            },
            (false, Some(_)) => return Err(format!("{option} takes no value")),
            (false, None) => String::new(),
        };
        if *needs_value && value.is_empty() {
            return Err(format!("{option} needs a value"));
        }
        given.push((option, value));
    }
    let value = |name: &str| {
        given
            .iter()
            .find(|(seen, _)| *seen == name)
            .map(|(_, value)| value.clone())
    };
    let required = |name: &str| value(name).ok_or_else(|| format!("{name} is required"));
    let state_dir = match value("--state-dir") {
        Some(dir) => PathBuf::from(dir),
        None => default_state_dir.ok_or("--state-dir is required: HOME is not set")?,
    };
    // Made absolute once, here, so every command and everything derived from it (the model process's binary, socket
    // and model, which it is started with in another working directory) means the same file.
    let state_dir = std::path::absolute(&state_dir).map_err(|e| format!("--state-dir {}: {e}", state_dir.display()))?;
    Ok(match command.as_str() {
        "enroll" => Command::Enroll {
            state_dir,
            base_url: required("--base-url")?,
            relay: required("--relay")?,
            accept_consent: value("--accept-consent"),
        },
        "run" => Command::Run { state_dir },
        "status" => Command::Status { state_dir },
        "pause" | "drain" => Command::Control {
            state_dir,
            mode: if command == "pause" { Mode::Pause } else { Mode::Drain },
            off: value("--off").is_some(),
        },
        _ => Command::Leave {
            state_dir,
            yes: value("--yes").is_some(),
        },
    })
}

/// An argument as an error may repeat it: plain printable text of reasonable length, or nothing.
fn shown(arg: &str) -> String {
    if arg.len() <= 64 && arg.bytes().all(|b| b.is_ascii_graphic()) {
        arg.to_owned()
    } else {
        "(not shown)".to_owned()
    }
}

/// Ask a yes-or-no question on `stdout` and read one line from `stdin`: only `y` or `yes` is a yes, and the end of
/// input is a no.
fn ask(question: &str, stdin: &mut dyn BufRead, stdout: &mut dyn Write) -> bool {
    if emit(stdout, question).is_err() {
        return false;
    }
    let mut answer = String::new();
    match stdin.read_line(&mut answer) {
        Ok(_) => consent::is_yes(&answer),
        Err(_) => false,
    }
}

struct EnrollRequest<'a> {
    state_dir: &'a Path,
    base_url: &'a str,
    relay: &'a str,
    accept_consent: Option<&'a str>,
    owner: Option<u32>,
    allow_loopback_http: bool,
    pairing: Pairing,
    stop: &'a Arc<AtomicBool>,
    signals: bool,
}

fn enroll(request: &EnrollRequest<'_>, stdin: &mut dyn BufRead, stdout: &mut dyn Write, stderr: &mut dyn Write) -> u8 {
    let (state_dir, owner) = (request.state_dir, request.owner);
    let config = match Config::new(request.base_url, request.relay, request.allow_loopback_http) {
        Ok(config) => config,
        Err(reason) => return could_not_start(stderr, format!("{USAGE}spacegoat-worker: error: {reason}")),
    };
    // A directory that is there is judged before anything is asked or written: a refusal must not follow a consent.
    let exists = std::fs::symlink_metadata(state_dir).is_ok();
    if exists && let Err(error) = statedir::check(state_dir, Access::Write, owner) {
        return could_not_start(stderr, error);
    }
    // A paired worker belongs to the panel it was paired with: its addresses change only after `leave`.
    if exists && let Some(refusal) = address_change_refusal(state_dir, &config) {
        return failed(stderr, refusal);
    }
    // The consent text names the panel and the relay, so a consent covers the addresses it was shown with: one to
    // another version, or to other addresses, is asked for again.
    let covered = exists && consent_covers(state_dir, &config);

    if !covered {
        let text = consent::text(&config.base_url, &config.relay);
        if let Err(error) = emit(stdout, &text) {
            return failed(
                stderr,
                format!("the consent text could not be shown ({error}); no key was made"),
            );
        }
        let accepted = match request.accept_consent {
            Some(version) if version == consent::VERSION => true,
            Some(version) => {
                return failed(
                    stderr,
                    format!(
                        "--accept-consent {} is not the text shown, which is version {}; no key was made",
                        shown(version),
                        consent::VERSION
                    ),
                );
            }
            None => ask(
                &format!("\nDo you agree to consent text {}? [y/N] ", consent::VERSION),
                stdin,
                stdout,
            ),
        };
        if !accepted {
            return failed(stderr, "consent not given; no key was made");
        }
    }

    if let Err(error) = statedir::create_if_missing(state_dir) {
        return failed(
            stderr,
            format!("state directory {}: cannot be created: {error}", state_dir.display()),
        );
    }
    if let Err(error) = statedir::check(state_dir, Access::Write, owner) {
        return could_not_start(stderr, error);
    }
    let _lock = match statedir::lock(state_dir) {
        Ok(lock) => lock,
        Err(error) => return could_not_start(stderr, error),
    };
    if let Err(error) = statedir::remove_leftover_temporaries(state_dir) {
        return failed(stderr, StateDirError::Io(state_dir.to_path_buf(), error));
    }
    // What was read before the lock is read again under it: a `leave` or another `enroll` may have changed it
    // meanwhile. A consent seen then is not a consent now; only one given in this invocation is recorded.
    if let Some(refusal) = address_change_refusal(state_dir, &config) {
        return failed(stderr, refusal);
    }
    if !consent_covers(state_dir, &config) {
        if covered {
            return failed(
                stderr,
                "the consent or the addresses changed meanwhile; no key was made",
            );
        }
        // The consent is recorded before the key exists: a key never sits in a state directory without it.
        if let Err(error) = consent::record(&state_dir.join(CONSENT_FILE)) {
            return failed(stderr, format!("{error}; no key was made"));
        }
    }
    let store = FileKeyStore::new(state_dir.join(KEY_FILE));
    if !store.exists() {
        match store.create() {
            // Made meanwhile: kept, as any existing key is.
            Ok(()) | Err(KeyStoreError::AlreadyExists(_)) => {}
            Err(error) => return failed(stderr, error),
        }
    }
    let key = match store.load() {
        Ok(key) => key,
        Err(error) => return could_not_start(stderr, error),
    };
    // A code kept for other addresses was shown for another panel: it is not sent to this one, where anyone who saw
    // it could claim the worker.
    let same_addresses = matches!(Config::read(&state_dir.join(CONFIG_FILE)), Ok(Some(recorded)) if recorded == config);
    if !same_addresses && let Err(error) = crate::fsutil::remove_own_file(&state_dir.join(PAIRING_CODE_FILE)) {
        return failed(stderr, format!("{PAIRING_CODE_FILE}: {error}"));
    }
    if let Err(error) = config.write(&state_dir.join(CONFIG_FILE)) {
        return failed(stderr, error);
    }
    let report = format!(
        "\nkey id:      {}\npublic key:  {}\nfingerprint: {}\n",
        keystore::KEY_ID,
        keystore::public_key_text(&key),
        keystore::fingerprint(&key),
    );
    let said = |stdout: &mut dyn Write, stderr: &mut dyn Write, text: &str| match emit(stdout, text) {
        Ok(()) => EXIT_OK,
        Err(error) => failed(
            stderr,
            format!("the worker was enrolled; its output could not be written: {error}"),
        ),
    };
    match config::read_worker_id(&state_dir.join(ID_FILE)) {
        Ok(Some(id)) => {
            return said(
                stdout,
                stderr,
                &format!("{report}paired already: worker id {id}; `spacegoat-worker run` starts it\n"),
            );
        }
        Ok(None) => {}
        Err(error) => return could_not_start(stderr, error),
    }
    let timing = match request.pairing {
        Pairing::With(timing) => timing,
        Pairing::Skip => return said(stdout, stderr, &format!("{report}not paired: pairing was skipped\n")),
    };
    let panel = match enroll::Panel::new(&config.base_url, request.allow_loopback_http, &timing) {
        Ok(panel) => panel,
        Err(reason) => return failed(stderr, format!("{reason}; not paired")),
    };
    if request.signals {
        // The first signal sets the flag, which the pairing loop reads between requests and during its waits; a
        // request already on the wire may hold it for up to its timeout. A second signal exits at once (status 1):
        // the shutdown is registered first, so it is armed only once the flag is set (signal-hook's double CTRL+C).
        for signal in [signal_hook::consts::SIGTERM, signal_hook::consts::SIGINT] {
            let registered = signal_hook::flag::register_conditional_shutdown(
                signal,
                i32::from(EXIT_FAILED),
                Arc::clone(request.stop),
            )
            .and_then(|_| signal_hook::flag::register(signal, Arc::clone(request.stop)));
            if let Err(error) = registered {
                return failed(stderr, format!("cannot handle signals: {error}; not paired"));
            }
        }
    }
    if let Err(error) = emit(stdout, &report) {
        return failed(
            stderr,
            format!("the fingerprint could not be shown ({error}); not paired"),
        );
    }
    let code_file = state_dir.join(PAIRING_CODE_FILE);
    let id = match enroll::pair_keeping(&panel, &key, &timing, request.stop, stdout, &code_file) {
        Outcome::Enrolled(id) => id,
        Outcome::Stopped => {
            return failed(
                stderr,
                "stopped: not paired; the key and the pairing code are kept, and `spacegoat-worker enroll` again \
                 shows the same code while the panel still holds it",
            );
        }
        Outcome::NoRandom => {
            return failed(stderr, "the system's random generator gave no pairing code; not paired");
        }
    };
    // Recorded before it is used, under the lock held since before the key was read.
    if let Err(error) = config::write_worker_id(&state_dir.join(ID_FILE), &id) {
        return failed(
            stderr,
            format!("the panel paired this worker as {id}, but its id could not be recorded: {error}"),
        );
    }
    // The code is used up.
    if let Err(error) = crate::fsutil::remove_own_file(&code_file) {
        let _ = writeln!(stderr, "{PAIRING_CODE_FILE} could not be removed: {error}");
    }
    said(
        stdout,
        stderr,
        &format!("paired: worker id {id}; `spacegoat-worker run` starts it\n"),
    )
}

/// Whether the consent recorded is to the current text AND was given with these addresses (the ones `config.json`
/// records, written by the `enroll` that recorded the consent). Anything unreadable is no.
fn consent_covers(state_dir: &Path, config: &Config) -> bool {
    let current = matches!(consent::read(&state_dir.join(CONSENT_FILE)), Ok(Some(found)) if found.is_current());
    current && matches!(Config::read(&state_dir.join(CONFIG_FILE)), Ok(Some(recorded)) if recorded == *config)
}

/// Why `enroll` may not record these addresses: the worker is paired (`worker.id` exists, readable or not) and they
/// are not the ones it was paired under. `None` when it may.
fn address_change_refusal(state_dir: &Path, config: &Config) -> Option<String> {
    if std::fs::symlink_metadata(state_dir.join(ID_FILE)).is_err() {
        return None;
    }
    match Config::read(&state_dir.join(CONFIG_FILE)) {
        Ok(Some(recorded)) if recorded == *config => None,
        _ => Some(
            "this worker is paired with the panel it was enrolled with; its addresses change only after \
             `spacegoat-worker leave`; nothing was changed"
                .to_owned(),
        ),
    }
}

fn run_worker(state_dir: &Path, options: &Options, signals: bool, stderr: &mut dyn Write) -> u8 {
    let (owner, stop) = (options.expected_owner, &options.stop);
    if let Err(error) = statedir::check(state_dir, Access::Write, owner) {
        return could_not_start(stderr, error);
    }
    let _lock = match statedir::lock(state_dir) {
        Ok(lock) => lock,
        Err(error) => return could_not_start(stderr, error),
    };
    if let Err(error) = statedir::remove_leftover_temporaries(state_dir) {
        return could_not_start(stderr, StateDirError::Io(state_dir.to_path_buf(), error));
    }
    let not_enrolled = |why: &str| format!("{why}; run `spacegoat-worker enroll` first");
    match consent::read(&state_dir.join(CONSENT_FILE)) {
        Ok(Some(found)) if found.is_current() => {}
        Ok(Some(_)) => {
            return could_not_start(
                stderr,
                not_enrolled("the consent recorded is to another version of the text; it must be given again"),
            );
        }
        Ok(None) => return could_not_start(stderr, not_enrolled("not enrolled: no consent is recorded")),
        Err(error) => return could_not_start(stderr, not_enrolled(&error.to_string())),
    }
    let key = match FileKeyStore::new(state_dir.join(KEY_FILE)).load() {
        Ok(key) => key,
        Err(KeyStoreError::NoKey(_)) => return could_not_start(stderr, not_enrolled("not enrolled: no key")),
        Err(error) => return could_not_start(stderr, error),
    };
    let config = match Config::read(&state_dir.join(CONFIG_FILE)) {
        Ok(Some(config)) => config,
        Ok(None) => return could_not_start(stderr, not_enrolled("not enrolled: no addresses are recorded")),
        Err(error) => return could_not_start(stderr, error),
    };
    let worker_id = match config::read_worker_id(&state_dir.join(ID_FILE)) {
        Ok(Some(id)) => id,
        Ok(None) => {
            return could_not_start(
                stderr,
                not_enrolled("not paired: the panel has not confirmed this worker"),
            );
        }
        Err(error) => return could_not_start(stderr, error),
    };
    // The relay client is the guard against plain ws: `config.json` is read with the loopback allowance.
    let dial = match relay::Dial::of(&config.relay, options.allow_loopback_http) {
        Ok(dial) => dial,
        Err(why) => return could_not_start(stderr, format!("{CONFIG_FILE}: {why}")),
    };
    let settings = match models::Settings::read(&state_dir.join(CONFIG_FILE)) {
        Ok(settings) => settings,
        Err(error) => return could_not_start(stderr, error),
    };
    // Under the lock: made 0700 if missing, refused if it is a link, another's or open to others, swept.
    let models_dir = match models::ModelsDir::prepare(state_dir) {
        Ok(dir) => dir,
        Err(error) => return could_not_start(stderr, format!("{MODELS_DIR}: {error}")),
    };
    let catalog = match models::TrustRoot::resolve(&settings, options.trust_test_list_key) {
        Ok(root) => match models::Catalog::open(state_dir, root) {
            Ok(catalog) => Ok(catalog),
            Err(error) => return could_not_start(stderr, error),
        },
        Err(why) => Err(why.to_string()),
    };
    // A drain asked of a worker that was not running is not this run's: it is withdrawn, and the worker runs.
    let control_path = state_dir.join(CONTROL_FILE);
    if matches!(config::read_control(&control_path), Ok(Some(Mode::Drain)))
        && let Err(error) = config::remove_control(&control_path)
    {
        return could_not_start(stderr, error);
    }
    // Set by every SIGTERM and SIGINT; `watch_second_signal` counts them.
    let signal_hit = Arc::new(AtomicBool::new(false));
    if signals {
        // The first signal sets the stop flag: the relay connection closes, the model process is stopped and the
        // worker exits 0. A second signal kills the model process and exits at once (status 1), as `enroll` exits
        // on its second: no model process is left behind by the documented way to stop.
        for signal in [signal_hook::consts::SIGTERM, signal_hook::consts::SIGINT] {
            let registered = signal_hook::flag::register(signal, Arc::clone(stop))
                .and_then(|_| signal_hook::flag::register(signal, Arc::clone(&signal_hit)));
            if let Err(error) = registered {
                return failed(stderr, format!("cannot handle signals: {error}"));
            }
        }
    }
    let setup = &options.run;
    let clock = setup.clock.clone().unwrap_or_else(engine::system_clock);
    let client = match &catalog {
        Ok(_) => match models::ModelClient::new(&config.base_url, options.allow_loopback_http, setup.downloads) {
            Ok(client) => Some(client),
            Err(why) => return could_not_start(stderr, why),
        },
        Err(_) => None,
    };
    let no_list = catalog.as_ref().err().cloned();
    let engine = Arc::new(engine::Engine::new(state_dir, settings.clone(), catalog, clock));
    let run_done = Arc::new(AtomicBool::new(false));
    if signals {
        let (hit, done, engine) = (Arc::clone(&signal_hit), Arc::clone(&run_done), Arc::clone(&engine));
        let watch = std::thread::Builder::new().name("signals".to_owned()).spawn(move || {
            watch_second_signal(&hit, &done, || {
                kill_model_process(&engine);
                std::process::exit(i32::from(EXIT_FAILED));
            });
        });
        if let Err(error) = watch {
            return failed(stderr, format!("cannot handle signals: {error}"));
        }
    }
    let pin = match &setup.pin {
        Some(pin) => Ok(pin.clone()),
        None => inference::Pin::embedded(),
    };
    let reader: Arc<dyn budget::MemoryReader> = setup.memory.clone().unwrap_or_else(|| Arc::new(budget::SystemMemory));
    let budget = budget::Budget {
        memory_bytes: settings.memory_budget,
        free_floor_bytes: settings.free_memory_floor,
    };
    let (process_timing, starter_dir) = (setup.model_process, state_dir.to_path_buf());
    let starter: engine::Starter = Box::new(move |model| {
        let pin = pin
            .as_ref()
            .map_err(|why| inference::NotStartable::PinUnreadable(why.to_string()))?;
        // One job at a time in this version (`ready.slots` 1).
        inference::Supervisor::start(&starter_dir, pin, model, 1, budget, Arc::clone(&reader), process_timing)
    });
    let (log, mut lines) = relay::Log::new();
    let halt = Arc::new(AtomicBool::new(false));
    let manager = engine::Manager {
        engine: Arc::clone(&engine),
        client,
        key: key.clone(),
        worker_id: worker_id.clone(),
        models: models_dir,
        starter,
        timing: setup.manager,
        log: log.clone(),
        stop: Arc::clone(&halt),
    };
    let manager = match std::thread::Builder::new()
        .name("models".to_owned())
        .spawn(move || manager.run())
    {
        Ok(thread) => thread,
        Err(error) => return failed(stderr, format!("the model thread cannot be started: {error}")),
    };
    let runtime = match tokio::runtime::Builder::new_current_thread().enable_all().build() {
        Ok(runtime) => runtime,
        Err(error) => {
            halt.store(true, Ordering::Relaxed);
            let _ = manager.join();
            return failed(stderr, format!("the worker's runtime cannot be started: {error}"));
        }
    };
    // The line a supervisor (and the tests) wait for: the lock is held from here on.
    let _ = writeln!(
        stderr,
        "running: {} {} as worker {worker_id}; relay {}",
        keystore::KEY_ID,
        keystore::public_key_text(&key),
        config.relay
    );
    if let Some(why) = no_list {
        let _ = writeln!(stderr, "models: {why}");
    }
    let _ = stderr.flush();
    let context = relay::Context {
        dial,
        worker_id,
        key,
        engine: Arc::clone(&engine),
        timing: setup.relay,
        log,
        stop: Arc::clone(stop),
    };
    // The relay connection runs on a thread of its own; this thread writes the log to standard error, so that a
    // standard error that blocks holds up neither `pong` nor a timer (the log drops lines instead, and says how many).
    let halt_unstarted = Arc::clone(&halt);
    let ended = std::thread::scope(|scope| {
        let connection = std::thread::Builder::new()
            .name("relay".to_owned())
            .spawn_scoped(scope, move || {
                let ended = runtime.block_on(async {
                    let serve = relay::serve(&context);
                    tokio::pin!(serve);
                    loop {
                        tokio::select! {
                            ended = &mut serve => break ended,
                            () = tokio::time::sleep(STOP_POLL) => if stop.load(Ordering::Relaxed) {
                                halt.store(true, Ordering::Relaxed);
                            },
                        }
                    }
                });
                // The relay connection is closed; the model process is stopped by the manager on its way out.
                halt.store(true, Ordering::Relaxed);
                // A blocking task already started (a host name lookup, an admission reading free memory) is not
                // waited for longer than this; the model process is stopped by the manager right after.
                runtime.shutdown_timeout(RUNTIME_SHUTDOWN);
                let _ = manager.join();
                // The last `Log`: once it is gone, the writer below has every line and ends.
                drop(context);
                ended
            });
        let connection = match connection {
            Ok(connection) => connection,
            Err(error) => {
                // The model thread stops on its own, its model process with it.
                halt_unstarted.store(true, Ordering::Relaxed);
                return Err(format!("the relay thread cannot be started: {error}"));
            }
        };
        while let Some(line) = lines.next_blocking() {
            let dropped = lines.take_dropped();
            if dropped > 0 {
                let _ = writeln!(
                    stderr,
                    "log: {dropped} lines were dropped while standard error was not taking them"
                );
            }
            let _ = writeln!(stderr, "{line}");
            let _ = stderr.flush();
        }
        connection
            .join()
            .map_err(|_| "the relay thread ended unexpectedly".to_owned())
    });
    run_done.store(true, Ordering::Relaxed);
    let ended = match ended {
        Ok(ended) => ended,
        Err(why) => return failed(stderr, why),
    };
    match ended {
        relay::Ended::Stopped => {
            let _ = writeln!(stderr, "stopped");
            EXIT_OK
        }
        relay::Ended::Drained => {
            // The drain asked of this run is done: its marker goes with it.
            if let Err(error) = config::remove_control(&control_path) {
                let _ = writeln!(stderr, "drained; the marker could not be removed: {error}");
            }
            let _ = writeln!(stderr, "drained: stopped");
            EXIT_OK
        }
        relay::Ended::Revoked => failed(
            stderr,
            "revoked: the relay says the panel no longer lists this worker as active; it stopped and takes no more \
             work. `spacegoat-worker leave` deletes its key; enroll again to pair it anew",
        ),
    }
}

/// How often the second-signal watch looks at its flags.
const SIGNAL_POLL: Duration = Duration::from_millis(10);
/// The longest the second signal waits for `/bin/kill` before it exits anyway.
const KILL_WAIT: Duration = Duration::from_millis(300);

/// Call `on_second` once a second signal has come (`hit` is set by every signal; the first is taken here and the
/// stop flag does the rest), or return once `done` is set. Two signals that come within `SIGNAL_POLL` of each other
/// count as one.
fn watch_second_signal(hit: &AtomicBool, done: &AtomicBool, on_second: impl FnOnce()) {
    let mut seen = 0u32;
    while !done.load(Ordering::Relaxed) {
        if hit.swap(false, Ordering::SeqCst) {
            seen = seen.saturating_add(1);
            if seen >= 2 {
                on_second();
                return;
            }
        }
        std::thread::sleep(SIGNAL_POLL);
    }
}

/// On the second signal: SIGKILL to the model process this run started and has not yet reaped, and to nothing else.
/// The id comes from memory only (`Engine::model_pid`), never from `llama.pid`, which an earlier run may have left
/// naming a process that is no longer ours. Returns the id it signalled.
fn kill_model_process(engine: &engine::Engine) -> Option<u32> {
    let pid = engine.model_pid()?;
    if !kill_at_once(pid) {
        eprintln!("the model process {pid} could not be killed: no kill program could be run");
    }
    Some(pid)
}

/// The programs `kill_at_once` tries, in order: the usual two places, then a `kill` found on the inherited `PATH`.
const KILL_PROGRAMS: [&str; 3] = ["/bin/kill", "/usr/bin/kill", "kill"];

/// SIGKILL to process `pid`, best effort, through a `kill` program (sending a signal directly would need `unsafe`,
/// and no dependency of this crate offers it safely), waiting for it at most `KILL_WAIT`. `false` when none of
/// `KILL_PROGRAMS` could be run.
fn kill_at_once(pid: u32) -> bool {
    let spawned = KILL_PROGRAMS.iter().find_map(|program| {
        let mut command = std::process::Command::new(program);
        command
            .args(["-KILL", &pid.to_string()])
            .stdin(std::process::Stdio::null())
            .stdout(std::process::Stdio::null())
            .stderr(std::process::Stdio::null());
        if program.starts_with('/') {
            command.env_clear();
        }
        command.spawn().ok()
    });
    let Some(mut kill) = spawned else {
        return false;
    };
    let until = std::time::Instant::now() + KILL_WAIT;
    while std::time::Instant::now() < until {
        if !matches!(kill.try_wait(), Ok(None)) {
            break;
        }
        std::thread::sleep(SIGNAL_POLL);
    }
    true
}

/// `status` prints one JSON object, these fields in this order:
///
/// | Field | What it says |
/// |---|---|
/// | `enrolled` | Whether a key is there and a consent to the current text is recorded |
/// | `workerId` | The id the hub service gave at pairing, or `null` |
/// | `keyId`, `publicKey`, `fingerprint` | The key's id, public half and fingerprint, or `null` without a key |
/// | `consent` | The version of the text consented to, or `null` |
/// | `baseUrl`, `relay` | The addresses `enroll` recorded, or `null` |
/// | `control` | `pause` or `drain` while one is asked of the worker, otherwise `null` |
/// | `running` | Whether a worker holds the state directory's lock now |
/// | `listKey` | Whose key model lists are verified with: `official`, `self_built` or `test_key`; `null` when none |
/// | `listSeq`, `listExpires` | The model list held (`seq`, `expires`), or `null` |
/// | `model` | The SHA-256 of the model the list and the budget select now, or `null` |
/// | `modelReason` | Why no model may run, in plain words (no list, an expired list, none fits, not downloaded); `null` when the selected model's file is in `models/` |
/// | `listRefused` | Why the last list offered was not taken, or `null` |
///
/// The model fields are judged with this computer's clock at the moment `status` runs: a list that has expired since
/// it was taken is reported expired, whatever the running worker last did. The file of the model is checked by its
/// length only (the running worker checks its digest before loading it).
///
/// It never prints the private key. It refuses what `run` refuses about the state directory (exit 2), and a file of
/// the worker's own it cannot read; a directory that is fine but holds nothing gives a status of nothing. It writes
/// nothing but the moment's file that tells it which user it runs as.
fn status(
    state_dir: &Path,
    owner: Option<u32>,
    trust_test_list_key: bool,
    stdout: &mut dyn Write,
    stderr: &mut dyn Write,
) -> u8 {
    if let Err(error) = statedir::check(state_dir, Access::Read, owner) {
        return could_not_start(stderr, error);
    }
    let key = match FileKeyStore::new(state_dir.join(KEY_FILE)).load() {
        Ok(key) => Some(key),
        Err(KeyStoreError::NoKey(_)) => None,
        Err(error) => return could_not_start(stderr, error),
    };
    let consent = match consent::read(&state_dir.join(CONSENT_FILE)) {
        Ok(found) => found,
        Err(error) => return could_not_start(stderr, error),
    };
    let worker_id = match config::read_worker_id(&state_dir.join(ID_FILE)) {
        Ok(found) => found,
        Err(error) => return could_not_start(stderr, error),
    };
    let config = match Config::read(&state_dir.join(CONFIG_FILE)) {
        Ok(found) => found,
        Err(error) => return could_not_start(stderr, error),
    };
    let control = match config::read_control(&state_dir.join(CONTROL_FILE)) {
        Ok(found) => found,
        Err(error) => return could_not_start(stderr, error),
    };
    let running = match statedir::is_locked(state_dir) {
        Ok(running) => running,
        Err(error) => return could_not_start(stderr, error),
    };
    let models = match model_status(state_dir, trust_test_list_key) {
        Ok(models) => models,
        Err(error) => return could_not_start(stderr, error),
    };
    let enrolled = key.is_some() && consent.as_ref().is_some_and(consent::Consent::is_current);
    let text = |value: Option<String>| value.map_or(serde_json::Value::Null, serde_json::Value::String);
    // serde_json's map orders its keys; the order here is fixed by hand.
    let model_process = inference::binary_status(state_dir);
    // The running worker's own model process answers on the socket; only without one is an answer a leftover.
    let model_process_left = if running {
        None
    } else {
        inference::left_running_status(state_dir)
    };
    let fields: [(&str, serde_json::Value); 18] = [
        ("enrolled", enrolled.into()),
        ("workerId", text(worker_id)),
        ("keyId", text(key.as_ref().map(|_| keystore::KEY_ID.to_owned()))),
        ("publicKey", text(key.as_ref().map(keystore::public_key_text))),
        ("fingerprint", text(key.as_ref().map(keystore::fingerprint))),
        ("consent", text(consent.map(|c| c.version))),
        ("baseUrl", text(config.as_ref().map(|c| c.base_url.clone()))),
        ("relay", text(config.map(|c| c.relay))),
        ("control", text(control.map(|m| m.as_str().to_owned()))),
        ("running", running.into()),
        ("listKey", text(models.list_key.map(|p| p.as_str().to_owned()))),
        (
            "listSeq",
            models.list_seq.map_or(serde_json::Value::Null, serde_json::Value::from),
        ),
        ("listExpires", text(models.list_expires)),
        ("model", text(models.model)),
        ("modelReason", text(models.model_reason)),
        ("listRefused", text(models.list_refused)),
        // Why the model process would not be started (no release pinned for this platform, no binary, another
        // binary), or null when the pinned binary is in place.
        ("modelProcess", text(model_process)),
        // A model process a killed worker left running, with its id when `llama.pid` names it; null when none.
        ("modelProcessLeft", text(model_process_left)),
    ];
    let body: Vec<String> = fields
        .iter()
        .map(|(name, value)| format!("\"{name}\":{value}"))
        .collect();
    match emit(stdout, &format!("{{{}}}\n", body.join(","))) {
        Ok(()) => EXIT_OK,
        Err(error) => failed(
            stderr,
            format!("nothing was changed; the status could not be written: {error}"),
        ),
    }
}

/// The model fields of `status`.
struct ModelStatus {
    list_key: Option<models::Provenance>,
    list_seq: Option<u64>,
    list_expires: Option<String>,
    model: Option<String>,
    model_reason: Option<String>,
    list_refused: Option<String>,
}

fn model_status(state_dir: &Path, trust_test_list_key: bool) -> Result<ModelStatus, String> {
    let settings = models::Settings::read(&state_dir.join(CONFIG_FILE)).map_err(|e| e.to_string())?;
    let list_refused = models::last_refusal(state_dir).map_err(|e| e.to_string())?;
    let mut shown = ModelStatus {
        list_key: None,
        list_seq: None,
        list_expires: None,
        model: None,
        model_reason: None,
        list_refused,
    };
    let root = match models::TrustRoot::resolve(&settings, trust_test_list_key) {
        Ok(root) => root,
        Err(why) => {
            shown.model_reason = Some(why.to_string());
            return Ok(shown);
        }
    };
    shown.list_key = Some(root.provenance());
    let catalog = models::Catalog::open(state_dir, root).map_err(|e| e.to_string())?;
    if let Some(list) = catalog.held() {
        shown.list_seq = Some(list.seq());
        shown.list_expires = Some(list.expires().to_owned());
    }
    let readiness = catalog.readiness(std::time::SystemTime::now(), &settings);
    match readiness.model() {
        Some(model) => {
            shown.model = Some(model.sha256.clone());
            match models::looks_installed(state_dir, model) {
                Ok(true) => {}
                Ok(false) => {
                    shown.model_reason = Some(format!(
                        "model {} ({}) is selected and not downloaded yet",
                        model.sha256, model.name
                    ));
                }
                Err(error) => shown.model_reason = Some(error.to_string()),
            }
        }
        None => shown.model_reason = Some(readiness.to_string()),
    }
    Ok(shown)
}

fn control(
    state_dir: &Path,
    mode: Mode,
    off: bool,
    owner: Option<u32>,
    stdout: &mut dyn Write,
    stderr: &mut dyn Write,
) -> u8 {
    if let Err(error) = statedir::check(state_dir, Access::Write, owner) {
        return could_not_start(stderr, error);
    }
    let path = state_dir.join(CONTROL_FILE);
    // No lock: the running worker holds it, and the marker is for that worker to read.
    let said = if off {
        match config::read_control(&path) {
            Ok(Some(found)) if found != mode => {
                return failed(
                    stderr,
                    format!(
                        "the worker was asked to {}, not to {}; nothing was changed",
                        found.as_str(),
                        mode.as_str()
                    ),
                );
            }
            Ok(_) => {}
            Err(error) => return could_not_start(stderr, error),
        }
        match config::remove_control(&path) {
            Ok(true) => format!("{} withdrawn\n", mode.as_str()),
            Ok(false) => format!("no {} was asked; nothing was changed\n", mode.as_str()),
            Err(error) => return failed(stderr, error),
        }
    } else {
        // A marker is a request to a worker: with no key here there is none to ask.
        if std::fs::symlink_metadata(state_dir.join(KEY_FILE)).is_err() {
            return failed(
                stderr,
                format!(
                    "no worker is enrolled in {} (no key); nothing was asked",
                    state_dir.display()
                ),
            );
        }
        if let Err(error) = config::write_control(&path, mode) {
            return failed(stderr, error);
        }
        format!("{} asked of the worker\n", mode.as_str())
    };
    match emit(stdout, &said) {
        Ok(()) => EXIT_OK,
        Err(error) => failed(stderr, format!("done; its output could not be written: {error}")),
    }
}

fn leave(
    state_dir: &Path,
    yes: bool,
    owner: Option<u32>,
    stdin: &mut dyn BufRead,
    stdout: &mut dyn Write,
    stderr: &mut dyn Write,
) -> u8 {
    if let Err(error) = statedir::check(state_dir, Access::Write, owner) {
        return could_not_start(stderr, error);
    }
    let _lock = match statedir::lock(state_dir) {
        Ok(lock) => lock,
        Err(error) => return could_not_start(stderr, error),
    };
    if !yes
        && !ask(
            "This deletes the worker's key, its id, its models, its model list and the consent from this computer. \
             The key cannot be recovered. Leave? [y/N] ",
            stdin,
            stdout,
        )
    {
        return failed(stderr, "not confirmed; nothing was deleted");
    }
    // Before anything is deleted: what a worker that died left of its model process. No worker runs (the lock is
    // held), but its model process may still: then nothing is deleted and the owner is told which process to stop.
    if let Err(error) = inference::remove_leftover_socket(state_dir) {
        return failed(stderr, format!("nothing was deleted: {error}"));
    }
    // The key first: once it is gone, the worker cannot act as itself, whatever else fails. The consent last: a key
    // never stays behind without it.
    for name in [KEY_FILE, ID_FILE, CONTROL_FILE, PAIRING_CODE_FILE] {
        if let Err(error) = crate::fsutil::remove_own_file(&state_dir.join(name)) {
            return failed(stderr, format!("{name}: {error}"));
        }
    }
    if let Err(error) = remove_models(&state_dir.join(MODELS_DIR)) {
        return failed(stderr, format!("{MODELS_DIR}: {error}"));
    }
    // The model list and the highest seq taken: a worker enrolled again here starts with no list, as a new one does.
    for name in [LIST_FILE, LIST_SEQ_FILE, LIST_REFUSAL_FILE] {
        if let Err(error) = crate::fsutil::remove_own_file(&state_dir.join(name)) {
            return failed(stderr, format!("{name}: {error}"));
        }
    }
    if let Err(error) = crate::fsutil::remove_own_file(&state_dir.join(CONSENT_FILE)) {
        return failed(stderr, format!("{CONSENT_FILE}: {error}"));
    }
    // A key file that `enroll` was writing when the process died may still hold the key under a temporary name.
    if let Err(error) = statedir::remove_leftover_temporaries(state_dir) {
        return failed(stderr, format!("state directory {}: {error}", state_dir.display()));
    }
    if let Err(error) = crate::fsutil::fsync_directory(state_dir) {
        return failed(stderr, format!("state directory {}: {error}", state_dir.display()));
    }
    match emit(
        stdout,
        "left: the key, the worker id, the models, the model list and the consent are deleted; the panel lists this \
         worker until it is revoked there\n",
    ) {
        Ok(()) => EXIT_OK,
        Err(error) => failed(
            stderr,
            format!("the worker left; its output could not be written: {error}"),
        ),
    }
}

/// Delete the models directory and all in it. A symbolic link under that name is removed itself; what it points to
/// is never touched.
fn remove_models(path: &Path) -> std::io::Result<()> {
    match std::fs::symlink_metadata(path) {
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => Ok(()),
        Err(error) => Err(error),
        Ok(meta) if meta.file_type().is_dir() => std::fs::remove_dir_all(path),
        Ok(_) => std::fs::remove_file(path),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn parsed(args: &[&str]) -> Result<Command, String> {
        parse(args.iter().map(OsString::from), Some(PathBuf::from("/home/x/state")))
    }

    #[test]
    fn a_relative_state_directory_is_made_absolute_once() {
        let here = std::env::current_dir().unwrap_or_default();
        assert_eq!(
            parsed(&["status", "--state-dir", "rel/s"]),
            Ok(Command::Status {
                state_dir: here.join("rel/s")
            })
        );
        assert_eq!(
            parse(["run"].map(OsString::from), Some(PathBuf::from("home/state"))),
            Ok(Command::Run {
                state_dir: here.join("home/state")
            })
        );
    }

    #[test]
    fn the_state_directory_defaults_when_not_given() {
        assert_eq!(
            parsed(&["run"]),
            Ok(Command::Run {
                state_dir: PathBuf::from("/home/x/state")
            })
        );
        assert_eq!(
            parse(["run"].map(OsString::from), None),
            Err("--state-dir is required: HOME is not set".to_owned())
        );
    }

    #[test]
    fn options_take_their_value_inline_or_next_and_never_twice() {
        assert!(matches!(
            parsed(&["enroll", "--base-url=https://p", "--relay", "wss://r"]),
            Ok(Command::Enroll { .. })
        ));
        assert!(parsed(&["pause", "--off=1"]).is_err());
        assert!(parsed(&["run", "--state-dir", "a", "--state-dir", "b"]).is_err());
        assert!(parsed(&["leave", "extra"]).is_err());
    }

    #[test]
    fn the_second_signal_is_told_apart_from_the_first_and_the_watch_ends_when_run_does() {
        let (hit, done) = (Arc::new(AtomicBool::new(false)), Arc::new(AtomicBool::new(false)));
        let called = Arc::new(AtomicBool::new(false));
        let watch = {
            let (hit, done, called) = (Arc::clone(&hit), Arc::clone(&done), Arc::clone(&called));
            std::thread::spawn(move || watch_second_signal(&hit, &done, || called.store(true, Ordering::SeqCst)))
        };
        hit.store(true, Ordering::SeqCst);
        // The second signal is sent only once the watch has taken the first: two before it looks count as one.
        let until = std::time::Instant::now() + Duration::from_secs(10);
        while hit.load(Ordering::SeqCst) {
            assert!(
                std::time::Instant::now() < until,
                "the watch never took the first signal"
            );
            std::thread::sleep(Duration::from_millis(1));
        }
        std::thread::sleep(SIGNAL_POLL * 10);
        assert!(!called.load(Ordering::SeqCst), "the first signal is not the second");
        hit.store(true, Ordering::SeqCst);
        let _ = watch.join();
        assert!(called.load(Ordering::SeqCst));

        // A run that ends by itself ends the watch without calling.
        let (hit, done) = (Arc::new(AtomicBool::new(false)), Arc::new(AtomicBool::new(true)));
        let mut called = false;
        watch_second_signal(&hit, &done, || called = true);
        assert!(!called);
    }

    #[test]
    fn the_model_process_is_killed_at_once_on_the_second_signal() {
        let mut child = std::process::Command::new("/bin/sleep")
            .arg("30")
            .spawn()
            .unwrap_or_else(|_| unreachable!("/bin/sleep runs"));
        let began = std::time::Instant::now();
        assert!(kill_at_once(child.id()));
        assert!(began.elapsed() < Duration::from_secs(1));
        let status = child.wait().ok();
        assert!(status.is_some_and(|status| !status.success()), "{status:?}");
    }

    #[test]
    fn the_second_signal_never_kills_a_process_named_only_by_a_stale_llama_pid() {
        let mut sleep = std::process::Command::new("/bin/sleep")
            .arg("30")
            .spawn()
            .unwrap_or_else(|_| unreachable!("/bin/sleep runs"));
        let dir = std::env::temp_dir().join(format!("spacegoat-worker-stale-pid-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        assert!(std::fs::create_dir_all(&dir).is_ok());
        // An earlier run's `llama.pid`, now naming an unrelated live process; this run started no model process.
        let pid_file = dir.join(crate::statedir::MODEL_PID_FILE);
        assert!(crate::fsutil::write_own_file(&pid_file, format!("{}\n", sleep.id()).as_bytes()).is_ok());
        let engine = engine::Engine::new(
            &dir,
            crate::models::Settings::default(),
            Err("no list".to_owned()),
            engine::system_clock(),
        );
        assert_eq!(kill_model_process(&engine), None);
        std::thread::sleep(Duration::from_millis(200));
        assert!(matches!(sleep.try_wait(), Ok(None)), "the unrelated process was killed");
        let _ = sleep.kill();
        let _ = sleep.wait();
        let _ = std::fs::remove_dir_all(&dir);
    }
}
