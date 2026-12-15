// SPDX-License-Identifier: AGPL-3.0-or-later
//! The command line of the worker: the state directory, the owner's consent, the key, the lock and `leave`.
//!
//! Most cases call `cli::run_with` directly; the lock cases run the real binary, which holds the lock while a second
//! `run` is refused.
#![allow(clippy::unwrap_used, clippy::expect_used, clippy::panic, clippy::indexing_slicing)]

use std::ffi::OsString;
use std::io::{BufRead, BufReader, Cursor};
use std::os::unix::fs::{MetadataExt, PermissionsExt};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::Arc;
use std::sync::atomic::AtomicBool;
use std::time::{Duration, Instant};

use serde_json::Value;
use spacegoat_worker::cli::{self, Options};
use spacegoat_worker::consent;
use spacegoat_worker::enroll::Pairing;
use spacegoat_worker::inference;

const BINARY: &str = env!("CARGO_BIN_EXE_spacegoat-worker");
const BASE_URL: &str = "https://panel.example";
const RELAY: &str = "wss://relay.example";

/// A private directory (0700) under the system temporary directory, removed on drop.
struct TempDir(PathBuf);

impl TempDir {
    fn new() -> Self {
        let mut random = [0u8; 12];
        getrandom::fill(&mut random).unwrap();
        let name: String = random.iter().map(|b| format!("{b:02x}")).collect();
        let path = std::env::temp_dir().join(format!("spacegoat-worker-test-{name}"));
        std::fs::create_dir(&path).unwrap();
        std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o700)).unwrap();
        Self(path)
    }

    fn join(&self, name: &str) -> PathBuf {
        self.0.join(name)
    }

    /// The state directory used by the tests: inside the temporary one, so that `enroll` creates it.
    fn state(&self) -> PathBuf {
        self.join("state")
    }
}

