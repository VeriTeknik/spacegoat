// SPDX-License-Identifier: AGPL-3.0-or-later
//! The relay connection (`spec/worker.md` sections 4 to 6): the signed connect request, the challenge and `hello`,
//! the frames and their limits, liveness, and connecting again.
//!
//! - **Where it connects.** Only to the relay of `config.json`, over `wss` on port 443 (an address naming another
//!   port is refused), with the server certificate verified against the compiled-in Mozilla roots (rustls with the ring
//!   provider, chosen here). Plain `ws` is refused here, whatever `config.json` holds, unless the caller allows it
//!   for 127.0.0.1 and [::1] (`cli::Options::allow_loopback_http`, tests only). A redirect is never followed: any
//!   answer but `101` to the upgrade is a failed attempt.
//! - **The challenge.** The worker signs it only when its `relay` is exactly the host name it dialled (lowercase, no
//!   port) and its nonce has the contract's form (43 characters of base64url, canonical); otherwise it closes the
//!   connection without answering.
//! - **Limits.** The WebSocket layer refuses a message from the relay over 4 MiB before reading it
//!   (`WebSocketConfig`); after parsing, only `job_open` may be over 1 MiB. Every frame the worker sends goes through
//!   one function (`Outbound`) that measures it: none is over 1 MiB. A piece of an answer that would be is not split
//!   (one `data:` line is one JSON value and one frame): its job is closed with `error` (`jobs`).
//! - **Liveness.** `ping` is answered with `pong`. Sixty seconds without any message from the relay closes the
//!   connection; the challenge must come within 10 s of the upgrade. Every timer counts monotonic time (`Instant`): on
//!   a computer that slept, the time it was awake. A connection is attempted again after 10 s, doubling to 5 min,
//!   with at most a quarter added at random; the wait starts from 10 s again after a connection that stayed up for a minute. `duplicate`, `shutdown`
//!   and any other error code are a lost connection; `revoked` stops the worker for good. A `401` on the upgrade is
//!   tried again every 5 minutes, and said once: the worker cannot tell a revoked worker from a wrong clock.
//! - **`ready`.** Sent after `hello` once the model is ready (`engine::Engine::offer`, which asks
//!   `models::Catalog::readiness` with the clock of that moment). While the worker must take no work but can stay
//!   connected (paused, a list that expired or no longer names the model, the model not loaded or not ready, over
//!   the memory budget) it sends `ready` with `slots` 0 and the last `ready`'s model and context, and `ready` with its
//!   real slots when it can work again. Paused when it connects (or connecting again while paused) with its model
//!   loaded, it sends `ready` with `slots` 0 and that model and context at once; otherwise, before a first `ready`, it
//!   sends none (section 5.3).
//! - **Jobs** (`jobs`). One at a time (`slots` 1). A `job_open` the worker cannot take (paused, draining, not
//!   ready, list expired, low memory, a job already open, `req.stream` not `true`) is answered at once with
//!   `job_close` and status `refused`, usage 0/0, and nothing of it reaches the model. A job id already used on the
//!   connection is `bad_frame`. `cancel` drops the request to the model process at once and answers `job_close` with
//!   status `cancelled`. A job that was taken and failed, or that the worker stopped, ends with `error`. After the
//!   worker sends an `error` frame it sends nothing more, not even the open job's `job_close`.
//! - **Drain** (`spacegoat-worker drain`). The worker sends `drain` when it sees the marker, takes no new job, lets
//!   the open one end, closes the connection and stops. `drain --off` before that withdraws it: the relay was told
//!   `drain` already, so the worker still lets the open job end and closes the connection, but then connects again
//!   instead of stopping.
//! - **What is logged** (section 8). A job's id, its duration, its token counts and its status, with the worker's own
//!   words for why a job ended in `error`; connection events in the worker's own words. Never a prompt, an answer, a
//!   request body, a lease id, a relay's error text or a library's error message (which can quote what it was given).

use std::io;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

use base64::Engine as _;
use base64::engine::general_purpose::URL_SAFE_NO_PAD;
use ed25519_dalek::{Signer, SigningKey};
use futures_util::{SinkExt, StreamExt};
use serde_json::{Map, Value};
use tokio::io::{AsyncRead, AsyncWrite};
use tokio::sync::mpsc;
use tokio_tungstenite::WebSocketStream;
use tokio_tungstenite::tungstenite::client::IntoClientRequest;
use tokio_tungstenite::tungstenite::http::HeaderValue;
use tokio_tungstenite::tungstenite::protocol::WebSocketConfig;
use tokio_tungstenite::tungstenite::{Error as WsError, Message};

use crate::config::{Mode, is_lowercase_uuid};
use crate::engine::{Engine, Offer, ReadyInfo};
use crate::jobs::{self, JobEvent, JobStatus, Usage};
use crate::keystore;
use crate::signing;

/// The path of the connect request.
pub const CONNECT_PATH: &str = "/v1/worker/connect";
/// What the challenge signature starts with.
pub const CHALLENGE_PREFIX: &str = "spacegoat-worker-challenge/v1\n";
/// The longest message read from the relay.
pub const MAX_FROM_RELAY: usize = 4 * 1024 * 1024;
/// The longest message from the relay that is not a `job_open`, and the longest message sent to it.
pub const MAX_FRAME: usize = 1024 * 1024;
/// A nonce: 32 bytes in base64url without padding.
pub const NONCE_LEN: usize = 43;
/// The longest lease id taken (`is_lease_id`).
pub const MAX_LEASE_ID: usize = 128;

/// The waits of the relay connection. `contract()` holds the contract's values and this worker's own where the
/// contract sets none.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Timing {
    /// The first wait before connecting again (contract: 10 s).
    pub reconnect_base: Duration,
    /// The longest (contract: 5 min).
    pub reconnect_cap: Duration,
    /// The wait after a `401` on the upgrade (contract: 5 min).
    pub refused_wait: Duration,
    /// Silence from the relay that closes the connection (contract: 60 s).
    pub silence: Duration,
    /// How long the worker waits for the challenge after the upgrade (contract: 10 s).
    pub challenge_wait: Duration,
    /// How long a connection must stay up for the wait to start from `reconnect_base` again (this worker: 60 s).
    pub stable: Duration,
    /// Connecting, TLS and the upgrade together (this worker: 30 s).
    pub connect_timeout: Duration,
    /// Sending one frame (this worker: 30 s); a relay that does not read is a lost connection.
    pub send_timeout: Duration,
    /// How often the marker, the model and the stop flag are looked at (this worker: 1 s).
    pub tick: Duration,
    /// The longest the model process may stay silent during a job (this worker: 5 min: a long prompt is read before
    /// the first piece of the answer comes).
    pub job_stall: Duration,
}

