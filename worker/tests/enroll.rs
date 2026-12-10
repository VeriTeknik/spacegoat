// SPDX-License-Identifier: AGPL-3.0-or-later
//! Pairing (`spec/worker.md` section 3) against a fake panel: a plain HTTP server on 127.0.0.1 that answers from a
//! script, records every request and is reached only because these tests set `Options.allow_loopback_http`.
//!
//! Every request the fake panel receives is checked as the service would check it: the four headers, the exact body
//! and the signature over the rebuilt message, with the public key the body names.
#![allow(clippy::unwrap_used, clippy::expect_used, clippy::panic, clippy::indexing_slicing)]

use std::collections::VecDeque;
use std::ffi::OsString;
use std::io::{BufRead, BufReader, Cursor, Read, Write};
use std::net::{TcpListener, TcpStream};
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use base64::Engine;
use base64::engine::general_purpose::URL_SAFE_NO_PAD;
use ed25519_dalek::SigningKey;
use ed25519_dalek::{Signature, Verifier, VerifyingKey};
use serde_json::Value;
use sha2::{Digest, Sha256};
use spacegoat_worker::cli::{self, Options};
use spacegoat_worker::consent;
use spacegoat_worker::enroll::{self, Outcome, Pairing, Panel, Timing};

const RELAY: &str = "wss://relay.example";
const WORKER_ID: &str = "00000000-0000-4000-8000-000000000002";
const ALPHABET: &str = "ACDEFGHJKLMNPQRTUVWXY34679";

/// A private directory (0700) under the system temporary directory, removed on drop.
struct TempDir(PathBuf);

impl TempDir {
    fn new() -> Self {
        let mut random = [0u8; 12];
        getrandom::fill(&mut random).unwrap();
        let name: String = random.iter().map(|b| format!("{b:02x}")).collect();
        let path = std::env::temp_dir().join(format!("spacegoat-worker-enroll-{name}"));
        std::fs::create_dir(&path).unwrap();
        std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o700)).unwrap();
        Self(path)
    }

    fn state(&self) -> PathBuf {
        self.0.join("state")
    }
}

impl Drop for TempDir {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

/// One request as the fake panel received it.
#[derive(Debug, Clone)]
struct Seen {
    request_line: String,
    /// Header names in lowercase, values as sent.
    headers: Vec<(String, String)>,
    body: Vec<u8>,
}

impl Seen {
    fn header(&self, name: &str) -> Option<&str> {
        self.headers.iter().find(|(n, _)| n == name).map(|(_, v)| v.as_str())
    }

