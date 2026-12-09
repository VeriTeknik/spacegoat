// SPDX-License-Identifier: AGPL-3.0-or-later
//! Pairing with the panel (`spec/worker.md` section 3, read with `spec/device.md` sections 1 to 3).
//!
//! The worker makes a pairing code, shows it with its fingerprint, and asks the hub service
//! `POST /api/ops/workers/enroll` with `{"code","publicKey"}`, signed as `worker-enroll`, until it is paired:
//!
//! | Answer | What the worker does |
//! |---|---|
//! | `202 {"status":"pending",...}` | Asks again after `Timing::poll` (10 s), with the same code |
//! | `200 {"status":"enrolled","workerId":<lowercase UUID>}` | Returns the id; the caller records it before using it |
//! | `409 {"error":"new_code_required"}` | Makes a new code and shows it; the first is tried at once, further ones in a row wait as for `503` |
//! | `403 {"error":"not_admitted"}` | No one has registered this worker's fingerprint in the panel yet: says once that it must be registered there first and the code typed second, keeps the code, and asks again after `Timing::poll` (10 s), without a growing wait |
//! | `401`, its body not read | Tries once more at once; after a second in a row says its identity is refused and asks again every `Timing::refused` (5 min). It never sets the clock |
//! | `404`, `429`, `503`, anything else, a body over 512 bytes, or no answer at all | Waits and asks again: 10 s, doubling to 5 min, plus a random addition of at most a quarter |
//!
//! Each request carries the same body, with the current timestamp and a new signature. Never two requests in a row
//! at once: a panel that alternates `401` and `new_code_required` is asked with growing waits, as when busy. The code
//! is kept in the state directory (`pair_keeping`, `statedir::PAIRING_CODE_FILE`) until the worker is paired, so a
//! stopped `enroll` shows the same code when it is run again.
//!
//! The client talks to one origin, over TLS with the certificate verified against the compiled-in Mozilla roots,
//! follows no redirect and takes no proxy from the environment. Plain `http` is refused unless the caller allows it
//! for this very machine (`cli::Options::allow_loopback_http`, which the binary never sets). Nothing secret is
//! printed: the code, the fingerprint and the worker id are what the person pairing it reads anyway.

use std::io::{Read, Write};
use std::path::Path;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::Duration;

use ed25519_dalek::SigningKey;

use crate::config::is_lowercase_uuid;
use crate::keystore::{self, KEY_ID};
use crate::signing::{self, Signed};

/// Where enrollment requests go, on the panel's origin.
pub const PATH: &str = "/api/ops/workers/enroll";
/// The principal of a worker that has no id yet.
pub const PRINCIPAL: &str = "worker-enroll";
/// The characters of a pairing code: no I/1, O/0, S/5, B/8, Z/2 (`spec/device.md` section 2, `core`'s
/// `SG_CODE_ALPHABET`).
pub const CODE_ALPHABET: &[u8; 26] = b"ACDEFGHJKLMNPQRTUVWXY34679";
/// The length of a pairing code.
pub const CODE_LEN: usize = 8;
/// Random bytes discarded in one code before the generator is taken for a broken one (`core`'s
/// `SG_CODE_MAX_DISCARDS`).
const CODE_MAX_DISCARDS: usize = 64;
/// The largest multiple of 26 that fits in a byte: bytes from here up are discarded, so that every character is
/// equally likely.
const UNBIASED_LIMIT: u8 = 234;
/// The longest answer body read; a longer one is unexpected, whatever its status (except `401`, never read).
pub const MAX_ANSWER: usize = 512;
/// How long a connection may take to open.
const CONNECT_TIMEOUT: Duration = Duration::from_secs(10);
/// How often a wait looks at the stop flag.
const STOP_POLL: Duration = Duration::from_millis(50);