impl Timing {
    pub const fn contract() -> Self {
        Self {
            reconnect_base: Duration::from_secs(10),
            reconnect_cap: Duration::from_secs(5 * 60),
            refused_wait: Duration::from_secs(5 * 60),
            silence: Duration::from_secs(60),
            challenge_wait: Duration::from_secs(10),
            stable: Duration::from_secs(60),
            connect_timeout: Duration::from_secs(30),
            send_timeout: Duration::from_secs(30),
            tick: Duration::from_secs(1),
            job_stall: Duration::from_secs(5 * 60),
        }
    }

    /// The wait before attempt `failures + 1` after `failures` lost connections in a row (0 for the first): the
    /// base doubled that many times, at most the cap, plus at most a quarter at random.
    pub fn reconnect_wait(&self, failures: u32) -> Duration {
        let factor = 2u32.checked_pow(failures.min(31)).unwrap_or(u32::MAX);
        let wait = self
            .reconnect_base
            .checked_mul(factor)
            .unwrap_or(self.reconnect_cap)
            .min(self.reconnect_cap);
        crate::inference::with_jitter(wait)
    }
}

impl Default for Timing {
    fn default() -> Self {
        Self::contract()
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The address

/// Where the worker dials: from the relay origin of `config.json`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Dial {
    /// `wss` (TLS) or plain `ws` (tests, loopback only).
    pub secure: bool,
    /// The host name in lowercase, without a port and, for an IPv6 address, without brackets: what the challenge's
    /// `relay` must be, and the name the certificate is verified for.
    pub host: String,
    pub port: u16,
    /// `host[:port]` as the URL has it (brackets kept).
    authority: String,
}

impl Dial {
    /// The relay origin (`config::Config`'s form: `wss://host[:port]`). Plain `ws` only when `allow_loopback`, and
    /// only to 127.0.0.1 or [::1]: `config.json` is read with that allowance, so this is where it is refused.
    pub fn of(relay: &str, allow_loopback: bool) -> Result<Self, &'static str> {
        let (secure, authority) = if let Some(rest) = relay.strip_prefix("wss://") {
            (true, rest)
        } else if let Some(rest) = relay.strip_prefix("ws://") {
            (false, rest)
        } else {
            return Err("the relay's address must be wss");
        };
        if authority.is_empty() || authority.contains(['/', '?', '#', '@']) {
            return Err("the relay's address must be an origin");
        }
        let (host, port) = if let Some(inside) = authority.strip_prefix('[') {
            let (address, after) = inside.split_once(']').ok_or("the relay's address is malformed")?;
            let port = match after {
                "" => None,
                _ => Some(after.strip_prefix(':').ok_or("the relay's address is malformed")?),
            };
            (address, port)
        } else {
            match authority.split_once(':') {
                Some((host, port)) => (host, Some(port)),
                None => (authority, None),
            }
        };
        let ipv6 = authority.starts_with('[');
        if host.is_empty()
            || host.bytes().any(|b| b.is_ascii_uppercase())
            || (!ipv6 && !crate::config::is_host_name(host))
        {
            return Err("the relay's address is malformed");
        }
        let port = match port {
            None => 443,
            Some(digits) => match digits.parse::<u16>() {
                Ok(port) if port > 0 && digits.bytes().all(|b| b.is_ascii_digit()) => port,
                _ => return Err("the relay's address is malformed"),
            },
        };
        if secure && port != 443 {
            return Err("the relay's address must not name a port: wss is on port 443 only");
        }
        if !secure {
            if !allow_loopback {
                return Err("the relay's address must be wss (plain ws is for tests on this machine only)");
            }
            if host != "127.0.0.1" && host != "::1" {
                return Err("plain ws is allowed to 127.0.0.1 and [::1] only");
            }
        }
        Ok(Self {
            secure,
            host: host.to_owned(),
            port,
            authority: authority.to_owned(),
        })
    }

    /// The connect request's URL.
    pub fn url(&self) -> String {
        let scheme = if self.secure { "wss" } else { "ws" };
        format!("{scheme}://{}{CONNECT_PATH}", self.authority)
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The signatures

/// The principal of a paired worker.
pub fn principal(worker_id: &str) -> String {
    format!("worker:{worker_id}")
}

/// The connect request's signature (section 4.1): `GET`, the fixed path, no body.
pub fn sign_connect(key: &SigningKey, worker_id: &str, timestamp: &str) -> Option<signing::Signed> {
    signing::sign_request(key, &principal(worker_id), "GET", CONNECT_PATH, timestamp, b"")
}

/// The bytes a `hello` signs (section 4.2).
pub fn challenge_message(relay: &str, worker_id: &str, nonce: &str) -> Vec<u8> {
    format!("{CHALLENGE_PREFIX}{relay}\n{worker_id}\n{nonce}").into_bytes()
}

/// A nonce of the contract's form: 43 characters of `A-Z a-z 0-9 - _`, the canonical spelling of 32 bytes (the
/// unused low bits zero).
pub fn is_nonce(text: &str) -> bool {
    text.len() == NONCE_LEN
        && text
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_')
        && URL_SAFE_NO_PAD
            .decode(text)
            .is_ok_and(|bytes| bytes.len() == 32 && URL_SAFE_NO_PAD.encode(&bytes) == text)
}

/// The `hello` frame answering a challenge, or `None` when the challenge must not be answered: its `relay` is not
/// `dialled` exactly, or its nonce is not of the contract's form.
pub fn answer_challenge(key: &SigningKey, worker_id: &str, dialled: &str, relay: &str, nonce: &str) -> Option<String> {
    if relay != dialled || !is_nonce(nonce) || !is_lowercase_uuid(worker_id) {
        return None;
    }
    let signature = key.sign(&challenge_message(relay, worker_id, nonce));
    Some(serde_json::json!({"t": "hello", "sig": URL_SAFE_NO_PAD.encode(signature.to_bytes())}).to_string())
}

// ---------------------------------------------------------------------------------------------------------------
// Frames

/// A frame from the relay, read and checked (section 5).
#[derive(Clone, PartialEq)]
pub enum Inbound {
    Challenge {
        nonce: String,
        relay: String,
    },
    JobOpen {
        job: String,
        lease: String,
        req: Map<String, Value>,
    },
    Cancel {
        job: String,
    },
    Ping,
    /// The relay's error code when it is one of the contract's; `None` for any other (never shown: it is the relay's
    /// text).
    Error(Option<ErrorCode>),
}

/// Never shows `req`: it holds a prompt.
impl std::fmt::Debug for Inbound {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Challenge { .. } => f.write_str("Challenge"),
            Self::JobOpen { job, .. } => f
                .debug_struct("JobOpen")
                .field("job", job)
                .field("req", &"<withheld>")
                .finish_non_exhaustive(),
            Self::Cancel { job } => f.debug_struct("Cancel").field("job", job).finish(),
            Self::Ping => f.write_str("Ping"),
            Self::Error(code) => f.debug_tuple("Error").field(code).finish(),
        }
    }
}

/// The error codes of section 5.8.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ErrorCode {
    BadFrame,
    BadHello,
    Duplicate,
    Revoked,
    Shutdown,
}