impl Drop for TempDir {
    fn drop(&mut self) {
        let _ = std::fs::set_permissions(&self.0, std::fs::Permissions::from_mode(0o700));
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

struct Ran {
    code: u8,
    out: String,
    err: String,
}

fn cli_as(args: &[&str], stdin: &str, expected_owner: Option<u32>) -> Ran {
    cli_with(
        args,
        stdin,
        Options {
            expected_owner,
            ..Options::default()
        },
    )
}

/// The steps before pairing, without a network: pairing itself is `tests/enroll.rs`, against a fake panel.
fn cli_with(args: &[&str], stdin: &str, options: Options) -> Ran {
    let (mut out, mut err) = (Vec::new(), Vec::new());
    let options = Options {
        // A `run` that does start returns at once instead of idling until killed.
        stop: Arc::new(AtomicBool::new(true)),
        pairing: Pairing::Skip,
        ..options
    };
    let code = cli::run_with(
        args.iter().map(OsString::from),
        &mut Cursor::new(stdin.as_bytes().to_vec()),
        &mut out,
        &mut err,
        options,
    );
    Ran {
        code,
        out: String::from_utf8(out).unwrap(),
        err: String::from_utf8(err).unwrap(),
    }
}

fn cli(args: &[&str], stdin: &str) -> Ran {
    cli_as(args, stdin, None)
}

fn p(path: &Path) -> &str {
    path.to_str().unwrap()
}

fn enroll(state: &Path) -> Ran {
    cli(
        &[
            "enroll",
            "--state-dir",
            p(state),
            "--base-url",
            BASE_URL,
            "--relay",
            RELAY,
            "--accept-consent",
            consent::VERSION,
        ],
        "",
    )
}

fn enrolled(dir: &TempDir) -> PathBuf {
    let state = dir.state();
    let made = enroll(&state);
    assert_eq!(made.code, 0, "{}", made.err);
    state
}

fn status(state: &Path) -> Value {
    let ran = cli(&["status", "--state-dir", p(state)], "");
    assert_eq!(ran.code, 0, "{}", ran.err);
    serde_json::from_str(&ran.out).unwrap()
}

#[test]
fn enroll_without_consent_makes_no_key_and_exits_1() {
    for answer in ["n\n", "", "yes please\n", "\n"] {
        let dir = TempDir::new();
        let state = dir.state();
        let ran = cli(
            &[
                "enroll",
                "--state-dir",
                p(&state),
                "--base-url",
                BASE_URL,
                "--relay",
                RELAY,
            ],
            answer,
        );
        assert_eq!(ran.code, 1, "answer {answer:?}: {}", ran.err);
        // The text was shown, with its version, before the question.
        assert!(ran.out.contains(consent::VERSION), "{}", ran.out);
        assert!(ran.out.contains("plain text"), "{}", ran.out);
        assert!(ran.err.contains("no key was made"), "{}", ran.err);
        assert!(!state.join("worker.key").exists());
        assert!(!state.join("consent.json").exists());
    }
}

#[test]
fn enroll_with_another_consent_version_makes_no_key_and_exits_1() {
    let dir = TempDir::new();
    let state = dir.state();
    let ran = cli(
        &[
            "enroll",
            "--state-dir",
            p(&state),
            "--base-url",
            BASE_URL,
            "--relay",
            RELAY,
            "--accept-consent",
            "0-not-this-one",
        ],
        "y\n",
    );
    assert_eq!(ran.code, 1, "{}", ran.err);
    assert!(
        ran.err.contains(consent::VERSION),
        "names the current version: {}",
        ran.err
    );
    assert!(!state.join("worker.key").exists());
    assert!(!state.join("consent.json").exists());
}

#[test]
fn enroll_with_consent_makes_a_private_key_and_records_the_consent() {
    let dir = TempDir::new();
    let state = dir.state();
    let ran = enroll(&state);
    assert_eq!(ran.code, 0, "{}", ran.err);

    let meta = std::fs::metadata(&state).unwrap();
    assert_eq!(meta.permissions().mode() & 0o777, 0o700);
    let key = std::fs::symlink_metadata(state.join("worker.key")).unwrap();
    assert!(key.file_type().is_file());
    assert_eq!(key.permissions().mode() & 0o777, 0o600);

    let consent: Value = serde_json::from_slice(&std::fs::read(state.join("consent.json")).unwrap()).unwrap();
    assert_eq!(consent["version"], consent::VERSION);
    let at = consent["acceptedAt"].as_str().unwrap();
    assert_eq!(at.len(), 24, "{at}");
    assert!(at.ends_with('Z') && at.as_bytes()[10] == b'T', "{at}");
    assert_eq!(consent.as_object().unwrap().len(), 2);

    let config: Value = serde_json::from_slice(&std::fs::read(state.join("config.json")).unwrap()).unwrap();
    assert_eq!(config["baseUrl"], BASE_URL);
    assert_eq!(config["relay"], RELAY);

    // The public half and its fingerprint are printed; the private key never is.
    let key_text = std::fs::read_to_string(state.join("worker.key")).unwrap();
    let body = key_text.lines().nth(1).unwrap();
    assert!(!ran.out.contains(body) && !ran.err.contains(body));
    let public = ran.out.lines().find_map(|l| l.strip_prefix("public key:  ")).unwrap();
    assert!(public.starts_with("ed25519:") && public.len() == 51, "{public}");
    let fingerprint = ran.out.lines().find_map(|l| l.strip_prefix("fingerprint: ")).unwrap();
    assert_eq!(fingerprint.len(), 19, "{fingerprint}");
}

#[test]
fn enroll_accepts_an_interactive_yes() {
    let dir = TempDir::new();
    let state = dir.state();
    let ran = cli(
        &[
            "enroll",
            "--state-dir",
            p(&state),
            "--base-url",
            BASE_URL,
            "--relay",
            RELAY,
        ],
        "y\n",
    );
    assert_eq!(ran.code, 0, "{}", ran.err);
    assert!(state.join("worker.key").exists());
}

fn enroll_with(state: &Path, base_url: &str, stdin: &str) -> Ran {
    cli(
        &[
            "enroll",
            "--state-dir",
            p(state),
            "--base-url",
            base_url,
            "--relay",
            RELAY,
        ],
        stdin,
    )
}

#[test]
fn enroll_again_with_the_same_addresses_keeps_the_key_and_does_not_ask_again() {
    let dir = TempDir::new();
    let state = enrolled(&dir);
    let before = std::fs::read(state.join("worker.key")).unwrap();
    // No --accept-consent and nothing on stdin: the consent recorded for this version and these addresses is enough.
    let again = enroll_with(&state, BASE_URL, "");
    assert_eq!(again.code, 0, "{}", again.err);
    assert!(
        !again.out.contains("plain text"),
        "the text is not shown again: {}",
        again.out
    );
    assert_eq!(std::fs::read(state.join("worker.key")).unwrap(), before);
}

#[test]
fn enroll_with_other_addresses_shows_the_text_and_asks_again() {
    let dir = TempDir::new();
    let state = enrolled(&dir);
    let before = std::fs::read(state.join("worker.key")).unwrap();
    let other = "https://other.example:8443";

    // Not agreed: nothing changes.
    let refused = enroll_with(&state, other, "");
    assert_eq!(refused.code, 1, "{}", refused.err);
    assert!(
        refused.out.contains(other),
        "the text names the new panel: {}",
        refused.out
    );
    assert!(refused.err.contains("consent not given"), "{}", refused.err);
    assert_eq!(status(&state)["baseUrl"], BASE_URL);

    // Agreed: the new addresses are recorded with a new consent, and the key is kept.
    let agreed = enroll_with(&state, other, "y\n");
    assert_eq!(agreed.code, 0, "{}", agreed.err);
    assert!(agreed.out.contains(other), "{}", agreed.out);
    assert_eq!(status(&state)["baseUrl"], other);
    assert_eq!(std::fs::read(state.join("worker.key")).unwrap(), before);
    let consent: Value = serde_json::from_slice(&std::fs::read(state.join("consent.json")).unwrap()).unwrap();
    assert_eq!(consent["version"], consent::VERSION);

    // A changed relay is a change too.
    let relay = cli(
        &[
            "enroll",
            "--state-dir",
            p(&state),
            "--base-url",
            other,
            "--relay",
            "wss://relay2.example",
        ],
        "",
    );
    assert_eq!(relay.code, 1, "{}", relay.err);
    assert_eq!(status(&state)["relay"], RELAY);
}

#[test]
fn a_paired_worker_refuses_other_addresses_until_it_leaves() {
    let dir = TempDir::new();
    let state = enrolled(&dir);
    std::fs::write(state.join("worker.id"), "00000000-0000-4000-8000-000000000002\n").unwrap();
    let other = "https://other.example";
    let ran = cli(
        &[
            "enroll",
            "--state-dir",
            p(&state),
            "--base-url",
            other,
            "--relay",
            RELAY,
            "--accept-consent",
            consent::VERSION,
        ],
        "y\n",
    );
    assert_eq!(ran.code, 1, "{}", ran.err);
    assert!(ran.err.contains("leave"), "{}", ran.err);
    assert!(
        !ran.out.contains("plain text"),
        "refused before any question: {}",
        ran.out
    );
    assert_eq!(status(&state)["baseUrl"], BASE_URL);
    // The same addresses while paired are fine.
    assert_eq!(enroll_with(&state, BASE_URL, "").code, 0);
    // After leaving, other addresses are a new enrollment.
    assert_eq!(cli(&["leave", "--state-dir", p(&state), "--yes"], "").code, 0);
    assert_eq!(enroll_with(&state, other, "y\n").code, 0);
    assert_eq!(status(&state)["baseUrl"], other);
}

#[test]
fn a_key_left_under_a_temporary_name_is_removed_by_leave_and_by_enroll() {
    let planted = ".worker.key.0123456789abcdef0123456789abcdef";
    let dir = TempDir::new();
    let state = enrolled(&dir);
    std::fs::write(state.join(planted), b"-----BEGIN PRIVATE KEY-----\n").unwrap();
    let ran = cli(&["leave", "--state-dir", p(&state), "--yes"], "");
    assert_eq!(ran.code, 0, "{}", ran.err);
    assert!(
        std::fs::symlink_metadata(state.join(planted)).is_err(),
        "leave left a key copy"
    );

    std::fs::write(state.join(planted), b"-----BEGIN PRIVATE KEY-----\n").unwrap();
    let made = enroll(&state);
    assert_eq!(made.code, 0, "{}", made.err);
    assert!(
        std::fs::symlink_metadata(state.join(planted)).is_err(),
        "enroll left a key copy"
    );
}

#[test]
fn a_state_directory_of_another_user_is_refused_with_exit_2() {
    let dir = TempDir::new();
    let state = dir.state();
    std::fs::create_dir(&state).unwrap();
    std::fs::set_permissions(&state, std::fs::Permissions::from_mode(0o700)).unwrap();
    let theirs = std::fs::metadata(&state).unwrap().uid() + 1;
    let s = p(&state);
    let enroll = [
        "enroll",
        "--state-dir",
        s,
        "--base-url",
        BASE_URL,
        "--relay",
        RELAY,
        "--accept-consent",
        consent::VERSION,
    ];
    for args in [
        &enroll[..],
        &["run", "--state-dir", s],
        &["status", "--state-dir", s],
        &["pause", "--state-dir", s],
        &["drain", "--state-dir", s],
        &["leave", "--state-dir", s, "--yes"],
    ] {
        let ran = cli_as(args, "y\n", Some(theirs));
        assert_eq!(ran.code, 2, "{args:?}: {}", ran.err);
        assert!(ran.err.contains("belongs to another user"), "{args:?}: {}", ran.err);
    }
    assert!(!state.join("worker.key").exists());
}

#[test]
fn a_state_directory_others_can_enter_is_refused_with_exit_2_and_left_as_it_is() {
    let dir = TempDir::new();
    let state = dir.state();
    std::fs::create_dir(&state).unwrap();
    std::fs::set_permissions(&state, std::fs::Permissions::from_mode(0o755)).unwrap();
    let ran = enroll(&state);
    assert_eq!(ran.code, 2, "{}", ran.err);
    assert!(ran.err.contains("open to other users"), "{}", ran.err);
    assert_eq!(std::fs::metadata(&state).unwrap().permissions().mode() & 0o777, 0o755);
    assert!(!state.join("worker.key").exists());
    let ran = cli(&["status", "--state-dir", p(&state)], "");
    assert_eq!(ran.code, 2, "{}", ran.err);
}

#[test]
fn addresses_that_are_not_an_https_panel_and_a_wss_relay_are_refused_with_exit_2() {
    for (base, relay) in [
        ("http://panel.example", RELAY),
        ("https://panel.example/path", RELAY),
        ("https://user@panel.example", RELAY),
        (BASE_URL, "ws://relay.example"),
        (BASE_URL, "https://relay.example"),
        (BASE_URL, "wss://relay.example/v1/worker/connect"),
        // wss on port 443 only (spec/worker.md section 4.1).
        (BASE_URL, "wss://relay.example:8443"),
    ] {
        let dir = TempDir::new();
        let state = dir.state();
        let ran = cli(
            &[
                "enroll",
                "--state-dir",
                p(&state),
                "--base-url",
                base,
                "--relay",
                relay,
                "--accept-consent",
                consent::VERSION,
            ],
            "",
        );
        assert_eq!(ran.code, 2, "{base} {relay}: {}", ran.err);
        assert!(!state.exists(), "{base} {relay}: nothing is created");
    }
    // Plain http and ws only for this very machine, and only behind the switch tests set (the binary never does):
    // what the fake panel and relay of the tests use.
    for (base, relay) in [("http://127.0.0.1:8080", RELAY), (BASE_URL, "ws://[::1]:9000")] {
        let dir = TempDir::new();
        let state = dir.state();
        let args = [
            "enroll",
            "--state-dir",
            p(&state),
            "--base-url",
            base,
            "--relay",
            relay,
            "--accept-consent",
            consent::VERSION,
        ];
        let ran = cli(&args, "");
        assert_eq!(ran.code, 2, "{base} {relay}: {}", ran.err);
        assert!(!state.exists(), "{base} {relay}: nothing is created");
        let allowed = Options {
            allow_loopback_http: true,
            ..Options::default()
        };
        let ran = cli_with(&args, "", allowed);
        assert_eq!(ran.code, 0, "{base} {relay}: {}", ran.err);
    }
}

#[test]
fn run_refuses_a_worker_that_is_not_enrolled_with_exit_2() {
    let dir = TempDir::new();
    let state = dir.state();
    std::fs::create_dir(&state).unwrap();
    std::fs::set_permissions(&state, std::fs::Permissions::from_mode(0o700)).unwrap();
    let ran = cli(&["run", "--state-dir", p(&state)], "");
    assert_eq!(ran.code, 2, "{}", ran.err);
    assert!(ran.err.contains("enroll"), "{}", ran.err);
}

#[test]
fn run_refuses_a_consent_of_another_text_version_with_exit_2() {
    let dir = TempDir::new();
    let state = enrolled(&dir);
    std::fs::write(
        state.join("consent.json"),
        br#"{"version":"0-older","acceptedAt":"2026-01-01T00:00:00.000Z"}"#,
    )
    .unwrap();
    let ran = cli(&["run", "--state-dir", p(&state)], "");
    assert_eq!(ran.code, 2, "{}", ran.err);
    assert!(ran.err.contains("enroll"), "{}", ran.err);
}

/// The real binary running `run` on `state`, once it says it holds the lock. The worker is paired first (`run` needs
/// a worker id); its relay (`wss://relay.example`, a reserved name) is never reached, and it connects again and again
/// until stopped.
struct Running(Child);

impl Running {
    fn start(state: &Path) -> Self {
        if !state.join("worker.id").exists() {
            std::fs::write(state.join("worker.id"), "00000000-0000-4000-8000-0000000000c2\n").unwrap();
            std::fs::set_permissions(state.join("worker.id"), std::fs::Permissions::from_mode(0o600)).unwrap();
        }
        let mut child = Command::new(BINARY)
            .args(["run", "--state-dir", p(state)])
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::piped())
            .spawn()
            .unwrap();
        let mut lines = BufReader::new(child.stderr.take().unwrap()).lines();
        let deadline = Instant::now() + Duration::from_secs(20);
        loop {
            assert!(Instant::now() < deadline, "run did not start");
            let line = lines.next().expect("run ended before it started").unwrap();
            if line.starts_with("running") {
                break;
            }
        }
        Self(child)
    }

    /// SIGTERM, then its exit code.
    fn stop(mut self) -> i32 {
        let sent = Command::new("kill")
            .args(["-TERM", &self.0.id().to_string()])
            .status()
            .unwrap();
        assert!(sent.success());
        self.0.wait().unwrap().code().unwrap()
    }
}

impl Drop for Running {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

#[test]
fn a_second_run_is_refused_by_the_lock_with_exit_2_and_the_first_stops_on_sigterm() {
    let dir = TempDir::new();
    let state = enrolled(&dir);
    let first = Running::start(&state);
    let second = cli(&["run", "--state-dir", p(&state)], "");
    assert_eq!(second.code, 2, "{}", second.err);
    assert!(second.err.contains("already running"), "{}", second.err);
    // `status` reads the state while a worker runs, and says it runs.
    assert_eq!(status(&state)["running"], true);
    assert_eq!(first.stop(), 0);
    assert_eq!(status(&state)["running"], false);
}

#[test]
fn leave_while_a_worker_runs_is_refused_with_exit_2_and_deletes_nothing() {
    let dir = TempDir::new();
    let state = enrolled(&dir);
    let first = Running::start(&state);
    let ran = cli(&["leave", "--state-dir", p(&state), "--yes"], "");
    assert_eq!(ran.code, 2, "{}", ran.err);
    assert!(state.join("worker.key").exists());
    assert_eq!(first.stop(), 0);
}

#[test]
fn leave_deletes_the_key_the_id_the_models_and_the_consent() {
    let dir = TempDir::new();
    let state = enrolled(&dir);
    // What pairing and the model download write: the id the service gave, and downloaded models.
    std::fs::write(state.join("worker.id"), "00000000-0000-4000-8000-000000000002\n").unwrap();
    std::fs::create_dir_all(state.join("models/partial")).unwrap();
    std::fs::write(state.join("models/a.gguf"), b"model").unwrap();
    std::fs::write(state.join("models/partial/b.gguf.part"), b"half").unwrap();
    // What the model list writes: the floor, the list held and the last refusal (tests/models.rs writes real ones).
    for name in ["model-list.seq", "model-list.json", "model-list.refusal"] {
        std::fs::write(state.join(name), b"x").unwrap();
    }
    // What `enroll` writes: a pairing code kept while not paired.
    std::fs::write(state.join("pairing.code"), "ACDEFGHJ\n").unwrap();

    let ran = cli(&["leave", "--state-dir", p(&state), "--yes"], "");
    assert_eq!(ran.code, 0, "{}", ran.err);
    for gone in [
        "worker.key",
        "worker.id",
        "models",
        "consent.json",
        "model-list.seq",
        "model-list.json",
        "model-list.refusal",
        "pairing.code",
    ] {
        assert!(
            std::fs::symlink_metadata(state.join(gone)).is_err(),
            "{gone} is still there"
        );
    }
    let after = status(&state);
    assert_eq!(after["enrolled"], false);
    assert_eq!(after["consent"], Value::Null);
    // After leaving, enrolling again asks for consent again and makes a new key.
    let again = cli(
        &[
            "enroll",
            "--state-dir",
            p(&state),
            "--base-url",
            BASE_URL,
            "--relay",
            RELAY,
        ],
        "",
    );
    assert_eq!(again.code, 1, "{}", again.err);
}

#[test]
fn leave_asks_before_it_deletes_the_key() {
    let dir = TempDir::new();
    let state = enrolled(&dir);
    let ran = cli(&["leave", "--state-dir", p(&state)], "n\n");
    assert_eq!(ran.code, 1, "{}", ran.err);
    assert!(state.join("worker.key").exists());
    let ran = cli(&["leave", "--state-dir", p(&state)], "y\n");
    assert_eq!(ran.code, 0, "{}", ran.err);
    assert!(!state.join("worker.key").exists());
}

#[test]
fn leave_removes_a_models_link_and_never_what_it_points_to() {
    let dir = TempDir::new();
    let state = enrolled(&dir);
    let elsewhere = dir.join("elsewhere");
    std::fs::create_dir(&elsewhere).unwrap();
    std::fs::write(elsewhere.join("keep.txt"), b"not the worker's").unwrap();
    std::os::unix::fs::symlink(&elsewhere, state.join("models")).unwrap();
    let ran = cli(&["leave", "--state-dir", p(&state), "--yes"], "");
    assert_eq!(ran.code, 0, "{}", ran.err);
    assert!(std::fs::symlink_metadata(state.join("models")).is_err());
    assert!(elsewhere.join("keep.txt").exists());
}

#[test]
fn a_link_under_the_name_of_the_key_is_refused_by_name() {
    let dir = TempDir::new();
    let state = dir.state();
    std::fs::create_dir(&state).unwrap();
    std::fs::set_permissions(&state, std::fs::Permissions::from_mode(0o700)).unwrap();
    let target = dir.join("target");
    std::fs::write(&target, b"x").unwrap();
    std::os::unix::fs::symlink(&target, state.join("worker.key")).unwrap();
    let ran = enroll(&state);
    assert_eq!(ran.code, 2, "{}", ran.err);
    assert!(ran.err.contains("worker.key"), "{}", ran.err);
    assert_eq!(std::fs::read(&target).unwrap(), b"x");
}

#[test]
fn pause_and_drain_leave_a_marker_for_the_running_worker() {
    let dir = TempDir::new();
    let state = enrolled(&dir);
    assert_eq!(status(&state)["control"], Value::Null);

    assert_eq!(cli(&["pause", "--state-dir", p(&state)], "").code, 0);
    let marker: Value = serde_json::from_slice(&std::fs::read(state.join("control.json")).unwrap()).unwrap();
    assert_eq!(marker["version"], 1);
    assert_eq!(marker["mode"], "pause");
    assert_eq!(status(&state)["control"], "pause");

    assert_eq!(cli(&["drain", "--state-dir", p(&state)], "").code, 0);
    assert_eq!(status(&state)["control"], "drain");

    // Withdrawing a pause does not withdraw a drain.
    assert_eq!(cli(&["pause", "--state-dir", p(&state), "--off"], "").code, 1);
    assert_eq!(status(&state)["control"], "drain");
    assert_eq!(cli(&["drain", "--state-dir", p(&state), "--off"], "").code, 0);
    assert!(!state.join("control.json").exists());
    assert_eq!(status(&state)["control"], Value::Null);

    // While a worker runs, the marker is written all the same: the running worker is the one that reads it.
    let first = Running::start(&state);
    assert_eq!(cli(&["pause", "--state-dir", p(&state)], "").code, 0);
    assert_eq!(status(&state)["control"], "pause");
    assert_eq!(first.stop(), 0);
}

#[test]
fn status_prints_the_state_in_a_fixed_order() {
    let dir = TempDir::new();
    let state = enrolled(&dir);
    let ran = cli(&["status", "--state-dir", p(&state)], "");
    assert_eq!(ran.code, 0, "{}", ran.err);
    let keys: Vec<&str> = ran
        .out
        .trim_start_matches('{')
        .split(",\"")
        .map(|part| part.trim_start_matches('"').split('"').next().unwrap())
        .collect();
    assert_eq!(
        keys,
        [
            "enrolled",
            "workerId",
            "keyId",
            "publicKey",
            "fingerprint",
            "consent",
            "baseUrl",
            "relay",
            "control",
            "running",
            "listKey",
            "listSeq",
            "listExpires",
            "model",
            "modelReason",
            "listRefused",
            "modelProcess",
            "modelProcessLeft"
        ]
    );
    let value: Value = serde_json::from_str(&ran.out).unwrap();
    assert_eq!(value["enrolled"], true);
    assert_eq!(value["workerId"], Value::Null);
    assert_eq!(value["keyId"], "worker-key-1");
    assert_eq!(value["consent"], consent::VERSION);
    assert_eq!(value["running"], false);
    // The binary trusts no published test key: no list key, and it says why no model.
    assert_eq!(value["listKey"], Value::Null);
    assert_eq!(value["model"], Value::Null);
    assert!(value["modelReason"].as_str().unwrap().contains("trustedListKey"));
    // No model process is started without a llama-server pinned for this platform and installed in `bin/`; it
    // says which.
    let platform = inference::current_platform();
    let expected = match inference::Pin::embedded().unwrap().digest_for(&platform) {
        None => format!("no llama-server release is pinned for {platform} in this build"),
        Some(_) => "is not there; the pinned llama-server release must be installed there".to_owned(),
    };
    let said = value["modelProcess"].as_str().unwrap();
    assert!(said.contains(&expected), "{said}");
    assert_eq!(value["modelProcessLeft"], Value::Null);
}

#[test]
fn a_fresh_state_directory_has_a_status_of_nothing() {
    let dir = TempDir::new();
    let state = dir.state();
    std::fs::create_dir(&state).unwrap();
    std::fs::set_permissions(&state, std::fs::Permissions::from_mode(0o700)).unwrap();
    let value = status(&state);
    assert_eq!(value["enrolled"], false);
    assert_eq!(value["publicKey"], Value::Null);
    assert_eq!(value["baseUrl"], Value::Null);
    // `status` created nothing.
    assert_eq!(std::fs::read_dir(&state).unwrap().count(), 0);
}

#[test]
fn usage_errors_exit_2() {
    for args in [
        &[][..],
        &["fly"],
        &["enroll", "--base-url", BASE_URL],
        &["status", "--state-dir"],
        &["run", "--unknown"],
    ] {
        let ran = cli(args, "");
        assert_eq!(ran.code, 2, "{args:?}");
        assert!(ran.err.contains("usage:"), "{args:?}: {}", ran.err);
    }
    let help = cli(&["--help"], "");
    assert_eq!(help.code, 0);
    for command in ["enroll", "run", "status", "pause", "drain", "leave"] {
        assert!(help.out.contains(command), "{command}");
    }
}

#[test]
fn the_binary_prints_its_version() {
    let out = Command::new(BINARY).arg("--version").output().unwrap();
    assert!(out.status.success());
    assert!(String::from_utf8(out.stdout).unwrap().starts_with("spacegoat-worker "));
}

#[test]
fn pause_and_drain_ask_nothing_where_no_worker_is_enrolled() {
    let dir = TempDir::new();
    let state = dir.state();
    std::fs::create_dir(&state).unwrap();
    std::fs::set_permissions(&state, std::fs::Permissions::from_mode(0o700)).unwrap();
    for command in ["pause", "drain"] {
        let ran = cli(&[command, "--state-dir", p(&state)], "");
        assert_eq!(ran.code, 1, "{}", ran.err);
        assert!(ran.err.contains("no worker is enrolled"), "{}", ran.err);
        assert!(!state.join("control.json").exists());
        // Withdrawing is always allowed: there is nothing to withdraw.
        assert_eq!(cli(&[command, "--state-dir", p(&state), "--off"], "").code, 0);
    }
}