/// The waits of the pairing loop. `contract()` holds the values of `spec/worker.md` and `spec/device.md`; tests give
/// shorter ones.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Timing {
    /// Between two requests while the panel holds the request (`pending`).
    pub poll: Duration,
    /// The first wait after a busy or unexpected answer; it doubles up to `busy_max`.
    pub busy_first: Duration,
    pub busy_max: Duration,
    /// Between two requests once the worker has said it is refused.
    pub refused: Duration,
    /// The longest one request may take, its answer included. Not set by the contract: 30 seconds.
    pub request_timeout: Duration,
}

impl Timing {
    pub const fn contract() -> Self {
        Self {
            poll: Duration::from_secs(10),
            busy_first: Duration::from_secs(10),
            busy_max: Duration::from_secs(300),
            refused: Duration::from_secs(300),
            request_timeout: Duration::from_secs(30),
        }
    }
}

impl Default for Timing {
    fn default() -> Self {
        Self::contract()
    }
}

/// Whether `enroll` pairs with the panel. The binary always does, with the contract's timing; `Skip` is for tests of
/// the steps before pairing (consent, key, addresses), which must not reach for a network.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Pairing {
    With(Timing),
    Skip,
}

impl Default for Pairing {
    fn default() -> Self {
        Self::With(Timing::contract())
    }
}

/// A pairing code from `next_byte`, made as `core` makes it: bytes 234 to 255 are discarded, the rest pick
/// `byte mod 26`. `None` when the source gives no byte, or more than 64 discarded ones for one code.
pub fn pairing_code(next_byte: &mut dyn FnMut() -> Option<u8>) -> Option<String> {
    let mut code = String::with_capacity(CODE_LEN);
    let mut discarded = 0;
    while code.len() < CODE_LEN {
        let byte = next_byte()?;
        if byte >= UNBIASED_LIMIT {
            discarded += 1;
            if discarded > CODE_MAX_DISCARDS {
                return None;
            }
            continue;
        }
        code.push(char::from(*CODE_ALPHABET.get(usize::from(byte % 26))?));
    }
    Some(code)
}

/// A pairing code from the system's random generator.
pub fn new_pairing_code() -> Option<String> {
    let mut pool = [0u8; 32];
    let mut used = pool.len();
    pairing_code(&mut || {
        if used == pool.len() {
            getrandom::fill(&mut pool).ok()?;
            used = 0;
        }
        let byte = pool.get(used).copied();
        used += 1;
        byte
    })
}

/// Exactly `CODE_LEN` characters of `CODE_ALPHABET`.
pub fn is_pairing_code(text: &str) -> bool {
    text.len() == CODE_LEN && text.bytes().all(|b| CODE_ALPHABET.contains(&b))
}

/// The request body: canonical JSON of the two fields (`code` sorts before `publicKey`). Both values are of
/// characters that JSON does not escape.
pub fn request_body(code: &str, public_key_text: &str) -> Vec<u8> {
    format!(r#"{{"code":"{code}","publicKey":"{public_key_text}"}}"#).into_bytes()
}

/// One enrollment request, ready to send.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Request {
    pub body: Vec<u8>,
    pub signed: Signed,
}

/// The enrollment request for `code` at `timestamp`; `None` when the code or the timestamp is not of its form.
pub fn request(key: &SigningKey, code: &str, timestamp: &str) -> Option<Request> {
    if !is_pairing_code(code) {
        return None;
    }
    let body = request_body(code, &keystore::public_key_text(key));
    let signed = signing::sign_request(key, PRINCIPAL, "POST", PATH, timestamp, &body)?;
    Some(Request { body, signed })
}

/// What an answer of the hub service means to the worker.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Answer {
    Pending,
    Enrolled(String),
    NewCodeRequired,
    /// `401`: the service does not say why.
    Refused,
    /// `403 {"error":"not_admitted"}`: no one has registered this key's fingerprint in the panel yet.
    NotAdmitted,
    /// Busy, not offered, or not an answer this worker understands: wait and ask again.
    Unexpected,
}