impl ErrorCode {
    pub fn as_str(self) -> &'static str {
        match self {
            Self::BadFrame => "bad_frame",
            Self::BadHello => "bad_hello",
            Self::Duplicate => "duplicate",
            Self::Revoked => "revoked",
            Self::Shutdown => "shutdown",
        }
    }

    fn of(text: &str) -> Option<Self> {
        Some(match text {
            "bad_frame" => Self::BadFrame,
            "bad_hello" => Self::BadHello,
            "duplicate" => Self::Duplicate,
            "revoked" => Self::Revoked,
            "shutdown" => Self::Shutdown,
            _ => return None,
        })
    }
}

/// A frame from the relay that is not understood (section 5.1): the worker answers `error` `bad_frame` and closes.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct BadFrame(pub &'static str);

/// A lease id the worker takes: 1 to 128 characters of `A-Z a-z 0-9 . _ : -`. It is the relay's text, held to a form
/// that cannot carry anything else; the worker checks it and does not keep or log it.
pub fn is_lease_id(text: &str) -> bool {
    !text.is_empty()
        && text.len() <= MAX_LEASE_ID
        && text
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'.' | b'_' | b':' | b'-'))
}

/// Read one text message from the relay.
pub fn parse_inbound(text: &str) -> Result<Inbound, BadFrame> {
    let value: Value = serde_json::from_str(text).map_err(|_| BadFrame("not JSON"))?;
    let Value::Object(mut object) = value else {
        return Err(BadFrame("not a JSON object"));
    };
    let kind = match object.get("t") {
        Some(Value::String(kind)) => kind.clone(),
        _ => return Err(BadFrame("no t")),
    };
    if text.len() > MAX_FRAME && kind != "job_open" {
        return Err(BadFrame("over 1 MiB and not a job_open"));
    }
    let mut string = |name: &str| match object.remove(name) {
        Some(Value::String(text)) => Ok(text),
        _ => Err(BadFrame("a field is missing or out of its form")),
    };
    Ok(match kind.as_str() {
        "challenge" => Inbound::Challenge {
            nonce: string("nonce")?,
            relay: string("relay")?,
        },
        "job_open" => {
            let job = string("job")?;
            let lease = string("lease")?;
            if !is_lowercase_uuid(&job) || !is_lease_id(&lease) {
                return Err(BadFrame("a field is missing or out of its form"));
            }
            let Some(Value::Object(req)) = object.remove("req") else {
                return Err(BadFrame("a field is missing or out of its form"));
            };
            Inbound::JobOpen { job, lease, req }
        }
        "cancel" => {
            let job = string("job")?;
            if !is_lowercase_uuid(&job) {
                return Err(BadFrame("a field is missing or out of its form"));
            }
            Inbound::Cancel { job }
        }
        "ping" => Inbound::Ping,
        // A code the worker does not know is an error without a reason (section 5.8); no code, or one that is not a
        // string, is a field missing or out of its form (section 5.1).
        "error" => Inbound::Error(ErrorCode::of(&string("code")?)),
        "hello" | "ready" | "chunk" | "job_close" | "drain" | "pong" => {
            return Err(BadFrame("a frame only a worker sends"));
        }
        _ => return Err(BadFrame("an unknown t")),
    })
}

/// A frame to send, measured: never over `MAX_FRAME`.
#[derive(Clone, PartialEq, Eq)]
pub struct Outbound(String);

/// Shows the frame's size only: a `chunk` holds a piece of an answer.
impl std::fmt::Debug for Outbound {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "Outbound({} bytes)", self.0.len())
    }
}

/// A frame that would be over `MAX_FRAME`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct TooLarge;

impl Outbound {
    fn of(value: &Value) -> Result<Self, TooLarge> {
        let text = value.to_string();
        if text.len() > MAX_FRAME {
            return Err(TooLarge);
        }
        Ok(Self(text))
    }

    /// Frames whose size is fixed small.
    fn small(value: &Value) -> Self {
        Self(value.to_string())
    }

    pub fn as_str(&self) -> &str {
        &self.0
    }

    pub fn ready(info: &ReadyInfo) -> Self {
        Self::small(&serde_json::json!({"t": "ready", "model": info.model, "slots": info.slots, "ctx": info.ctx}))
    }

    pub fn chunk(job: &str, sse: &str) -> Result<Self, TooLarge> {
        Self::of(&serde_json::json!({"t": "chunk", "job": job, "sse": sse}))
    }

    pub fn job_close(job: &str, status: JobStatus, usage: Usage) -> Self {
        Self::small(&serde_json::json!({
            "t": "job_close",
            "job": job,
            "status": status.as_str(),
            "usage": {"prompt": usage.prompt, "completion": usage.completion},
        }))
    }

    pub fn drain() -> Self {
        Self::small(&serde_json::json!({"t": "drain"}))
    }

    pub fn pong() -> Self {
        Self::small(&serde_json::json!({"t": "pong"}))
    }

    pub fn bad_frame() -> Self {
        Self::small(&serde_json::json!({"t": "error", "code": "bad_frame"}))
    }