    fn code(&self) -> String {
        let body: Value = serde_json::from_slice(&self.body).unwrap();
        body["code"].as_str().unwrap().to_owned()
    }
}

struct Reply {
    status: u16,
    body: String,
}

fn reply(status: u16, body: &str) -> Reply {
    Reply {
        status,
        body: body.to_owned(),
    }
}

fn pending() -> Reply {
    reply(202, r#"{"status":"pending","expiresAt":"2026-12-09T10:15:00.000Z"}"#)
}

fn enrolled_as(id: &str) -> Reply {
    reply(200, &format!(r#"{{"status":"enrolled","workerId":"{id}"}}"#))
}

/// The fake panel: answers the script in order, then `pending` for ever.
/// The stop flag a fake panel sets, and after how many requests in all.
type StopAt = Arc<Mutex<Option<(usize, Arc<AtomicBool>)>>>;

struct FakePanel {
    url: String,
    seen: Arc<Mutex<Vec<Seen>>>,
    /// Set once the panel has been asked this many times in all, before it answers that request.
    stop_at: StopAt,
}

impl FakePanel {
    fn start(script: Vec<Reply>) -> Self {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let url = format!("http://127.0.0.1:{}", listener.local_addr().unwrap().port());
        let seen = Arc::new(Mutex::new(Vec::new()));
        let script = Arc::new(Mutex::new(VecDeque::from(script)));
        let recorded = Arc::clone(&seen);
        let stop_at: StopAt = Arc::new(Mutex::new(None));
        let stopping = Arc::clone(&stop_at);
        std::thread::spawn(move || {
            for stream in listener.incoming() {
                let Ok(stream) = stream else { return };
                let next = script.lock().unwrap().pop_front().unwrap_or_else(pending);
                serve(stream, &recorded, &stopping, &next);
            }
        });
        Self { url, seen, stop_at }
    }

    fn seen(&self) -> Vec<Seen> {
        self.seen.lock().unwrap().clone()
    }
}

fn serve(stream: TcpStream, recorded: &Mutex<Vec<Seen>>, stop_at: &StopAt, answer: &Reply) {
    stream.set_read_timeout(Some(Duration::from_secs(5))).unwrap();
    let mut reader = BufReader::new(stream.try_clone().unwrap());
    let mut request_line = String::new();
    if reader.read_line(&mut request_line).unwrap_or(0) == 0 {
        return;
    }
    let mut headers = Vec::new();
    loop {
        let mut line = String::new();
        reader.read_line(&mut line).unwrap();
        let line = line.trim_end_matches(['\r', '\n']);
        if line.is_empty() {
            break;
        }
        let (name, value) = line.split_once(':').unwrap();
        headers.push((name.to_ascii_lowercase(), value.trim().to_owned()));
    }
    let length: usize = headers
        .iter()
        .find(|(n, _)| n == "content-length")
        .map_or(0, |(_, v)| v.parse().unwrap());
    let mut body = vec![0u8; length];
    reader.read_exact(&mut body).unwrap();
    let asked = {
        let mut recorded = recorded.lock().unwrap();
        recorded.push(Seen {
            request_line: request_line.trim_end().to_owned(),
            headers,
            body,
        });
        recorded.len()
    };
    if let Some((at, stop)) = stop_at.lock().unwrap().as_ref()
        && asked >= *at
    {
        stop.store(true, Ordering::Relaxed);
    }
    let mut stream = stream;
    let _ = write!(
        stream,
        "HTTP/1.1 {} X\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
        answer.status,
        answer.body.len(),
        answer.body
    );
    let _ = stream.flush();
}

/// What the service checks of an enrollment request, all of it.
fn assert_signed_enrollment(seen: &Seen) {
    assert_eq!(seen.request_line, "POST /api/ops/workers/enroll HTTP/1.1");
    assert_eq!(seen.header("content-type"), Some("application/json"));
    assert_eq!(seen.header("x-vt-principal"), Some("worker-enroll"));
    assert_eq!(seen.header("x-vt-key-id"), Some("worker-key-1"));
    assert_eq!(seen.header("origin"), None, "no Origin header (protocol.md section 5)");
    let timestamp = seen.header("x-vt-timestamp").unwrap();
    assert!(
        timestamp.len() == 10 && timestamp.bytes().all(|b| b.is_ascii_digit()),
        "{timestamp}"
    );
    // The body: exactly the two fields, canonical, and short.
    let body: Value = serde_json::from_slice(&seen.body).unwrap();
    let code = body["code"].as_str().unwrap();
    let public_key = body["publicKey"].as_str().unwrap();
    assert_eq!(
        String::from_utf8(seen.body.clone()).unwrap(),
        format!(r#"{{"code":"{code}","publicKey":"{public_key}"}}"#)
    );
    assert!(seen.body.len() <= 1024);
    assert!(code.len() == 8 && code.chars().all(|c| ALPHABET.contains(c)), "{code}");
    // The signature verifies with the key in the body, over the message rebuilt from what was received.
    let message = format!(
        "vt-machine/v1\nworker-enroll\nPOST /api/ops/workers/enroll\n{timestamp}\n{}",
        hex(&Sha256::digest(&seen.body))
    );
    let key_bytes: [u8; 32] = URL_SAFE_NO_PAD
        .decode(public_key.strip_prefix("ed25519:").unwrap())
        .unwrap()
        .try_into()
        .unwrap();
    let signature: [u8; 64] = URL_SAFE_NO_PAD
        .decode(seen.header("x-vt-signature").unwrap())
        .unwrap()
        .try_into()
        .unwrap();
    VerifyingKey::from_bytes(&key_bytes)
        .unwrap()
        .verify(message.as_bytes(), &Signature::from_bytes(&signature))
        .expect("the signature verifies");
}

fn hex(data: &[u8]) -> String {
    data.iter().map(|b| format!("{b:02x}")).collect()
}

/// Short waits, so that a test takes a moment and not minutes; `request_timeout` is the contract's own.
fn fast() -> Timing {
    Timing {
        poll: Duration::from_millis(20),
        busy_first: Duration::from_millis(20),
        busy_max: Duration::from_millis(80),
        refused: Duration::from_millis(50),
        request_timeout: Duration::from_secs(10),
    }
}

struct Ran {
    code: u8,
    out: String,
    err: String,
}

fn options(timing: Timing, stop: Arc<AtomicBool>) -> Options {
    Options {
        stop,
        allow_loopback_http: true,
        pairing: Pairing::With(timing),
        ..Options::default()
    }
}

fn enroll_with(state: &Path, base_url: &str, options: Options) -> Ran {
    let (mut out, mut err) = (Vec::new(), Vec::new());
    let args = [
        "enroll",
        "--state-dir",
        state.to_str().unwrap(),
        "--base-url",
        base_url,
        "--relay",
        RELAY,
        "--accept-consent",
        consent::VERSION,
    ];
    let code = cli::run_with(
        args.iter().map(OsString::from),
        &mut Cursor::new(Vec::new()),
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

fn enroll(state: &Path, panel: &FakePanel, timing: Timing) -> Ran {
    enroll_with(state, &panel.url, options(timing, Arc::new(AtomicBool::new(false))))
}

fn status(state: &Path) -> Value {
    let (mut out, mut err) = (Vec::new(), Vec::new());
    let args = ["status", "--state-dir", state.to_str().unwrap()];
    let code = cli::run_with(
        args.iter().map(OsString::from),
        &mut Cursor::new(Vec::new()),
        &mut out,
        &mut err,
        Options::default(),
    );
    assert_eq!(code, 0, "{}", String::from_utf8_lossy(&err));
    serde_json::from_slice(&out).unwrap()
}

/// The pairing codes printed, in order.
fn printed_codes(out: &str) -> Vec<String> {
    out.lines()
        .filter_map(|line| line.strip_prefix("pairing code: "))
        .map(str::to_owned)
        .collect()
}

#[test]
fn pairing_repeats_the_signed_request_and_records_the_worker_id_once_enrolled() {
    let dir = TempDir::new();
    let state = dir.state();
    let panel = FakePanel::start(vec![pending(), pending(), enrolled_as(WORKER_ID)]);
    let ran = enroll(&state, &panel, fast());
    assert_eq!(ran.code, 0, "{}\n{}", ran.out, ran.err);

    let seen = panel.seen();
    assert_eq!(seen.len(), 3);
    for request in &seen {
        assert_signed_enrollment(request);
    }
    // The same body each time (the same code, the same key), each with its own signature over its own timestamp.
    assert!(seen.iter().all(|s| s.body == seen[0].body));

    // The code and the fingerprint are shown together, and are the ones the request carries.
    let codes = printed_codes(&ran.out);
    assert_eq!(codes, vec![seen[0].code()]);
    let status = status(&state);
    let fingerprint = status["fingerprint"].as_str().unwrap();
    assert!(ran.out.contains(&format!("fingerprint: {fingerprint}")), "{}", ran.out);
    let body: Value = serde_json::from_slice(&seen[0].body).unwrap();
    assert_eq!(body["publicKey"], status["publicKey"]);

    // The id is recorded, privately, and the status says so.
    assert_eq!(status["workerId"], WORKER_ID);
    let id_file = state.join("worker.id");
    assert_eq!(std::fs::read_to_string(&id_file).unwrap(), format!("{WORKER_ID}\n"));
    assert_eq!(std::fs::metadata(&id_file).unwrap().permissions().mode() & 0o777, 0o600);
    assert!(
        ran.out.contains(&format!("paired: worker id {WORKER_ID}")),
        "{}",
        ran.out
    );

    // Nothing secret is printed.
    let key_file = std::fs::read_to_string(state.join("worker.key")).unwrap();
    let pem_body: String = key_file.lines().filter(|l| !l.starts_with("-----")).collect();
    assert!(!ran.out.contains(&pem_body) && !ran.err.contains(&pem_body));
    assert!(!ran.out.contains("PRIVATE KEY") && !ran.err.contains("PRIVATE KEY"));
}

#[test]
fn a_paired_worker_does_not_ask_the_panel_again() {
    let dir = TempDir::new();
    let state = dir.state();
    let panel = FakePanel::start(vec![enrolled_as(WORKER_ID)]);
    assert_eq!(enroll(&state, &panel, fast()).code, 0);
    let again = enroll(&state, &panel, fast());
    assert_eq!(again.code, 0, "{}", again.err);
    assert_eq!(panel.seen().len(), 1, "no second request");
    assert!(again.out.contains("paired already"), "{}", again.out);
    assert!(printed_codes(&again.out).is_empty());
}

/// Distinct waits that are never slept: `pair_recorded` records what was asked for.
fn recorded_timing() -> Timing {
    Timing {
        poll: Duration::from_secs(1),
        busy_first: Duration::from_secs(10),
        busy_max: Duration::from_secs(40),
        refused: Duration::from_secs(100),
        request_timeout: Duration::from_secs(10),
    }
}

/// Pair with `panel` through the library, recording each wait asked for instead of sleeping it: the order of the
/// requests and the waits between them, without a clock.
fn pair_recorded(panel: &FakePanel) -> (Outcome, Vec<Duration>, String) {
    let mut seed = [0u8; 32];
    getrandom::fill(&mut seed).unwrap();
    let key = SigningKey::from_bytes(&seed);
    let timing = recorded_timing();
    let client = Panel::new(&panel.url, true, &timing).unwrap();
    let stop = AtomicBool::new(false);
    let mut out = Vec::new();
    let mut waits = Vec::new();
    let outcome = enroll::pair_with(&client, &key, &timing, &stop, &mut out, &mut |delay| {
        waits.push(delay);
        true
    });
    (outcome, waits, String::from_utf8(out).unwrap())
}

/// A busy wait: `base` plus at most a quarter of it.
fn is_busy(wait: Duration, base: u64) -> bool {
    wait >= Duration::from_secs(base) && wait <= Duration::from_millis(base * 1250)
}

#[test]
fn new_code_required_makes_a_new_code_tried_at_once_and_a_second_one_waits() {
    let new_code = || reply(409, r#"{"error":"new_code_required"}"#);
    let panel = FakePanel::start(vec![new_code(), new_code(), new_code(), enrolled_as(WORKER_ID)]);
    let (outcome, waits, out) = pair_recorded(&panel);
    assert_eq!(outcome, Outcome::Enrolled(WORKER_ID.to_owned()), "{out}");

    let seen = panel.seen();
    assert_eq!(seen.len(), 4);
    for request in &seen {
        assert_signed_enrollment(request);
    }
    let codes: Vec<String> = seen.iter().map(Seen::code).collect();
    for pair in codes.windows(2) {
        assert_ne!(pair[0], pair[1]);
    }
    // Every code sent was shown before it was sent.
    assert_eq!(printed_codes(&out), codes);
    // The first new code at once; further ones in a row wait as for a busy service, doubling.
    assert_eq!(waits.len(), 3, "{waits:?}");
    assert_eq!(waits[0], Duration::ZERO);
    assert!(is_busy(waits[1], 10), "{waits:?}");
    assert!(is_busy(waits[2], 20), "{waits:?}");
}

#[test]
fn a_401_is_tried_once_more_then_the_worker_says_its_identity_is_refused_and_asks_again() {
    // The body of a 401 is not read, so its length does not matter.
    let long = "x".repeat(4096);
    let panel = FakePanel::start(vec![
        reply(401, ""),
        reply(401, &long),
        reply(401, ""),
        enrolled_as(WORKER_ID),
    ]);
    let (outcome, waits, out) = pair_recorded(&panel);
    assert_eq!(outcome, Outcome::Enrolled(WORKER_ID.to_owned()), "{out}");
    let seen = panel.seen();
    assert_eq!(seen.len(), 4);
    for request in &seen {
        assert_signed_enrollment(request);
    }
    // The same code throughout: a 401 is not a reason for a new one.
    assert!(seen.iter().all(|s| s.code() == seen[0].code()));
    // Once more at once, then every `refused` interval.
    let refused = recorded_timing().refused;
    assert_eq!(waits, vec![Duration::ZERO, refused, refused]);
    // It says it is refused, once for the run of refusals, and says no more than that about why.
    assert_eq!(out.matches("identity refused").count(), 1, "{out}");
}

#[test]
fn a_panel_alternating_401_and_new_code_is_never_asked_twice_in_a_row_without_a_wait() {
    let new_code = || reply(409, r#"{"error":"new_code_required"}"#);
    let panel = FakePanel::start(vec![
        reply(401, ""),
        new_code(),
        reply(401, ""),
        new_code(),
        reply(401, ""),
        enrolled_as(WORKER_ID),
    ]);
    let (outcome, waits, out) = pair_recorded(&panel);
    assert_eq!(outcome, Outcome::Enrolled(WORKER_ID.to_owned()), "{out}");
    assert_eq!(panel.seen().len(), 6);
    // One request at once, then waits that grow as for a busy service.
    assert_eq!(waits.len(), 5, "{waits:?}");
    assert_eq!(waits[0], Duration::ZERO);
    assert!(is_busy(waits[1], 10), "{waits:?}");
    assert!(is_busy(waits[2], 20), "{waits:?}");
    assert!(is_busy(waits[3], 40), "{waits:?}");
    assert!(is_busy(waits[4], 40), "{waits:?}");
}

#[test]
fn not_admitted_is_asked_again_after_the_poll_and_said_once_with_the_steps_in_order() {
    let not_admitted = || reply(403, r#"{"error":"not_admitted"}"#);
    let panel = FakePanel::start(vec![
        not_admitted(),
        not_admitted(),
        not_admitted(),
        pending(),
        enrolled_as(WORKER_ID),
    ]);
    let (outcome, waits, out) = pair_recorded(&panel);
    assert_eq!(outcome, Outcome::Enrolled(WORKER_ID.to_owned()), "{out}");
    let seen = panel.seen();
    assert_eq!(seen.len(), 5);
    // The same code throughout: the panel holds none for an unregistered key, and a new one would only confuse.
    assert!(seen.iter().all(|s| s.code() == seen[0].code()));
    assert_eq!(printed_codes(&out).len(), 1, "{out}");
    // Every 10 seconds (the poll), no growing wait.
    let poll = recorded_timing().poll;
    assert_eq!(waits, vec![poll, poll, poll, poll]);
    // Said once, the fingerprint first and the code second.
    assert_eq!(out.matches("not registered").count(), 1, "{out}");
    let register = out.find("register this worker's fingerprint").unwrap();
    let type_code = out.rfind("type the pairing code").unwrap();
    assert!(register < type_code, "{out}");
}

#[test]
fn pending_is_asked_again_after_the_poll_and_busy_answers_back_off_doubling() {
    let panel = FakePanel::start(vec![
        pending(),
        reply(503, ""),
        reply(503, ""),
        reply(503, ""),
        reply(503, ""),
        pending(),
        reply(503, ""),
        enrolled_as(WORKER_ID),
    ]);
    let (outcome, waits, out) = pair_recorded(&panel);
    assert_eq!(outcome, Outcome::Enrolled(WORKER_ID.to_owned()), "{out}");
    assert_eq!(waits.len(), 7, "{waits:?}");
    assert_eq!(waits[0], Duration::from_secs(1));
    assert!(is_busy(waits[1], 10), "{waits:?}");
    assert!(is_busy(waits[2], 20), "{waits:?}");
    assert!(is_busy(waits[3], 40), "{waits:?}");
    assert!(is_busy(waits[4], 40), "{waits:?}");
    assert_eq!(waits[5], Duration::from_secs(1));
    // A pending answer starts the back-off over.
    assert!(is_busy(waits[6], 10), "{waits:?}");
}

#[test]
fn unexpected_answers_are_waited_out_and_never_taken_for_a_pairing() {
    let dir = TempDir::new();
    let state = dir.state();
    let big = format!(
        r#"{{"status":"enrolled","workerId":"{WORKER_ID}","pad":"{}"}}"#,
        "x".repeat(600)
    );
    let panel = FakePanel::start(vec![
        reply(503, ""),
        reply(429, ""),
        reply(404, ""),
        reply(
            500,
            r#"{"status":"enrolled","workerId":"00000000-0000-4000-8000-000000000009"}"#,
        ),
        // Over 512 bytes: not read as an answer.
        reply(200, &big),
        // Not a lowercase UUID.
        enrolled_as("00000000-0000-4000-8000-00000000000A"),
        reply(200, r#"{"status":"pending"}"#),
        reply(
            202,
            r#"{"status":"enrolled","workerId":"00000000-0000-4000-8000-000000000009"}"#,
        ),
        reply(409, r#"{"error":"something_else"}"#),
        reply(200, "not json"),
        enrolled_as(WORKER_ID),
    ]);
    let ran = enroll(&state, &panel, fast());
    assert_eq!(ran.code, 0, "{}\n{}", ran.out, ran.err);
    let seen = panel.seen();
    assert_eq!(seen.len(), 11);
    // None of these was a reason for a new code.
    assert!(seen.iter().all(|s| s.code() == seen[0].code()));
    assert_eq!(status(&state)["workerId"], WORKER_ID);
}

#[test]
fn an_unreachable_panel_is_asked_again_until_it_answers() {
    let dir = TempDir::new();
    let state = dir.state();
    // A port nothing listens on: bound, then let go.
    let port = TcpListener::bind("127.0.0.1:0").unwrap().local_addr().unwrap().port();
    let stop = Arc::new(AtomicBool::new(false));
    let stopper = Arc::clone(&stop);
    std::thread::spawn(move || {
        std::thread::sleep(Duration::from_millis(300));
        stopper.store(true, Ordering::Relaxed);
    });
    let ran = enroll_with(&state, &format!("http://127.0.0.1:{port}"), options(fast(), stop));
    assert_eq!(ran.code, 1, "{}\n{}", ran.out, ran.err);
    assert!(ran.out.contains("could not reach the panel"), "{}", ran.out);
    assert!(!state.join("worker.id").exists());
}

#[test]
fn a_stop_while_waiting_ends_enroll_with_exit_1_and_no_worker_id() {
    let dir = TempDir::new();
    let state = dir.state();
    let panel = FakePanel::start(vec![]);
    let stop = Arc::new(AtomicBool::new(false));
    let stopper = Arc::clone(&stop);
    std::thread::spawn(move || {
        std::thread::sleep(Duration::from_millis(200));
        stopper.store(true, Ordering::Relaxed);
    });
    let started = Instant::now();
    // A poll interval far longer than the test: the stop must cut the wait short.
    let timing = Timing {
        poll: Duration::from_secs(60),
        ..fast()
    };
    let ran = enroll_with(&state, &panel.url, options(timing, stop));
    assert_eq!(ran.code, 1, "{}\n{}", ran.out, ran.err);
    assert!(started.elapsed() < Duration::from_secs(5));
    assert!(ran.err.contains("not paired"), "{}", ran.err);
    assert!(!state.join("worker.id").exists());
    // The key and the consent stay: `enroll` again pairs the same key.
    assert!(state.join("worker.key").exists());
    assert_eq!(status(&state)["workerId"], Value::Null);
}

#[test]
fn plain_http_is_refused_without_the_test_switch() {
    let dir = TempDir::new();
    let state = dir.state();
    let panel = FakePanel::start(vec![enrolled_as(WORKER_ID)]);
    let ran = enroll_with(
        &state,
        &panel.url,
        Options {
            pairing: Pairing::With(fast()),
            ..Options::default()
        },
    );
    assert_eq!(ran.code, 2, "{}", ran.err);
    assert!(ran.err.contains("must be https"), "{}", ran.err);
    assert!(panel.seen().is_empty());
    assert!(!state.exists(), "nothing is created");
}

/// `enroll` against `panel`, stopped once the panel has been asked `asked` times in all: the panel sets the stop
/// before it answers that request, so enrollment never asks once more on a busy machine.
fn enroll_until_asked(state: &Path, panel: &FakePanel, asked: usize) -> Ran {
    let stop = Arc::new(AtomicBool::new(false));
    *panel.stop_at.lock().unwrap() = Some((asked, Arc::clone(&stop)));
    enroll_with(state, &panel.url, options(fast(), stop))
}

#[test]
fn the_pairing_code_is_kept_until_paired_so_enroll_again_shows_the_same_one() {
    let dir = TempDir::new();
    let state = dir.state();
    let code_file = state.join("pairing.code");
    // One panel for every run, so the addresses stay the same: its answers are taken in order across the runs.
    let new_code = || reply(409, r#"{"error":"new_code_required"}"#);
    let panel = FakePanel::start(vec![
        pending(),
        pending(),
        pending(),
        new_code(),
        pending(),
        pending(),
        enrolled_as(WORKER_ID),
    ]);

    let ran = enroll_until_asked(&state, &panel, 2);
    assert_eq!(ran.code, 1, "{}\n{}", ran.out, ran.err);
    let shown = printed_codes(&ran.out);
    assert_eq!(shown.len(), 1, "{}", ran.out);
    assert_eq!(std::fs::read_to_string(&code_file).unwrap(), format!("{}\n", shown[0]));
    assert_eq!(
        std::fs::metadata(&code_file).unwrap().permissions().mode() & 0o777,
        0o600
    );
    assert!(panel.seen().iter().all(|seen| seen.code() == shown[0]));

    // Run again: the same code is shown and sent; a code the panel asks to replace is replaced in the file too.
    let ran = enroll_until_asked(&state, &panel, 5);
    assert_eq!(ran.code, 1, "{}\n{}", ran.out, ran.err);
    let again = printed_codes(&ran.out);
    assert_eq!(again.len(), 2, "{}", ran.out);
    assert_eq!(again[0], shown[0]);
    assert_ne!(again[1], shown[0]);
    assert_eq!(panel.seen()[2].code(), shown[0]);
    assert_eq!(std::fs::read_to_string(&code_file).unwrap(), format!("{}\n", again[1]));

    // A file that does not hold a code is not taken for one.
    std::fs::write(&code_file, "not a code\n").unwrap();
    let ran = enroll_until_asked(&state, &panel, 6);
    assert_eq!(ran.code, 1);
    let fresh = printed_codes(&ran.out);
    assert_ne!(fresh[0], again[1]);
    assert!(enroll::is_pairing_code(&fresh[0]));

    // Paired: the code is used up and its file deleted.
    let ran = enroll(&state, &panel, fast());
    assert_eq!(ran.code, 0, "{}\n{}", ran.out, ran.err);
    assert_eq!(printed_codes(&ran.out), vec![fresh[0].clone()]);
    assert!(!code_file.exists());
}

#[test]
fn a_code_kept_for_another_panel_is_never_sent_to_a_new_one() {
    let dir = TempDir::new();
    let state = dir.state();
    let code_file = state.join("pairing.code");
    let first = FakePanel::start(vec![]);
    let ran = enroll_until_asked(&state, &first, 1);
    assert_eq!(ran.code, 1);
    let old = printed_codes(&ran.out);
    assert!(code_file.exists());

    // Other addresses (another port): the consent is asked again and the old code is dropped.
    let second = FakePanel::start(vec![]);
    let ran = enroll_until_asked(&state, &second, 1);
    assert_eq!(ran.code, 1, "{}\n{}", ran.out, ran.err);
    let new = printed_codes(&ran.out);
    assert_ne!(new[0], old[0]);
    assert!(second.seen().iter().all(|seen| seen.code() != old[0]));
    assert_eq!(std::fs::read_to_string(&code_file).unwrap(), format!("{}\n", new[0]));
}

/// A panel that sends its answer's headers at once and then its body one byte every 50 ms, for as long as it is read.
fn slow_panel() -> String {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let url = format!("http://127.0.0.1:{}", listener.local_addr().unwrap().port());
    std::thread::spawn(move || {
        for stream in listener.incoming() {
            let Ok(mut stream) = stream else { return };
            std::thread::spawn(move || {
                let mut head = [0u8; 4096];
                let _ = stream.read(&mut head);
                let body = "x".repeat(400);
                let _ = write!(
                    stream,
                    "HTTP/1.1 202 Accepted\r\nContent-Type: application/json\r\nContent-Length: {}\r\n\r\n",
                    body.len()
                );
                for byte in body.bytes() {
                    if stream.write_all(&[byte]).is_err() {
                        return;
                    }
                    std::thread::sleep(Duration::from_millis(50));
                }
            });
        }
    });
    url
}

fn signed_request() -> enroll::Request {
    let key = SigningKey::from_bytes(&[9; 32]);
    let now = spacegoat_worker::signing::timestamp_now().unwrap();
    enroll::request(&key, "ACDEFGHJ", &now).unwrap()
}

#[test]
fn one_request_ends_at_its_deadline_or_at_a_stop_whatever_the_panel_still_sends() {
    let url = slow_panel();
    // The whole answer must come within the request's time, not only each read.
    let timing = Timing {
        request_timeout: Duration::from_secs(1),
        ..recorded_timing()
    };
    let panel = Panel::new(&url, true, &timing).unwrap();
    let began = Instant::now();
    assert!(panel.send(&signed_request(), &AtomicBool::new(false)).is_err());
    assert!(began.elapsed() < Duration::from_secs(4), "{:?}", began.elapsed());

    // A stop while the answer comes ends the request within a read.
    let timing = Timing {
        request_timeout: Duration::from_secs(60),
        ..recorded_timing()
    };
    let panel = Panel::new(&url, true, &timing).unwrap();
    let stop = Arc::new(AtomicBool::new(false));
    let setter = Arc::clone(&stop);
    std::thread::spawn(move || {
        std::thread::sleep(Duration::from_millis(300));
        setter.store(true, Ordering::Relaxed);
    });
    let began = Instant::now();
    assert!(panel.send(&signed_request(), &stop).is_err());
    assert!(began.elapsed() < Duration::from_secs(3), "{:?}", began.elapsed());

    // Stopped before it starts: nothing is sent.
    let fake = FakePanel::start(vec![]);
    let panel = Panel::new(&fake.url, true, &recorded_timing()).unwrap();
    assert!(panel.send(&signed_request(), &AtomicBool::new(true)).is_err());
    assert!(fake.seen().is_empty());
}