/// Read an answer. `body` is what was read of it, at most `MAX_ANSWER + 1` bytes; it is not looked at for a `401`.
pub fn classify(status: u16, body: &[u8]) -> Answer {
    if status == 401 {
        return Answer::Refused;
    }
    if body.len() > MAX_ANSWER {
        return Answer::Unexpected;
    }
    let Ok(serde_json::Value::Object(object)) = serde_json::from_slice::<serde_json::Value>(body) else {
        return Answer::Unexpected;
    };
    let field = |name: &str| object.get(name).and_then(serde_json::Value::as_str);
    match (status, field("status"), field("error")) {
        (202, Some("pending"), _) => Answer::Pending,
        (200, Some("enrolled"), _) => match field("workerId") {
            Some(id) if is_lowercase_uuid(id) => Answer::Enrolled(id.to_owned()),
            _ => Answer::Unexpected,
        },
        (409, _, Some("new_code_required")) => Answer::NewCodeRequired,
        (403, _, Some("not_admitted")) => Answer::NotAdmitted,
        _ => Answer::Unexpected,
    }
}

/// The panel's enrollment endpoint, and the client that reaches it.
pub struct Panel {
    client: reqwest::blocking::Client,
    url: String,
    request_timeout: Duration,
}

impl Panel {
    /// `base_url` is an origin checked by `config::Config::new`. Plain `http` is taken only when `allow_loopback_http`
    /// (and the configuration allows it only for 127.0.0.1 and [::1]).
    pub fn new(base_url: &str, allow_loopback_http: bool, timing: &Timing) -> Result<Self, String> {
        if !allow_loopback_http && !base_url.starts_with("https://") {
            return Err("the panel's address must be https".to_owned());
        }
        let client = client_builder(allow_loopback_http)
            .timeout(timing.request_timeout)
            .build()
            .map_err(|error| format!("the HTTP client could not be made: {error}"))?;
        Ok(Self {
            client,
            url: format!("{base_url}{PATH}"),
            request_timeout: timing.request_timeout,
        })
    }

    /// Send one request and read its answer. `Err` says, in a few words, why no answer came. The whole request, its
    /// answer read to the end included, takes at most `Timing::request_timeout`; `stop` is looked at before it is sent
    /// and between reads of the answer.
    pub fn send(&self, request: &Request, stop: &AtomicBool) -> Result<Answer, &'static str> {
        if stop.load(Ordering::Relaxed) {
            return Err("stopped");
        }
        let deadline = std::time::Instant::now() + self.request_timeout;
        let response = self
            .client
            .post(&self.url)
            .header("Content-Type", "application/json")
            .header("X-VT-Principal", PRINCIPAL)
            .header("X-VT-Key-Id", KEY_ID)
            .header("X-VT-Timestamp", &request.signed.timestamp)
            .header("X-VT-Signature", &request.signed.signature)
            .body(request.body.clone())
            .send()
            .map_err(|error| reason(&error))?;
        let status = response.status().as_u16();
        if status == 401 {
            return Ok(Answer::Refused);
        }
        let mut body = Vec::with_capacity(MAX_ANSWER + 1);
        // At most one byte past the limit: enough to know it is over.
        let mut reader = response.take(MAX_ANSWER as u64 + 1);
        let mut buffer = [0u8; 256];
        loop {
            if stop.load(Ordering::Relaxed) {
                return Err("stopped");
            }
            if std::time::Instant::now() > deadline {
                return Err("no answer in time");
            }
            let n = match reader.read(&mut buffer) {
                Ok(n) => n,
                Err(error) if error.kind() == std::io::ErrorKind::Interrupted => continue,
                Err(_) => return Err("the answer could not be read"),
            };
            if n == 0 {
                break;
            }
            body.extend_from_slice(buffer.get(..n).unwrap_or_default());
        }
        Ok(classify(status, &body))
    }
}