    fn hello(text: String) -> Self {
        Self(text)
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The log

/// How many lines wait for the writer at most; past that, a line is dropped and counted.
pub const LOG_QUEUE: usize = 1024;

/// Where the worker's lines go: one line each, written by the `run` command to its standard error on a thread of its
/// own (`LogLines`). Only the worker's own words reach it (see the module). Writing a line never waits: when the queue
/// is full (a standard error that nobody reads blocks its writer), the line is dropped and counted, so that the
/// relay connection, its `pong` and its timers never wait on the log.
#[derive(Debug, Clone)]
pub struct Log {
    sender: mpsc::Sender<String>,
    dropped: Arc<std::sync::atomic::AtomicU64>,
}

/// The other end of a `Log`: the lines, in order, for the thread that writes them.
#[derive(Debug)]
pub struct LogLines {
    receiver: mpsc::Receiver<String>,
    dropped: Arc<std::sync::atomic::AtomicU64>,
}

impl Log {
    pub fn new() -> (Self, LogLines) {
        Self::with_queue(LOG_QUEUE)
    }

    /// A log whose queue holds `queue` lines (at least one).
    pub fn with_queue(queue: usize) -> (Self, LogLines) {
        let (sender, receiver) = mpsc::channel(queue.max(1));
        let dropped = Arc::new(std::sync::atomic::AtomicU64::new(0));
        (
            Self {
                sender,
                dropped: Arc::clone(&dropped),
            },
            LogLines { receiver, dropped },
        )
    }

    pub fn line(&self, text: impl Into<String>) {
        if let Err(mpsc::error::TrySendError::Full(_)) = self.sender.try_send(text.into()) {
            self.dropped.fetch_add(1, Ordering::Relaxed);
        }
    }
}

impl LogLines {
    /// The next line, waiting for one; `None` once every `Log` is gone and the queue is empty. Not to be called on a
    /// thread that runs the relay connection's runtime.
    pub fn next_blocking(&mut self) -> Option<String> {
        self.receiver.blocking_recv()
    }

    /// The next line if one waits.
    pub fn try_next(&mut self) -> Option<String> {
        self.receiver.try_recv().ok()
    }

    /// How many lines were dropped since the last call.
    pub fn take_dropped(&self) -> u64 {
        self.dropped.swap(0, Ordering::Relaxed)
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Connecting

/// Everything a connection needs.
pub struct Context {
    pub dial: Dial,
    pub worker_id: String,
    pub key: SigningKey,
    pub engine: Arc<Engine>,
    pub timing: Timing,
    pub log: Log,
    /// Set by SIGTERM and SIGINT (or a test); the worker stops when it is.
    pub stop: Arc<AtomicBool>,
}

/// How the relay connection ended for good.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Ended {
    /// The stop flag was set.
    Stopped,
    /// The owner asked for a drain, and it is done.
    Drained,
    /// The relay said `revoked`.
    Revoked,
}

/// Why one attempt or connection ended, for the next wait.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Lost {
    /// `401` on the upgrade.
    Refused,
    /// Anything else; the words say what, and `up` how long the connection had been up.
    Other { why: &'static str, up: Duration },
}

/// Connect, work and connect again until the stop flag is set, the owner's drain is done, or the relay says the
/// worker is revoked.
pub async fn serve(context: &Context) -> Ended {
    let mut failures: u32 = 0;
    let mut refused_said = false;
    loop {
        if context.stop.load(Ordering::Relaxed) {
            return Ended::Stopped;
        }
        // Connecting, and waiting for the challenge, end at once when the worker is stopped.
        let connected = tokio::select! {
            connected = connect(context) => connected,
            () = stopped(&context.stop) => return Ended::Stopped,
        };
        let lost = match connected {
            Ok(socket) => {
                refused_said = false;
                match session(context, socket).await {
                    Ok(ended) => return ended,
                    Err(lost) => lost,
                }
            }
            Err(lost) => lost,
        };
        let wait = match lost {
            Lost::Refused => {
                if !refused_said {
                    context.log.line(
                        "relay: this worker's identity was refused (revoked in the panel, or this computer's clock \
                         is far off); asking again every 5 minutes",
                    );
                    refused_said = true;
                }
                context.timing.refused_wait
            }
            Lost::Other { why, up } => {
                if up >= context.timing.stable {
                    failures = 0;
                }
                let wait = context.timing.reconnect_wait(failures);
                failures = failures.saturating_add(1);
                context
                    .log
                    .line(format!("relay: {why}; connecting again in {:.1} s", wait.as_secs_f64()));
                wait
            }
        };
        if wait_or_stop(&context.stop, wait).await {
            return Ended::Stopped;
        }
    }
}

/// Resolves once the stop flag is set (looked at every 100 ms).
async fn stopped(stop: &AtomicBool) {
    while !stop.load(Ordering::Relaxed) {
        tokio::time::sleep(Duration::from_millis(100)).await;
    }
}

/// Wait `wait`, looking at the stop flag every 100 ms; whether it was set.
async fn wait_or_stop(stop: &AtomicBool, wait: Duration) -> bool {
    let until = tokio::time::Instant::now() + wait;
    loop {
        if stop.load(Ordering::Relaxed) {
            return true;
        }
        let now = tokio::time::Instant::now();
        if now >= until {
            return false;
        }
        tokio::time::sleep((until - now).min(Duration::from_millis(100))).await;
    }
}

/// A stream the WebSocket runs over: plain TCP (tests) or TLS.
trait Io: AsyncRead + AsyncWrite + Unpin + Send {}
impl<T: AsyncRead + AsyncWrite + Unpin + Send> Io for T {}

type Socket = WebSocketStream<Box<dyn Io>>;

/// The TLS client: the ring provider, chosen here, and the compiled-in Mozilla roots.
fn tls_connector() -> Result<tokio_rustls::TlsConnector, &'static str> {
    use tokio_rustls::rustls;
    let mut roots = rustls::RootCertStore::empty();
    roots.extend(webpki_roots::TLS_SERVER_ROOTS.iter().cloned());
    // rustls 0.23.48 marks the ring provider deprecated because it has no post-quantum key exchange; the alternative
    // is aws-lc, which this build keeps out: ring, as the pairing client has.
    #[allow(deprecated)]
    let provider = rustls::crypto::ring::default_provider();
    let config = rustls::ClientConfig::builder_with_provider(Arc::new(provider))
        .with_safe_default_protocol_versions()
        .map_err(|_| "TLS cannot be set up")?
        .with_root_certificates(roots)
        .with_no_client_auth();
    Ok(tokio_rustls::TlsConnector::from(Arc::new(config)))
}

fn websocket_config() -> WebSocketConfig {
    WebSocketConfig::default()
        .max_message_size(Some(MAX_FROM_RELAY))
        .max_frame_size(Some(MAX_FROM_RELAY))
}

/// One signed connect request, with its upgrade, within `connect_timeout`.
async fn connect(context: &Context) -> Result<Socket, Lost> {
    let lost = |why| Lost::Other {
        why,
        up: Duration::ZERO,
    };
    match tokio::time::timeout(context.timing.connect_timeout, connect_inner(context)).await {
        Ok(result) => result,
        Err(_) => Err(lost("the relay did not answer in time")),
    }
}

async fn connect_inner(context: &Context) -> Result<Socket, Lost> {
    let lost = |why| Lost::Other {
        why,
        up: Duration::ZERO,
    };
    let dial = &context.dial;
    // A clock that gives no ten-digit timestamp is refused by the relay anyway; nothing is sent.
    let timestamp = signing::timestamp_now().ok_or(lost("this computer's clock gives no usable time"))?;
    let signed =
        sign_connect(&context.key, &context.worker_id, &timestamp).ok_or(lost("the request cannot be signed"))?;
    let mut request = dial
        .url()
        .into_client_request()
        .map_err(|_| lost("the relay's address cannot be used"))?;
    let headers = request.headers_mut();
    let principal = principal(&context.worker_id);
    for (name, value) in [
        ("x-vt-principal", principal.as_str()),
        ("x-vt-key-id", keystore::KEY_ID),
        ("x-vt-timestamp", signed.timestamp.as_str()),
        ("x-vt-signature", signed.signature.as_str()),
    ] {
        let value = HeaderValue::from_str(value).map_err(|_| lost("the request cannot be signed"))?;
        headers.insert(name, value);
    }
    let tcp = tokio::net::TcpStream::connect((dial.host.as_str(), dial.port))
        .await
        .map_err(|e| lost(io_words(&e)))?;
    let _ = tcp.set_nodelay(true);
    let stream: Box<dyn Io> = if dial.secure {
        let connector = tls_connector().map_err(lost)?;
        let name = tokio_rustls::rustls::pki_types::ServerName::try_from(dial.host.clone())
            .map_err(|_| lost("the relay's host name cannot be verified"))?;
        Box::new(
            connector
                .connect(name, tcp)
                .await
                .map_err(|_| lost("TLS with the relay failed (its certificate, or the connection)"))?,
        )
    } else {
        Box::new(tcp)
    };
    match tokio_tungstenite::client_async_with_config(request, stream, Some(websocket_config())).await {
        Ok((socket, _response)) => Ok(socket),
        // Any answer but 101: never followed, and its body never read or shown.
        Err(WsError::Http(response)) if response.status().as_u16() == 401 => Err(Lost::Refused),
        Err(WsError::Http(_)) => Err(lost("the relay answered the upgrade with another status")),
        Err(_) => Err(lost("the upgrade to the relay failed")),
    }
}

fn io_words(error: &io::Error) -> &'static str {
    match error.kind() {
        io::ErrorKind::ConnectionRefused => "the relay refused the connection",
        io::ErrorKind::TimedOut => "connecting to the relay timed out",
        io::ErrorKind::NotFound => "the relay's host name was not found",
        _ => "the relay could not be reached",
    }
}

// ---------------------------------------------------------------------------------------------------------------
// A connection

/// The job open on this connection.
struct OpenJob {
    id: String,
    task: tokio::task::JoinHandle<()>,
    opened: Instant,
}

/// What the session does after an event.
enum Next {
    Continue,
    End(Result<Ended, Lost>),
}

struct Session<'a> {
    context: &'a Context,
    socket: Socket,
    began: Instant,
    heard: Instant,
    job: Option<OpenJob>,
    events: mpsc::Sender<JobEvent>,
    /// The last `ready` sent on this connection (with `slots` 0 while no work is taken).
    advertised: Option<ReadyInfo>,
    /// `drain` was sent.
    draining: Option<Drain>,
    /// The job ids used on this connection, the latest `USED_IDS_KEPT`: none is taken twice.
    used: UsedIds,
    /// An `error` frame was sent: nothing more goes on this connection (section 5.8).
    errored: bool,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Drain {
    /// The owner asked for it: the worker stops once the open job ended.
    Owner,
    /// The owner withdrew it (`drain --off`) after the relay was told: the worker connects again once the open job
    /// ended.
    Withdrawn,
}

/// How many job ids of a connection are remembered (the contract: at least 1024).
pub const USED_IDS_KEPT: usize = 1024;

/// The latest job ids used on a connection.
#[derive(Debug, Default)]
pub struct UsedIds {
    order: std::collections::VecDeque<String>,
    set: std::collections::HashSet<String>,
}

impl UsedIds {
    /// Record `id`; `false` when it was already used (among the latest `USED_IDS_KEPT`).
    pub fn first_use(&mut self, id: &str) -> bool {
        if self.set.contains(id) {
            return false;
        }
        if self.order.len() >= USED_IDS_KEPT
            && let Some(oldest) = self.order.pop_front()
        {
            self.set.remove(&oldest);
        }
        self.order.push_back(id.to_owned());
        self.set.insert(id.to_owned());
        true
    }
}

async fn session(context: &Context, socket: Socket) -> Result<Ended, Lost> {
    let (events, mut received) = mpsc::channel(32);
    let now = Instant::now();
    let mut session = Session {
        context,
        socket,
        began: now,
        heard: now,
        job: None,
        events,
        advertised: None,
        draining: None,
        used: UsedIds::default(),
        errored: false,
    };
    if let Next::End(end) = session.challenge().await {
        return end;
    }
    context.log.line("relay: connected");
    let mut tick = tokio::time::interval(context.timing.tick);
    tick.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Delay);
    let result = loop {
        let next = tokio::select! {
            message = session.socket.next() => session.received(message).await,
            event = received.recv() => match event {
                Some(event) => session.job_event(event).await,
                None => Next::Continue,
            },
            _ = tick.tick() => session.tick().await,
        };
        if let Next::End(end) = next {
            break end;
        }
    };
    session.end_job_on_close().await;
    let _ = tokio::time::timeout(Duration::from_secs(2), session.socket.close(None)).await;
    result
}