/// Every HTTP client of the worker starts from this one: rustls with the compiled-in Mozilla roots, `https` only
/// (plain `http` only when `allow_loopback_http`, which the binary never sets), no redirect followed, no proxy from
/// the environment, no `Referer`, a 10-second connect timeout and the worker's User-Agent. The caller sets the
/// timeout of its own requests.
pub fn client_builder(allow_loopback_http: bool) -> reqwest::blocking::ClientBuilder {
    reqwest::blocking::Client::builder()
        .use_rustls_tls()
        .https_only(!allow_loopback_http)
        .redirect(reqwest::redirect::Policy::none())
        .no_proxy()
        .referer(false)
        .connect_timeout(CONNECT_TIMEOUT)
        .user_agent(concat!("spacegoat-worker/", env!("CARGO_PKG_VERSION")))
}

/// Why a request got no answer, in a few words. A `reqwest::Error` is never formatted itself: its text carries the
/// URL, which for a model download is a short-lived address that grants the file.
pub fn reason(error: &reqwest::Error) -> &'static str {
    if error.is_timeout() {
        "no answer in time"
    } else if error.is_connect() {
        "no connection"
    } else {
        "the request failed"
    }
}

/// How pairing ended.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Outcome {
    /// Paired: the `workerId` the panel gave.
    Enrolled(String),
    /// `stop` was set before the panel paired the worker.
    Stopped,
    /// The system's random generator gave no code.
    NoRandom,
}

/// The wait after `failures` busy or unexpected answers in a row (1 for the first): `busy_first` doubling up to
/// `busy_max`, plus a random addition of at most a quarter of it.
pub fn busy_wait(timing: &Timing, failures: u32, random: u32) -> Duration {
    let doublings = failures.saturating_sub(1).min(16);
    let base = timing.busy_first.saturating_mul(1u32 << doublings).min(timing.busy_max);
    let quarter = u64::try_from(base.as_millis() / 4).unwrap_or(u64::MAX);
    base.saturating_add(Duration::from_millis(u64::from(random) % quarter.saturating_add(1)))
}

fn random_u32() -> u32 {
    let mut bytes = [0u8; 4];
    // Without a random addition the wait is still the contract's base wait.
    let _ = getrandom::fill(&mut bytes);
    u32::from_le_bytes(bytes)
}

/// Sleep `duration` unless `stop` is set first; whether the whole wait passed.
fn wait(duration: Duration, stop: &AtomicBool) -> bool {
    let end = std::time::Instant::now() + duration;
    loop {
        if stop.load(Ordering::Relaxed) {
            return false;
        }
        let now = std::time::Instant::now();
        if now >= end {
            return true;
        }
        std::thread::sleep(STOP_POLL.min(end - now));
    }
}

fn say(out: &mut dyn Write, text: &str) {
    // The output is for the person pairing the worker; a write that fails does not stop the pairing.
    let _ = out.write_all(text.as_bytes()).and_then(|()| out.flush());
}

fn show_code(out: &mut dyn Write, code: &str, fingerprint: &str, new: bool) {
    let lead = if new {
        "\nThe panel asked for a new code.\n"
    } else {
        "\n"
    };
    say(
        out,
        &format!(
            "{lead}pairing code: {code}\nfingerprint: {fingerprint}\nIn the panel, first register this worker's \
             fingerprint (the one above); then type the pairing code there, check that the fingerprint it shows is the \
             one above, and confirm.\n"
        ),
    );
}

/// Pair `key` with the panel: ask until it answers `enrolled`, or until `stop` is set. Progress goes to `out`.
pub fn pair(panel: &Panel, key: &SigningKey, timing: &Timing, stop: &AtomicBool, out: &mut dyn Write) -> Outcome {
    pair_with(panel, key, timing, stop, out, &mut |delay| wait(delay, stop))
}

/// `pair`, keeping the code in `code_file` (`statedir::PAIRING_CODE_FILE`): a code kept there by an earlier `enroll`
/// is shown and sent again, so the code typed in the panel still names this worker after a restart; a new code (the
/// first, or one the panel asks for) is written there before it is shown. The file is 0600 and written atomically;
/// one that cannot be written leaves the code in memory only, and the next `enroll` makes a new one. The caller
/// deletes it once the worker id is recorded.
pub fn pair_keeping(
    panel: &Panel,
    key: &SigningKey,
    timing: &Timing,
    stop: &AtomicBool,
    out: &mut dyn Write,
    code_file: &Path,
) -> Outcome {
    pair_inner(
        panel,
        key,
        timing,
        stop,
        out,
        &mut |delay| wait(delay, stop),
        Some(code_file),
    )
}

/// The code kept in `code_file`, when it holds one of the right form.
pub fn kept_code(code_file: &Path) -> Option<String> {
    let file = crate::fsutil::open_regular(code_file, std::fs::OpenOptions::new().read(true)).ok()?;
    let mut text = String::new();
    (&file).take(64).read_to_string(&mut text).ok()?;
    let code = text.strip_suffix('\n')?;
    is_pairing_code(code).then(|| code.to_owned())
}

fn keep_code(code_file: Option<&Path>, code: &str, out: &mut dyn Write) {
    if let Some(path) = code_file
        && crate::fsutil::write_own_file(path, format!("{code}\n").as_bytes()).is_err()
    {
        say(
            out,
            "the pairing code could not be kept in the state directory; `enroll` run again shows a new one\n",
        );
    }
}

/// `pair`, with the waits made by `wait_for`, which says whether the whole wait passed (`false`: stop). Tests pass a
/// waiter that records the waits asked for instead of sleeping them.
pub fn pair_with(
    panel: &Panel,
    key: &SigningKey,
    timing: &Timing,
    stop: &AtomicBool,
    out: &mut dyn Write,
    wait_for: &mut dyn FnMut(Duration) -> bool,
) -> Outcome {
    pair_inner(panel, key, timing, stop, out, wait_for, None)
}