impl Session<'_> {
    fn lost(&self, why: &'static str) -> Next {
        Next::End(Err(Lost::Other {
            why,
            up: self.began.elapsed(),
        }))
    }

    async fn send(&mut self, frame: Outbound) -> Result<(), ()> {
        match tokio::time::timeout(
            self.context.timing.send_timeout,
            self.socket.send(Message::text(frame.0)),
        )
        .await
        {
            Ok(Ok(())) => Ok(()),
            _ => Err(()),
        }
    }

    /// Send, or end the connection as lost.
    async fn send_or_lost(&mut self, frame: Outbound) -> Next {
        match self.send(frame).await {
            Ok(()) => Next::Continue,
            Err(()) => self.lost("a frame could not be sent to the relay"),
        }
    }

    async fn bad_frame(&mut self, why: &'static str) -> Next {
        self.context
            .log
            .line(format!("relay: a frame was not understood ({why}); closing"));
        let _ = self.send(Outbound::bad_frame()).await;
        // Nothing more after an `error` frame, not even the open job's `job_close` (section 5.8).
        self.errored = true;
        self.lost("a frame from the relay was not understood")
    }

    /// The challenge, answered with `hello`, or the end of the connection.
    async fn challenge(&mut self) -> Next {
        let waited = tokio::select! {
            waited = tokio::time::timeout(self.context.timing.challenge_wait, self.socket.next()) => waited,
            () = stopped(&self.context.stop) => return Next::End(Ok(Ended::Stopped)),
        };
        let first = match waited {
            Ok(Some(Ok(Message::Text(text)))) => text,
            Ok(Some(Ok(_))) => return self.lost("the relay's first frame was not a challenge"),
            Ok(_) => return self.lost("the relay closed the connection before its challenge"),
            Err(_) => return self.lost("the relay sent no challenge"),
        };
        self.heard = Instant::now();
        let (nonce, relay) = match parse_inbound(first.as_str()) {
            Ok(Inbound::Challenge { nonce, relay }) => (nonce, relay),
            Ok(Inbound::Error(code)) => return self.relay_error(code),
            // Not answered: a frame that is not a challenge, or one the worker cannot read.
            _ => return self.lost("the relay's first frame was not a challenge"),
        };
        let Some(hello) = answer_challenge(
            &self.context.key,
            &self.context.worker_id,
            &self.context.dial.host,
            &relay,
            &nonce,
        ) else {
            // Closed without answering (section 4.4).
            return self.lost("the relay's challenge was not for this relay, or not of its form; not answered");
        };
        self.send_or_lost(Outbound::hello(hello)).await
    }

    fn relay_error(&self, code: Option<ErrorCode>) -> Next {
        match code {
            Some(ErrorCode::Revoked) => {
                self.context
                    .log
                    .line("relay: the relay says this worker is revoked; stopping");
                Next::End(Ok(Ended::Revoked))
            }
            Some(ErrorCode::Duplicate) => self.lost("the relay already holds a connection of this worker (duplicate)"),
            Some(ErrorCode::Shutdown) => self.lost("the relay is stopping or could not read this worker's status"),
            Some(ErrorCode::BadHello) => self.lost("the relay did not take this worker's hello"),
            Some(ErrorCode::BadFrame) => self.lost("the relay did not understand a frame of this worker"),
            None => self.lost("the relay ended the connection with an error"),
        }
    }

    async fn received(&mut self, message: Option<Result<Message, WsError>>) -> Next {
        let text = match message {
            Some(Ok(Message::Text(text))) => text,
            Some(Ok(Message::Ping(_) | Message::Pong(_))) => {
                self.heard = Instant::now();
                return Next::Continue;
            }
            Some(Ok(Message::Binary(_))) => return self.bad_frame("a binary message").await,
            Some(Ok(Message::Close(_))) | None => return self.lost("the relay closed the connection"),
            Some(Ok(Message::Frame(_))) => return Next::Continue,
            Some(Err(WsError::Capacity(_))) => {
                return self.lost("the relay sent a message over 4 MiB; the connection was closed");
            }
            Some(Err(_)) => return self.lost("the connection to the relay broke"),
        };
        self.heard = Instant::now();
        let inbound = match parse_inbound(text.as_str()) {
            Ok(inbound) => inbound,
            Err(BadFrame(why)) => return self.bad_frame(why).await,
        };
        drop(text);
        match inbound {
            Inbound::Ping => self.send_or_lost(Outbound::pong()).await,
            Inbound::Challenge { .. } => self.bad_frame("a second challenge").await,
            Inbound::Error(code) => self.relay_error(code),
            Inbound::Cancel { job } => self.cancel(&job).await,
            // The lease id is checked for its form and not kept: the log holds a job's id, duration, token counts
            // and status only (section 8).
            Inbound::JobOpen { job, lease: _, req } => self.open(job, req).await,
        }
    }

    async fn open(&mut self, job: String, req: Map<String, Value>) -> Next {
        if !self.used.first_use(&job) {
            // An id is never used twice on a connection (section 5.1).
            return self.bad_frame("a job_open for a job id already used").await;
        }
        let refusal = if self.job.is_some() {
            Some("a job is already open (slots 1)")
        } else if self.draining.is_some() {
            Some("the worker is draining")
        } else if req.get("stream") != Some(&Value::Bool(true)) {
            Some("the request does not ask for a stream")
        } else {
            None
        };
        if let Some(why) = refusal {
            self.context.log.line(format!("job {job}: refused: {why}"));
            return self
                .send_or_lost(Outbound::job_close(&job, JobStatus::Refused, Usage::default()))
                .await;
        }
        self.context.log.line(format!("job {job}: opened"));
        // Until its job_close, the model it runs on is not unloaded for a list that expired or no longer names it.
        self.context.engine.set_job_open(true);
        let task = tokio::spawn(jobs::run(
            job.clone(),
            req,
            Arc::clone(&self.context.engine),
            self.context.timing.job_stall,
            self.events.clone(),
        ));
        self.job = Some(OpenJob {
            id: job,
            task,
            opened: Instant::now(),
        });
        Next::Continue
    }

    async fn cancel(&mut self, job: &str) -> Next {
        let Some(open) = self.job.take_if(|open| open.id == job) else {
            // A job this worker does not hold open: ignored (section 5.1).
            return Next::Continue;
        };
        // Dropping the task drops the request to the model process at once, which closes its connection.
        open.task.abort();
        let _ = open.task.await;
        self.context.engine.set_job_open(false);
        self.context.log.line(format!(
            "job {}: cancelled after {:.3} s",
            open.id,
            open.opened.elapsed().as_secs_f64()
        ));
        match self
            .send(Outbound::job_close(&open.id, JobStatus::Cancelled, Usage::default()))
            .await
        {
            Ok(()) => self.after_job().await,
            Err(()) => self.lost("a frame could not be sent to the relay"),
        }
    }

    async fn job_event(&mut self, event: JobEvent) -> Next {
        match event {
            JobEvent::Chunk { job, frame } => {
                if self.job.as_ref().is_some_and(|open| open.id == job) {
                    return self.send_or_lost(frame).await;
                }
                Next::Continue
            }
            JobEvent::Done { job, outcome } => {
                let Some(open) = self.job.take_if(|open| open.id == job) else {
                    return Next::Continue;
                };
                self.context.engine.set_job_open(false);
                self.context.log.line(format!(
                    "job {}: {} after {:.3} s, prompt {} completion {} tokens{}",
                    open.id,
                    outcome.status.as_str(),
                    open.opened.elapsed().as_secs_f64(),
                    outcome.usage.prompt,
                    outcome.usage.completion,
                    outcome
                        .why
                        .as_deref()
                        .map(|why| format!(" ({why})"))
                        .unwrap_or_default(),
                ));
                match self
                    .send(Outbound::job_close(&open.id, outcome.status, outcome.usage))
                    .await
                {
                    Ok(()) => self.after_job().await,
                    Err(()) => self.lost("a frame could not be sent to the relay"),
                }
            }
        }
    }

    /// After a job ended: a drain with no job open closes the connection.
    async fn after_job(&mut self) -> Next {
        if self.draining == Some(Drain::Owner) && self.job.is_none() {
            // The marker is looked at once more: a `drain --off` since the last tick still means connect again.
            let engine = Arc::clone(&self.context.engine);
            let control = tokio::task::spawn_blocking(move || engine.control()).await;
            if !matches!(control, Ok(Some(Mode::Drain))) {
                self.context
                    .log
                    .line("relay: drain withdrawn; connecting again once the open job has ended");
                self.draining = Some(Drain::Withdrawn);
            }
        }
        match self.draining {
            Some(Drain::Owner) if self.job.is_none() => {
                self.context.log.line("relay: drained; stopping");
                Next::End(Ok(Ended::Drained))
            }
            Some(Drain::Withdrawn) if self.job.is_none() => self.lost("this connection was drained"),
            _ => Next::Continue,
        }
    }

    async fn tick(&mut self) -> Next {
        if self.heard.elapsed() >= self.context.timing.silence {
            return self.lost("nothing came from the relay for 60 s");
        }
        if self.context.stop.load(Ordering::Relaxed) {
            return Next::End(Ok(Ended::Stopped));
        }
        let engine = Arc::clone(&self.context.engine);
        let Ok((control, offer)) = tokio::task::spawn_blocking(move || (engine.control(), engine.offer())).await else {
            return Next::Continue;
        };
        if self.draining == Some(Drain::Owner) && control != Some(Mode::Drain) {
            // `drain --off` before the drain was done: the relay was told already, so this connection ends after the
            // open job all the same, and the worker connects again rather than stopping.
            self.context
                .log
                .line("relay: drain withdrawn; connecting again once the open job has ended");
            self.draining = Some(Drain::Withdrawn);
            return self.after_job().await;
        }
        if control == Some(Mode::Drain) && self.draining != Some(Drain::Owner) {
            self.context.log.line("relay: drain asked; sending drain");
            let told = self.draining.is_some();
            self.draining = Some(Drain::Owner);
            if !told && self.send(Outbound::drain()).await.is_err() {
                return self.lost("a frame could not be sent to the relay");
            }
            return self.after_job().await;
        }
        if self.draining.is_some() {
            return Next::Continue;
        }
        // What `ready` should say now: the model's own while it can work and is not paused; otherwise `slots` 0 with
        // the last `ready`'s model and context, even when another model has been loaded since; paused with the model
        // loaded and no `ready` yet on the connection, `slots` 0 with that model and context (so that a worker paused
        // when it connects shows as paused); and nothing at all before a first `ready` otherwise (section 5.3).
        let (want, why) = match offer {
            Offer::Ready(info) if control != Some(Mode::Pause) => (Some(info), None),
            Offer::Ready(info) => (
                Some(no_slots(self.advertised.as_ref().unwrap_or(&info))),
                Some("paused".to_owned()),
            ),
            Offer::NotReady(why) => (self.advertised.as_ref().map(no_slots), Some(why)),
        };
        let Some(want) = want else {
            return Next::Continue;
        };
        if self.advertised.as_ref() == Some(&want) {
            return Next::Continue;
        }
        match why {
            Some(why) => self
                .context
                .log
                .line(format!("relay: ready with slots 0: taking no work ({why})")),
            None => self.context.log.line(format!(
                "relay: ready: model {} slots {} ctx {}",
                want.model, want.slots, want.ctx
            )),
        }
        let frame = Outbound::ready(&want);
        self.advertised = Some(want);
        self.send_or_lost(frame).await
    }

    /// The connection is ending with a job open: the job is stopped, and `job_close` with `error` is sent if the
    /// connection still takes it.
    async fn end_job_on_close(&mut self) {
        let Some(open) = self.job.take() else {
            return;
        };
        open.task.abort();
        let _ = open.task.await;
        self.context.engine.set_job_open(false);
        self.context.log.line(format!(
            "job {}: error after {:.3} s (the connection ended)",
            open.id,
            open.opened.elapsed().as_secs_f64()
        ));
        if !self.errored {
            let _ = self
                .send(Outbound::job_close(&open.id, JobStatus::Error, Usage::default()))
                .await;
        }
    }
}

/// `ready` with `slots` 0: the model and context of `last`, and no work taken.
fn no_slots(last: &ReadyInfo) -> ReadyInfo {
    ReadyInfo {
        slots: 0,
        ..last.clone()
    }
}

#[cfg(test)]
#[allow(clippy::unwrap_used, clippy::expect_used, clippy::panic, clippy::indexing_slicing)]
mod tests {
    use super::*;

    #[test]
    fn a_full_log_drops_and_counts_lines_and_never_waits() {
        let (log, mut lines) = Log::with_queue(3);
        for n in 0..8 {
            log.line(format!("line {n}"));
        }
        assert_eq!(lines.take_dropped(), 5);
        assert_eq!(lines.take_dropped(), 0);
        let kept: Vec<String> = std::iter::from_fn(|| lines.try_next()).collect();
        assert_eq!(kept, ["line 0", "line 1", "line 2"]);
        log.line("after");
        drop(log);
        assert_eq!(lines.next_blocking().as_deref(), Some("after"));
        assert_eq!(lines.next_blocking(), None);
    }

    fn vector_key() -> SigningKey {
        SigningKey::from_bytes(&core::array::from_fn(|i| i as u8))
    }

    fn vectors() -> Value {
        serde_json::from_str(include_str!("../../spec/vectors/worker-signing.json")).unwrap_or_default()
    }