fn pair_inner(
    panel: &Panel,
    key: &SigningKey,
    timing: &Timing,
    stop: &AtomicBool,
    out: &mut dyn Write,
    wait_for: &mut dyn FnMut(Duration) -> bool,
    code_file: Option<&Path>,
) -> Outcome {
    let fingerprint = keystore::fingerprint(key);
    let mut code = match code_file.and_then(kept_code) {
        Some(kept) => kept,
        None => {
            let Some(fresh) = new_pairing_code() else {
                return Outcome::NoRandom;
            };
            keep_code(code_file, &fresh, out);
            fresh
        }
    };
    show_code(out, &code, &fingerprint, false);
    let mut failures: u32 = 0;
    let mut refusals: u32 = 0;
    let mut new_codes: u32 = 0;
    // Answers in a row that each asked for another request at once (a first 401, a first new code).
    let mut at_once: u32 = 0;
    let mut waiting_said = false;
    let mut unreachable_said = false;
    let mut not_admitted_said = false;
    loop {
        if stop.load(Ordering::Relaxed) {
            return Outcome::Stopped;
        }
        // A clock before 2001 or after 2286 gives no ten-digit timestamp: the service would refuse it, so it is
        // treated as its refusal, without sending.
        let answer = match signing::timestamp_now().and_then(|now| request(key, &code, &now)) {
            Some(request) => panel.send(&request, stop),
            None => Ok(Answer::Refused),
        };
        // A stop while the request was under way: what it brought is not acted on, except `enrolled`, which is
        // taken so that the id the panel gave is recorded.
        if stop.load(Ordering::Relaxed) && !matches!(answer, Ok(Answer::Enrolled(_))) {
            return Outcome::Stopped;
        }
        let delay = match answer {
            Ok(Answer::Enrolled(id)) => return Outcome::Enrolled(id),
            Ok(Answer::Pending) => {
                (failures, refusals, new_codes) = (0, 0, 0);
                unreachable_said = false;
                not_admitted_said = false;
                if !waiting_said {
                    say(out, "waiting for the panel to confirm\n");
                    waiting_said = true;
                }
                timing.poll
            }
            Ok(Answer::NotAdmitted) => {
                (failures, refusals, new_codes) = (0, 0, 0);
                unreachable_said = false;
                waiting_said = false;
                if !not_admitted_said {
                    say(
                        out,
                        &format!(
                            "the panel answered that this worker's fingerprint is not registered yet: in the panel, \
                             register this worker's fingerprint first, then type the pairing code; asking again every \
                             {} seconds\n",
                            timing.poll.as_secs()
                        ),
                    );
                    not_admitted_said = true;
                }
                timing.poll
            }
            Ok(Answer::NewCodeRequired) => {
                (failures, refusals) = (0, 0);
                new_codes = new_codes.saturating_add(1);
                let Some(fresh) = new_pairing_code() else {
                    return Outcome::NoRandom;
                };
                code = fresh;
                keep_code(code_file, &code, out);
                show_code(out, &code, &fingerprint, true);
                waiting_said = false;
                // The first new code is tried at once; a run of them waits as for a busy service.
                if new_codes == 1 {
                    Duration::ZERO
                } else {
                    busy_wait(timing, new_codes - 1, random_u32())
                }
            }
            Ok(Answer::Refused) => {
                (failures, new_codes) = (0, 0);
                refusals = refusals.saturating_add(1);
                waiting_said = false;
                match refusals {
                    // Once more at once: the worker does not set the clock, so nothing else changes first.
                    1 => Duration::ZERO,
                    2 => {
                        say(
                            out,
                            &format!(
                                "identity refused: the panel did not accept this worker's request; it asks again \
                                 every {} seconds. The panel does not say why; a wrong clock on this computer is \
                                 one cause, and its owner sets it.\n",
                                timing.refused.as_secs()
                            ),
                        );
                        timing.refused
                    }
                    _ => timing.refused,
                }
            }
            Ok(Answer::Unexpected) => {
                (refusals, new_codes) = (0, 0);
                failures = failures.saturating_add(1);
                busy_wait(timing, failures, random_u32())
            }
            Err(why) => {
                (refusals, new_codes) = (0, 0);
                failures = failures.saturating_add(1);
                if !unreachable_said {
                    say(out, &format!("could not reach the panel ({why}); asking again\n"));
                    unreachable_said = true;
                }
                busy_wait(timing, failures, random_u32())
            }
        };
        // One request at once, never two in a row: a panel that alternates 401 and `new_code_required` would
        // otherwise be asked without a pause. A run of them waits as for a busy service, longer each time.
        at_once = if delay.is_zero() { at_once.saturating_add(1) } else { 0 };
        let delay = if at_once > 1 {
            busy_wait(timing, at_once - 1, random_u32())
        } else {
            delay
        };
        if !wait_for(delay) {
            return Outcome::Stopped;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const VECTORS: &str = include_str!("../../spec/vectors/worker-signing.json");

    fn hex(data: &[u8]) -> String {
        crate::fsutil::hex(data)
    }

    fn at<'a>(value: &'a serde_json::Value, name: &str) -> &'a serde_json::Value {
        value.get(name).unwrap_or(&serde_json::Value::Null)
    }

    /// The enrollment request of `workerEnroll`, byte for byte: body, signed message and signature.
    #[test]
    fn the_request_is_the_published_vector_byte_for_byte() {
        let vectors: serde_json::Value = serde_json::from_str(VECTORS).unwrap_or_default();
        let vector = at(&vectors, "workerEnroll");
        let key: [u8; 32] = std::array::from_fn(|i| u8::try_from(i).unwrap_or(0));
        let key = SigningKey::from_bytes(&key);
        assert_eq!(keystore::public_key_text(&key), *at(&vectors, "publicKey"));
        assert_eq!(*at(&vectors, "keyId"), KEY_ID);
        assert_eq!(*at(vector, "principal"), PRINCIPAL);
        assert_eq!(*at(vector, "method"), "POST");
        assert_eq!(*at(vector, "path"), PATH);

        let timestamp = at(vector, "timestamp").as_str().unwrap_or_default();
        let Some(made) = request(&key, "ACDEFGHJ", timestamp) else {
            unreachable!("the vector's code and timestamp are of their form");
        };
        assert_eq!(hex(&made.body), *at(vector, "bodyHex"));
        assert_eq!(
            hex(&signing::request_message(
                PRINCIPAL, "POST", PATH, timestamp, &made.body
            )),
            *at(vector, "messageHex")
        );
        assert_eq!(made.signed.timestamp, timestamp);
        assert_eq!(made.signed.signature, *at(vector, "signature"));
        // The fingerprint `core` shows for the same key (`spec/device.md` section 3).
        assert_eq!(keystore::fingerprint(&key), "5647 5AA7 5463 474C");
    }

    #[test]
    fn a_request_is_made_only_with_a_code_and_a_timestamp_of_their_form() {
        let key = SigningKey::from_bytes(&[3; 32]);
        assert!(request(&key, "ACDEFGHJ", "1792749600").is_some());
        for code in ["ACDEFGH", "ACDEFGHJK", "acdefghj", "ACDEFGH0", "ACDE FGH", ""] {
            assert!(request(&key, code, "1792749600").is_none(), "{code}");
        }
        assert!(request(&key, "ACDEFGHJ", "999999999").is_none());
    }

    fn code_of(bytes: &[u8]) -> (Option<String>, usize) {
        let mut at = 0;
        let code = pairing_code(&mut || {
            // A feed that runs out repeats its last byte, as `core`'s test feed does.
            let byte = bytes.get(at).or_else(|| bytes.last()).copied();
            at += 1;
            byte
        });
        (code, at)
    }

    /// The cases of `core/tests/test_pairing.c`, so that a code is made exactly as `core` makes it.
    #[test]
    fn a_pairing_code_is_made_as_core_makes_it() {
        assert_eq!(
            code_of(&[0, 1, 25, 26, 27, 51, 233, 130]),
            (Some("AC9AC99A".to_owned()), 8)
        );
        assert_eq!(
            code_of(&[234, 255, 240, 2, 250, 3, 4, 5, 6, 7, 8, 9]),
            (Some("DEFGHJKL".to_owned()), 12)
        );
        // A source stuck on a discarded value ends in a failure, not in a loop.
        let (code, at) = code_of(&[255]);
        assert_eq!(code, None);
        assert!(at <= CODE_LEN + CODE_MAX_DISCARDS + 1);
        // Every character can come out, and nothing else does.
        let mut seen = [false; 26];
        for byte in 0..UNBIASED_LIMIT {
            let (code, _) = code_of(&[byte]);
            for c in code.unwrap_or_default().bytes() {
                let place = CODE_ALPHABET.iter().position(|a| *a == c);
                assert!(place.is_some());
                if let Some(slot) = place.and_then(|p| seen.get_mut(p)) {
                    *slot = true;
                }
            }
        }
        assert!(seen.iter().all(|s| *s));
        assert_eq!(256 - 256 % 26, usize::from(UNBIASED_LIMIT));
        assert!(new_pairing_code().is_some_and(|code| is_pairing_code(&code)));
    }

    #[test]
    fn answers_are_read_as_the_contract_says() {
        let id = "00000000-0000-4000-8000-000000000002";
        assert_eq!(
            classify(202, br#"{"status":"pending","expiresAt":"2026-12-09T10:15:00.000Z"}"#),
            Answer::Pending
        );
        assert_eq!(
            classify(200, format!(r#"{{"status":"enrolled","workerId":"{id}"}}"#).as_bytes()),
            Answer::Enrolled(id.to_owned())
        );
        assert_eq!(
            classify(409, br#"{"error":"new_code_required"}"#),
            Answer::NewCodeRequired
        );
        assert_eq!(classify(401, &[b'x'; 4096]), Answer::Refused);
        assert_eq!(classify(403, br#"{"error":"not_admitted"}"#), Answer::NotAdmitted);
        for other in [r#"{"error":"forbidden"}"#, "", r#"{"status":"not_admitted"}"#] {
            assert_eq!(classify(403, other.as_bytes()), Answer::Unexpected, "{other}");
        }
        assert_eq!(classify(409, br#"{"error":"not_admitted"}"#), Answer::Unexpected);
        for (status, body) in [
            (
                200,
                r#"{"status":"enrolled","workerId":"00000000-0000-4000-8000-00000000000A"}"#,
            ),
            (200, r#"{"status":"enrolled"}"#),
            (200, r#"{"status":"pending"}"#),
            (
                202,
                r#"{"status":"enrolled","workerId":"00000000-0000-4000-8000-000000000002"}"#,
            ),
            (409, r#"{"error":"other"}"#),
            (404, ""),
            (429, ""),
            (503, r#"{"status":"pending"}"#),
            (
                500,
                r#"{"status":"enrolled","workerId":"00000000-0000-4000-8000-000000000002"}"#,
            ),
            (200, "[]"),
            (200, "not json"),
        ] {
            assert_eq!(classify(status, body.as_bytes()), Answer::Unexpected, "{status} {body}");
        }
        let long = format!(
            r#"{{"status":"enrolled","workerId":"{id}","pad":"{}"}}"#,
            "x".repeat(600)
        );
        assert_eq!(classify(200, long.as_bytes()), Answer::Unexpected);
    }

    #[test]
    fn a_busy_wait_doubles_to_its_limit_with_at_most_a_quarter_added() {
        let timing = Timing::contract();
        assert_eq!(busy_wait(&timing, 1, 0), Duration::from_secs(10));
        assert_eq!(busy_wait(&timing, 2, 0), Duration::from_secs(20));
        assert_eq!(busy_wait(&timing, 5, 0), Duration::from_secs(160));
        assert_eq!(busy_wait(&timing, 6, 0), Duration::from_secs(300));
        assert_eq!(busy_wait(&timing, 1000, 0), Duration::from_secs(300));
        assert_eq!(busy_wait(&timing, 1, 2_500), Duration::from_millis(12_500));
        assert_eq!(busy_wait(&timing, 1, 2_501), Duration::from_secs(10));
        for random in [0, 1, 2_500, 2_501, u32::MAX] {
            let wait = busy_wait(&timing, 1, random);
            assert!(wait >= Duration::from_secs(10) && wait <= Duration::from_millis(12_500));
            let wait = busy_wait(&timing, 9, random);
            assert!(wait >= Duration::from_secs(300) && wait <= Duration::from_secs(375));
        }
    }

    #[test]
    fn the_contract_timing_is_the_spec_s() {
        let timing = Timing::contract();
        assert_eq!(timing.poll, Duration::from_secs(10));
        assert_eq!(timing.busy_first, Duration::from_secs(10));
        assert_eq!(timing.busy_max, Duration::from_secs(300));
        assert_eq!(timing.refused, Duration::from_secs(300));
        assert_eq!(Pairing::default(), Pairing::With(timing));
    }

    #[test]
    fn plain_http_is_refused_unless_allowed() {
        let timing = Timing::contract();
        assert!(Panel::new("http://127.0.0.1:8080", false, &timing).is_err());
        assert!(Panel::new("http://127.0.0.1:8080", true, &timing).is_ok());
        assert!(Panel::new("https://panel.example", false, &timing).is_ok());
    }
}