    #[test]
    fn the_connect_request_is_the_published_vector() {
        let all = vectors();
        let vector = &all["workerConnect"];
        let id = "00000000-0000-4000-8000-000000000002";
        assert_eq!(vector["principal"], principal(id));
        assert_eq!(vector["path"], CONNECT_PATH);
        assert_eq!(vector["method"], "GET");
        let message = signing::request_message(&principal(id), "GET", CONNECT_PATH, "1792749600", b"");
        assert_eq!(vector["messageHex"], crate::fsutil::hex(&message));
        let signed = sign_connect(&vector_key(), id, "1792749600");
        assert_eq!(
            signed.map(|s| s.signature),
            vector["signature"].as_str().map(str::to_owned)
        );
    }

    #[test]
    fn the_challenge_is_answered_as_the_published_vector() {
        let all = vectors();
        let vector = &all["challenge"];
        let (relay, id, nonce) = (
            vector["relay"].as_str().unwrap_or_default(),
            vector["workerId"].as_str().unwrap_or_default(),
            vector["nonce"].as_str().unwrap_or_default(),
        );
        assert_eq!(
            vector["messageHex"],
            crate::fsutil::hex(&challenge_message(relay, id, nonce))
        );
        let frame = vector["challengeFrame"].as_str().unwrap_or_default();
        assert_eq!(
            parse_inbound(frame),
            Ok(Inbound::Challenge {
                nonce: nonce.to_owned(),
                relay: relay.to_owned()
            })
        );
        let hello = answer_challenge(&vector_key(), id, "relay.example", relay, nonce).unwrap_or_default();
        let hello: Value = serde_json::from_str(&hello).unwrap_or_default();
        let expected: Value =
            serde_json::from_str(vector["helloFrame"].as_str().unwrap_or_default()).unwrap_or_default();
        assert_eq!(hello, expected);
        assert_eq!(hello["sig"], vector["signature"]);
    }

    #[test]
    fn a_challenge_for_another_relay_or_of_another_form_is_not_answered() {
        let key = vector_key();
        let id = "00000000-0000-4000-8000-000000000002";
        let nonce = "YGFiY2RlZmdoaWprbG1ub3BxcnN0dXZ3eHl6e3x9fn8";
        assert!(answer_challenge(&key, id, "relay.example", "relay.example", nonce).is_some());
        for (dialled, relay) in [
            ("relay.example", "other.example"),
            ("relay.example", "RELAY.example"),
            ("relay.example", "relay.example."),
            ("relay.example", "relay.example:443"),
            ("relay.example", "relay.example\nx"),
            ("relay.example", ""),
        ] {
            assert!(answer_challenge(&key, id, dialled, relay, nonce).is_none(), "{relay:?}");
        }
        let mut not_canonical = nonce.to_owned();
        not_canonical.pop();
        not_canonical.push('9'); // the low bits of the last character are not zero
        for bad in [
            "",
            &nonce[..42],
            &format!("{nonce}A"),
            &format!("{}=", &nonce[..42]),
            &nonce.replace('Y', "+"),
            &format!("{}\n", &nonce[..42]),
            &not_canonical,
        ] {
            assert!(!is_nonce(bad), "{bad:?}");
            assert!(answer_challenge(&key, id, "relay.example", "relay.example", bad).is_none());
        }
        assert!(is_nonce(nonce));
    }

    #[test]
    fn the_relay_address_is_wss_unless_loopback_ws_is_allowed() {
        let dial = Dial::of("wss://relay.example", false);
        assert_eq!(
            dial.as_ref().map(|d| (d.secure, d.host.as_str(), d.port, d.url())),
            Ok((
                true,
                "relay.example",
                443,
                "wss://relay.example/v1/worker/connect".to_owned()
            ))
        );
        assert_eq!(Dial::of("wss://relay.example:443", false).map(|d| d.port), Ok(443));
        // Port 443 only (section 4.1); other ports only for plain ws on this machine under the test switch.
        assert!(Dial::of("wss://relay.example:8443", true).is_err());
        assert_eq!(Dial::of("ws://127.0.0.1:9000", true).map(|d| d.port), Ok(9000));
        assert!(Dial::of("ws://127.0.0.1:9000", false).is_err());
        assert_eq!(
            Dial::of("ws://[::1]:9000", true).map(|d| (d.host.clone(), d.url())),
            Ok(("::1".to_owned(), "ws://[::1]:9000/v1/worker/connect".to_owned()))
        );
        for refused in [
            "ws://relay.example",
            "ws://10.0.0.1:9",
            "https://relay.example",
            "wss://relay.example/x",
            "wss://u@relay.example",
            "wss://Relay.example",
            "wss://relay.example:0",
            "wss://relay.example:x",
        ] {
            assert!(Dial::of(refused, true).is_err(), "{refused}");
        }
    }

    #[test]
    fn frames_from_the_relay_are_read_strictly() {
        let job = "00000000-0000-4000-8000-0000000000aa";
        assert_eq!(parse_inbound(r#"{"t":"ping"}"#), Ok(Inbound::Ping));
        assert_eq!(
            parse_inbound(&format!(r#"{{"t":"cancel","job":"{job}"}}"#)),
            Ok(Inbound::Cancel { job: job.to_owned() })
        );
        assert_eq!(
            parse_inbound(r#"{"t":"error","code":"revoked"}"#),
            Ok(Inbound::Error(Some(ErrorCode::Revoked)))
        );
        assert_eq!(
            parse_inbound(r#"{"t":"error","code":"what"}"#),
            Ok(Inbound::Error(None))
        );
        assert!(matches!(
            parse_inbound(&format!(
                r#"{{"t":"job_open","job":"{job}","lease":"l-1","req":{{"stream":true}}}}"#
            )),
            Ok(Inbound::JobOpen { .. })
        ));
        for bad in [
            "not json",
            "[]",
            r#"{"x":1}"#,
            r#"{"t":5}"#,
            r#"{"t":"what"}"#,
            r#"{"t":"hello","sig":"x"}"#,
            r#"{"t":"ready"}"#,
            r#"{"t":"pong"}"#,
            r#"{"t":"cancel"}"#,
            r#"{"t":"cancel","job":"NOT-A-UUID"}"#,
            &format!(r#"{{"t":"job_open","job":"{job}","lease":"l 1","req":{{}}}}"#),
            &format!(r#"{{"t":"job_open","job":"{job}","lease":"","req":{{}}}}"#),
            &format!(r#"{{"t":"job_open","job":"{job}","lease":"l","req":[]}}"#),
            &format!(r#"{{"t":"job_open","job":"{job}","lease":"l"}}"#),
            r#"{"t":"challenge","nonce":"x"}"#,
        ] {
            assert!(parse_inbound(bad).is_err(), "{bad}");
        }
        // Over 1 MiB: only a job_open.
        let padding = "x".repeat(MAX_FRAME);
        assert!(parse_inbound(&format!(r#"{{"t":"ping","pad":"{padding}"}}"#)).is_err());
        assert!(
            parse_inbound(&format!(
                r#"{{"t":"job_open","job":"{job}","lease":"l","req":{{"p":"{padding}"}}}}"#
            ))
            .is_ok()
        );
    }

    #[test]
    fn no_frame_sent_is_over_1_mib() {
        let job = "00000000-0000-4000-8000-0000000000aa";
        assert!(Outbound::chunk(job, &"x".repeat(MAX_FRAME - 100)).is_ok());
        assert_eq!(Outbound::chunk(job, &"x".repeat(MAX_FRAME)), Err(TooLarge));
        // Escaping counts: a line of quotes doubles in size.
        assert_eq!(Outbound::chunk(job, &"\"".repeat(MAX_FRAME / 2)), Err(TooLarge));
        assert_eq!(
            Outbound::job_close(
                job,
                JobStatus::Ok,
                Usage {
                    prompt: 3,
                    completion: 4
                }
            )
            .as_str(),
            format!(r#"{{"job":"{job}","status":"ok","t":"job_close","usage":{{"completion":4,"prompt":3}}}}"#)
        );
    }

    #[test]
    fn debug_never_shows_a_prompt_or_an_answer() {
        let job = "00000000-0000-4000-8000-0000000000aa";
        let inbound = parse_inbound(&format!(
            r#"{{"t":"job_open","job":"{job}","lease":"l","req":{{"messages":[{{"content":"promptmarker"}}]}}}}"#
        ))
        .unwrap();
        let shown = format!("{inbound:?} {inbound:#?}");
        assert!(!shown.contains("promptmarker") && shown.contains(job), "{shown}");
        let chunk = Outbound::chunk(job, "answermarker").unwrap();
        let event = JobEvent::Chunk {
            job: job.to_owned(),
            frame: chunk.clone(),
        };
        let shown = format!("{chunk:?} {event:?} {event:#?}");
        assert!(!shown.contains("answermarker") && shown.contains(job), "{shown}");
    }

    #[test]
    fn a_job_id_is_used_once_among_the_latest_1024() {
        let mut used = UsedIds::default();
        assert!(used.first_use("a"));
        assert!(!used.first_use("a"));
        for n in 0..USED_IDS_KEPT - 1 {
            assert!(used.first_use(&n.to_string()));
        }
        assert!(!used.first_use("a"));
        assert!(used.first_use("one more"));
        // Now `a` is older than the latest 1024.
        assert!(used.first_use("a"));
    }

    #[test]
    fn the_wait_doubles_from_10_s_to_5_min_with_at_most_a_quarter_added() {
        let timing = Timing::contract();
        for (failures, base) in [
            (0, 10),
            (1, 20),
            (2, 40),
            (3, 80),
            (4, 160),
            (5, 300),
            (6, 300),
            (40, 300),
        ] {
            let wait = timing.reconnect_wait(failures);
            let base = Duration::from_secs(base);
            assert!(wait >= base && wait <= base + base / 4, "{failures}: {wait:?}");
        }
    }
}
