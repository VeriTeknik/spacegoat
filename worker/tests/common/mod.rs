// SPDX-License-Identifier: AGPL-3.0-or-later
//! What the relay tests share: a paired worker's state directory with a model list taken, the model file in place and
//! the fake llama-server pinned (`examples/fake-llama-server.rs`); the worker run in this process or as its own
//! (`examples/test-worker.rs`); and a fake relay that checks every request and `hello` as the relay would.
#![allow(
    dead_code,
    clippy::unwrap_used,
    clippy::expect_used,
    clippy::panic,
    clippy::indexing_slicing
)]

use std::ffi::OsString;
use std::io::{self, Cursor, Write};
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::thread::JoinHandle;
use std::time::{Duration, SystemTime};

use base64::Engine as _;
use base64::engine::general_purpose::URL_SAFE_NO_PAD;
use ed25519_dalek::{Signature, Signer, SigningKey, VerifyingKey};
use futures_util::{SinkExt, StreamExt};
use serde_json::{Value, json};
use sha2::{Digest, Sha256};
use spacegoat_worker::budget::MemoryReader;
use spacegoat_worker::cli::{self, Options, RunSetup};
use spacegoat_worker::engine::ManagerTiming;
use spacegoat_worker::enroll::Pairing;
use spacegoat_worker::inference::{BIN_DIR, PLATFORMS, Pin, SERVER_FILE, current_platform};
use spacegoat_worker::keystore::FileKeyStore;
use spacegoat_worker::models::{Catalog, Model, ModelList, Settings, TrustRoot};
use spacegoat_worker::statedir::{CONFIG_FILE, ID_FILE, KEY_FILE, MODELS_DIR};
use spacegoat_worker::{config, consent, inference, relay, signing};
use tokio::net::{TcpListener, TcpStream};
use tokio_tungstenite::WebSocketStream;
use tokio_tungstenite::tungstenite::Message;
use tokio_tungstenite::tungstenite::handshake::server::{Request, Response};

pub const WORKER_ID: &str = "00000000-0000-4000-8000-0000000000c1";
/// No panel listens here: the worker keeps the list the setup took.
pub const NO_PANEL: &str = "http://127.0.0.1:1";
pub const GIB: u64 = 1024 * 1024 * 1024;

/// A private directory (0700) under the system temporary directory, removed on drop, with a short name: the model
/// process's socket lives in it.
pub struct TempDir(pub PathBuf);

impl TempDir {
    pub fn new() -> Self {
        let mut random = [0u8; 4];
        getrandom::fill(&mut random).unwrap();
        let name: String = random.iter().map(|b| format!("{b:02x}")).collect();
        let path = std::env::temp_dir().join(format!("sgr-{name}"));
        std::fs::create_dir(&path).unwrap();
        std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o700)).unwrap();
        Self(path)
    }
}

impl Drop for TempDir {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

pub fn sha256_hex(data: &[u8]) -> String {
    Sha256::digest(data).iter().map(|b| format!("{b:02x}")).collect()
}

/// An example cargo built for this test run, found from this test's own path. `cargo test --test <one>` does not
/// rebuild examples: after changing one, or the library an example runs, run `cargo build --examples` first.
pub fn example(name: &str) -> PathBuf {
    let test = std::env::current_exe().unwrap();
    test.ancestors()
        .skip(1)
        .map(|dir| dir.join("examples").join(name))
        .find(|path| path.is_file())
        .unwrap_or_else(|| panic!("examples/{name} was not built beside {}", test.display()))
}

/// The published test key `vector-key-1`, which signs the model lists here.
pub fn list_key() -> SigningKey {
    SigningKey::from_bytes(&core::array::from_fn(|i| i as u8))
}

/// A model list answer signed with `list_key`.
pub fn signed_list(seq: u64, expires: &str, models: Vec<Model>) -> Vec<u8> {
    let list = ModelList::new(seq, expires, models).unwrap();
    let signature = list_key().sign(&list.message());
    let canonical: Value = serde_json::from_str(&list.canonical_json()).unwrap();
    serde_json::to_vec(&json!({"list": canonical, "sig": URL_SAFE_NO_PAD.encode(signature.to_bytes())})).unwrap()
}

/// `SystemTime` as the list's `expires`.
pub fn expires_at(at: SystemTime) -> String {
    let millis = at.duration_since(SystemTime::UNIX_EPOCH).unwrap().as_millis() as i64;
    let (seconds, ms) = (millis.div_euclid(1000), millis.rem_euclid(1000));
    let days = seconds.div_euclid(86_400);
    let rest = seconds.rem_euclid(86_400);
    // Civil from days (Howard Hinnant's algorithm).
    let z = days + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z - era * 146_097;
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let day = doy - (153 * mp + 2) / 5 + 1;
    let month = if mp < 10 { mp + 3 } else { mp - 9 };
    let year = yoe + era * 400 + i64::from(month <= 2);
    format!(
        "{year:04}-{month:02}-{day:02}T{:02}:{:02}:{:02}.{ms:03}Z",
        rest / 3600,
        rest / 60 % 60,
        rest % 60
    )
}

/// A list that has not expired for years.
pub const FAR: &str = "2099-01-01T00:00:00.000Z";

pub struct Setup {
    pub _dir: TempDir,
    pub state: PathBuf,
    pub records: PathBuf,
    pub pin: Pin,
    pub pin_file: PathBuf,
    pub model: Model,
    pub key: SigningKey,
}

impl Setup {
    pub fn public_key(&self) -> VerifyingKey {
        self.key.verifying_key()
    }

    /// Every `request-<n>.json` the fake model process recorded, in order.
    pub fn requests(&self) -> Vec<Value> {
        let mut found: Vec<(u64, Value)> = std::fs::read_dir(&self.records)
            .unwrap()
            .filter_map(|entry| {
                let name = entry.ok()?.file_name().into_string().ok()?;
                let n = name.strip_prefix("request-")?.strip_suffix(".json")?.parse().ok()?;
                Some((
                    n,
                    serde_json::from_slice(&std::fs::read(self.records.join(&name)).ok()?).ok()?,
                ))
            })
            .collect();
        found.sort_by_key(|(n, _)| *n);
        found.into_iter().map(|(_, value)| value).collect()
    }

    pub fn closed(&self, n: u64) -> bool {
        self.records.join(format!("closed-{n}")).exists()
    }

    /// Take another list, as a panel's answer would be taken.
    pub fn take_list(&self, seq: u64, expires: &str, models: Vec<Model>) {
        let root = TrustRoot::resolve(&Settings::default(), true).unwrap();
        let mut catalog = Catalog::open(&self.state, root).unwrap();
        catalog
            .offer(&signed_list(seq, expires, models), SystemTime::now())
            .unwrap();
    }

    pub fn status(&self) -> Value {
        let (mut out, mut err) = (Vec::new(), Vec::new());
        let code = cli::run_with(
            ["status", "--state-dir", self.state.to_str().unwrap()].map(OsString::from),
            &mut Cursor::new(Vec::new()),
            &mut out,
            &mut err,
            Options {
                trust_test_list_key: true,
                ..Options::default()
            },
        );
        assert_eq!(code, 0, "{}", String::from_utf8_lossy(&err));
        serde_json::from_slice(&out).unwrap()
    }
}

/// A paired worker whose relay is `relay` and panel `panel`, with the fake model process pinned, a model whose bytes
/// are `behaviour` installed, and a list (seq 1, `expires`) naming it taken.
pub fn setup(behaviour: Value, relay: &str, panel: &str, expires: &str) -> Setup {
    let dir = TempDir::new();
    let state = dir.0.join("s");
    let records = dir.0.join("r");
    std::fs::create_dir(&records).unwrap();
    let (mut out, mut err) = (Vec::new(), Vec::new());
    let code = cli::run_with(
        [
            "enroll",
            "--state-dir",
            state.to_str().unwrap(),
            "--base-url",
            panel,
            "--relay",
            relay,
            "--accept-consent",
            consent::VERSION,
        ]
        .map(OsString::from),
        &mut Cursor::new(Vec::new()),
        &mut out,
        &mut err,
        Options {
            allow_loopback_http: true,
            pairing: Pairing::Skip,
            ..Options::default()
        },
    );
    assert_eq!(code, 0, "{}", String::from_utf8_lossy(&err));
    config::write_worker_id(&state.join(ID_FILE), WORKER_ID).unwrap();
    // The real free memory is read by the worker run as its own process: a floor of one byte keeps a busy test machine
    // from refusing jobs.
    let mut object: serde_json::Map<String, Value> =
        serde_json::from_slice(&std::fs::read(state.join(CONFIG_FILE)).unwrap()).unwrap();
    object.insert("freeMemoryFloorBytes".to_owned(), json!(1));
    spacegoat_worker::fsutil::write_own_file(&state.join(CONFIG_FILE), Value::Object(object).to_string().as_bytes())
        .unwrap();

    let bin = state.join(BIN_DIR);
    std::fs::create_dir(&bin).unwrap();
    std::fs::set_permissions(&bin, std::fs::Permissions::from_mode(0o700)).unwrap();
    let server = bin.join(SERVER_FILE);
    std::fs::copy(example("fake-llama-server"), &server).unwrap();
    std::fs::set_permissions(&server, std::fs::Permissions::from_mode(0o700)).unwrap();
    let mut pin_text = String::from("format 1\nversion b1\n");
    let digest = sha256_hex(&std::fs::read(&server).unwrap());
    for platform in PLATFORMS {
        let value = if platform == current_platform() {
            digest.as_str()
        } else {
            "-"
        };
        pin_text.push_str(&format!("{platform} {value}\n"));
    }
    let pin_file = dir.0.join("pin");
    std::fs::write(&pin_file, &pin_text).unwrap();
    let pin = Pin::parse(&pin_text).unwrap();

    let mut behaviour = behaviour;
    behaviour["record"] = Value::String(records.to_str().unwrap().to_owned());
    let content = serde_json::to_vec(&behaviour).unwrap();
    let models = state.join(MODELS_DIR);
    std::fs::create_dir(&models).unwrap();
    std::fs::set_permissions(&models, std::fs::Permissions::from_mode(0o700)).unwrap();
    let sha256 = sha256_hex(&content);
    std::fs::write(models.join(&sha256), &content).unwrap();
    std::fs::set_permissions(models.join(&sha256), std::fs::Permissions::from_mode(0o600)).unwrap();
    let model = Model {
        name: "fake-model".to_owned(),
        sha256,
        bytes: content.len() as u64,
        license: "apache-2.0".to_owned(),
        min_memory_bytes: 1024 * 1024,
        n_ctx: 4096,
    };
    let key = FileKeyStore::new(state.join(KEY_FILE)).load().unwrap();
    let setup = Setup {
        _dir: dir,
        state,
        records,
        pin,
        pin_file,
        model,
        key,
    };
    setup.take_list(1, expires, vec![setup.model.clone()]);
    setup
}

/// Memory readings a test sets: little resident, much free.
#[derive(Default)]
pub struct Readings {
    pub resident: AtomicU64,
    pub free: AtomicU64,
}

impl MemoryReader for Readings {
    fn resident_bytes(&self, _pid: u32) -> io::Result<u64> {
        Ok(self.resident.load(Ordering::SeqCst))
    }

    fn free_bytes(&self) -> io::Result<u64> {
        Ok(self.free.load(Ordering::SeqCst))
    }
}

pub fn plenty() -> Arc<Readings> {
    let readings = Readings::default();
    readings.resident.store(10 * 1024 * 1024, Ordering::SeqCst);
    readings.free.store(64 * GIB, Ordering::SeqCst);
    Arc::new(readings)
}

pub fn fast_relay() -> relay::Timing {
    relay::Timing {
        reconnect_base: Duration::from_millis(300),
        reconnect_cap: Duration::from_millis(1200),
        refused_wait: Duration::from_millis(1500),
        challenge_wait: Duration::from_millis(500),
        tick: Duration::from_millis(50),
        ..relay::Timing::contract()
    }
}

pub fn fast_process() -> inference::Timing {
    inference::Timing {
        poll: Duration::from_millis(20),
        health_timeout: Duration::from_millis(500),
        load_timeout: Duration::from_secs(10),
        backoff_base: Duration::from_millis(200),
        backoff_cap: Duration::from_millis(800),
        stable: Duration::from_secs(60),
        watch_every: Duration::from_millis(200),
        watch_timeout: Duration::from_millis(300),
    }
}

pub fn fast_manager() -> ManagerTiming {
    ManagerTiming {
        refresh: Duration::from_secs(3600),
        retry_base: Duration::from_millis(200),
        retry_cap: Duration::from_secs(1),
        tick: Duration::from_millis(50),
    }
}

/// A buffer a running worker writes its standard error to. While `held` is set, a write waits, as a write to a
/// standard error nobody reads does.
#[derive(Clone, Default)]
pub struct Shared(pub Arc<Mutex<Vec<u8>>>, pub Arc<AtomicBool>);

impl Write for Shared {
    fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
        while self.1.load(Ordering::SeqCst) {
            std::thread::sleep(Duration::from_millis(10));
        }
        self.0.lock().unwrap().extend_from_slice(buf);
        Ok(buf.len())
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

impl Shared {
    pub fn text(&self) -> String {
        String::from_utf8_lossy(&self.0.lock().unwrap()).into_owned()
    }
}

/// `run` in a thread of this process.
pub struct Running {
    pub stop: Arc<AtomicBool>,
    pub err: Shared,
    pub out: Shared,
    thread: Option<JoinHandle<u8>>,
}

impl Running {
    /// The options a test runs the worker with: loopback, the test list key, the fake's pin, plenty of memory and
    /// short waits; `tune` changes them.
    pub fn start(setup: &Setup, tune: impl FnOnce(&mut Options)) -> Self {
        let stop = Arc::new(AtomicBool::new(false));
        let mut options = Options {
            stop: Arc::clone(&stop),
            allow_loopback_http: true,
            trust_test_list_key: true,
            run: RunSetup {
                pin: Some(setup.pin.clone()),
                memory: Some(plenty()),
                relay: fast_relay(),
                model_process: fast_process(),
                manager: fast_manager(),
                ..RunSetup::default()
            },
            ..Options::default()
        };
        tune(&mut options);
        let (err, out) = (Shared::default(), Shared::default());
        let (mut err_writer, mut out_writer) = (err.clone(), out.clone());
        let state = setup.state.to_str().unwrap().to_owned();
        let thread = std::thread::spawn(move || {
            cli::run_with(
                ["run", "--state-dir", &state].map(OsString::from),
                &mut Cursor::new(Vec::new()),
                &mut out_writer,
                &mut err_writer,
                options,
            )
        });
        Self {
            stop,
            err,
            out,
            thread: Some(thread),
        }
    }

    /// Whether `run` has returned.
    pub fn finished(&self) -> bool {
        self.thread.as_ref().is_none_or(JoinHandle::is_finished)
    }

    /// Wait for `run` to return by itself (within `within`), and its exit code.
    pub fn wait(mut self, within: Duration) -> u8 {
        let until = std::time::Instant::now() + within;
        while !self.finished() {
            assert!(
                std::time::Instant::now() < until,
                "run did not end: {}",
                self.err.text()
            );
            std::thread::sleep(Duration::from_millis(20));
        }
        self.thread.take().unwrap().join().unwrap()
    }

    /// Set the stop flag and wait for `run` to return; its exit code.
    pub fn stop(self) -> u8 {
        self.stop.store(true, Ordering::SeqCst);
        self.wait(Duration::from_secs(20))
    }
}

impl Drop for Running {
    fn drop(&mut self) {
        self.stop.store(true, Ordering::SeqCst);
        if let Some(thread) = self.thread.take() {
            let _ = thread.join();
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The fake relay

pub struct FakeRelay {
    listener: TcpListener,
    pub port: u16,
}

pub struct Conn {
    pub ws: WebSocketStream<TcpStream>,
    pub headers: Vec<(String, String)>,
}

/// How long a test waits for anything from the worker.
pub const WAIT: Duration = Duration::from_secs(15);

impl FakeRelay {
    pub async fn bind() -> Self {
        let listener = TcpListener::bind("127.0.0.1:0").await.unwrap();
        let port = listener.local_addr().unwrap().port();
        Self { listener, port }
    }

    pub fn url(&self) -> String {
        format!("ws://127.0.0.1:{}", self.port)
    }

    pub async fn accept_tcp(&self) -> TcpStream {
        tokio::time::timeout(WAIT, self.listener.accept())
            .await
            .expect("the worker did not connect")
            .unwrap()
            .0
    }

    /// The next connection, upgraded, with the request's headers.
    pub async fn accept(&self) -> Conn {
        let stream = self.accept_tcp().await;
        let seen = Arc::new(Mutex::new(Vec::new()));
        let record = Arc::clone(&seen);
        let callback = move |request: &Request, response: Response| {
            let mut headers = vec![
                (":method".to_owned(), request.method().to_string()),
                (":path".to_owned(), request.uri().to_string()),
            ];
            for (name, value) in request.headers() {
                headers.push((name.as_str().to_owned(), value.to_str().unwrap_or("").to_owned()));
            }
            *record.lock().unwrap() = headers;
            Ok(response)
        };
        let ws = tokio_tungstenite::accept_hdr_async(stream, callback).await.unwrap();
        let headers = seen.lock().unwrap().clone();
        Conn { ws, headers }
    }

    /// Answer the next upgrade with `401` and nothing else.
    pub async fn refuse(&self) {
        use tokio::io::{AsyncReadExt, AsyncWriteExt};
        let mut stream = self.accept_tcp().await;
        let mut buffer = vec![0u8; 8192];
        let mut read = 0;
        while !buffer[..read].windows(4).any(|w| w == b"\r\n\r\n") {
            let n = stream.read(&mut buffer[read..]).await.unwrap();
            assert!(n > 0);
            read += n;
        }
        stream
            .write_all(b"HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
            .await
            .unwrap();
        let _ = stream.shutdown().await;
    }
}

pub fn random_nonce() -> String {
    let mut bytes = [0u8; 32];
    getrandom::fill(&mut bytes).unwrap();
    URL_SAFE_NO_PAD.encode(bytes)
}

impl Conn {
    pub fn header(&self, name: &str) -> Option<&str> {
        self.headers
            .iter()
            .find(|(seen, _)| seen == name)
            .map(|(_, value)| value.as_str())
    }

    pub async fn send(&mut self, frame: Value) {
        self.ws.send(Message::text(frame.to_string())).await.unwrap();
    }

    pub async fn send_text(&mut self, text: String) {
        self.ws.send(Message::text(text)).await.unwrap();
    }

    /// The next text frame within `within`: `Ok(None)` when the connection closed, `Err` when nothing came.
    pub async fn next_within(&mut self, within: Duration) -> Result<Option<Value>, ()> {
        loop {
            match tokio::time::timeout(within, self.ws.next()).await {
                Err(_) => return Err(()),
                Ok(None | Some(Err(_)) | Some(Ok(Message::Close(_)))) => return Ok(None),
                Ok(Some(Ok(Message::Text(text)))) => {
                    return Ok(Some(serde_json::from_str(text.as_str()).unwrap()));
                }
                Ok(Some(Ok(_))) => {}
            }
        }
    }

    pub async fn next(&mut self) -> Value {
        self.next_within(WAIT)
            .await
            .expect("nothing came from the worker")
            .expect("the worker closed the connection")
    }

    /// Wait for the worker to close the connection, failing on any frame but those `allowed`.
    pub async fn closed(&mut self, allowed: &[&str]) {
        loop {
            match self.next_within(WAIT).await.expect("the worker did not close") {
                None => return,
                Some(frame) => assert!(
                    allowed.contains(&frame["t"].as_str().unwrap_or("")),
                    "unexpected frame {frame}"
                ),
            }
        }
    }

    /// Check the connect request as the relay would, send a challenge and check the `hello`.
    pub async fn handshake(&mut self, key: &VerifyingKey) {
        assert_eq!(self.header(":method"), Some("GET"));
        assert_eq!(self.header(":path"), Some(relay::CONNECT_PATH));
        let principal = format!("worker:{WORKER_ID}");
        assert_eq!(self.header("x-vt-principal"), Some(principal.as_str()));
        assert_eq!(self.header("x-vt-key-id"), Some("worker-key-1"));
        let timestamp = self.header("x-vt-timestamp").unwrap().to_owned();
        assert!(signing::is_timestamp(&timestamp));
        let signature = signature_of(self.header("x-vt-signature").unwrap());
        let message = signing::request_message(&principal, "GET", relay::CONNECT_PATH, &timestamp, b"");
        key.verify_strict(&message, &signature)
            .expect("the connect request's signature does not verify");
        assert!(self.header("origin").is_none());
        let nonce = random_nonce();
        self.send(json!({"t": "challenge", "nonce": nonce, "relay": "127.0.0.1"}))
            .await;
        let hello = self.next().await;
        assert_eq!(hello["t"], "hello", "{hello}");
        let signature = signature_of(hello["sig"].as_str().unwrap());
        key.verify_strict(&relay::challenge_message("127.0.0.1", WORKER_ID, &nonce), &signature)
            .expect("the hello does not verify");
    }

    /// Wait for `ready`, answering pings, and return it.
    pub async fn ready(&mut self) -> Value {
        let frame = self.next().await;
        assert_eq!(frame["t"], "ready", "{frame}");
        frame
    }

    /// Open a job and collect its pieces until its `job_close`.
    pub async fn job(&mut self, job: &str, req: Value) -> (Vec<String>, Value) {
        self.send(json!({"t": "job_open", "job": job, "lease": "lease-1", "req": req}))
            .await;
        self.collect(job).await
    }

    pub async fn collect(&mut self, job: &str) -> (Vec<String>, Value) {
        let mut pieces = Vec::new();
        loop {
            let frame = self.next().await;
            match frame["t"].as_str() {
                Some("chunk") => {
                    assert_eq!(frame["job"], job);
                    pieces.push(frame["sse"].as_str().unwrap().to_owned());
                }
                Some("job_close") => {
                    assert_eq!(frame["job"], job);
                    return (pieces, frame);
                }
                _ => panic!("unexpected frame {frame}"),
            }
        }
    }
}

pub fn signature_of(text: &str) -> Signature {
    let bytes: [u8; 64] = URL_SAFE_NO_PAD.decode(text).unwrap().try_into().unwrap();
    Signature::from_bytes(&bytes)
}

/// Wait until `condition` holds, within `within`.
pub fn eventually(within: Duration, what: &str, mut condition: impl FnMut() -> bool) {
    let until = std::time::Instant::now() + within;
    while !condition() {
        assert!(std::time::Instant::now() < until, "{what}");
        std::thread::sleep(Duration::from_millis(20));
    }
}

/// The same in a test's runtime.
pub async fn eventually_async(within: Duration, what: &str, mut condition: impl FnMut() -> bool) {
    let until = std::time::Instant::now() + within;
    while !condition() {
        assert!(std::time::Instant::now() < until, "{what}");
        tokio::time::sleep(Duration::from_millis(20)).await;
    }
}

pub fn job_id(n: u8) -> String {
    format!("00000000-0000-4000-8000-0000000000{n:02x}")
}

/// Every file under `dir`, recursively (links not followed).
pub fn files_under(dir: &Path) -> Vec<PathBuf> {
    let mut found = Vec::new();
    let Ok(entries) = std::fs::read_dir(dir) else {
        return found;
    };
    for entry in entries.flatten() {
        let path = entry.path();
        match entry.file_type() {
            Ok(kind) if kind.is_dir() => found.extend(files_under(&path)),
            Ok(kind) if kind.is_file() => found.push(path),
            _ => {}
        }
    }
    found
}

// ---------------------------------------------------------------------------------------------------------------
// The worker as its own process

/// `examples/test-worker` running `run` on a setup's state directory, its output collected.
pub struct Process {
    pub child: std::process::Child,
    pub out: Shared,
    pub err: Shared,
    readers: Vec<JoinHandle<()>>,
}

impl Process {
    pub fn start(setup: &Setup) -> Self {
        use std::io::Read;
        let mut child = std::process::Command::new(example("test-worker"))
            .args(["run", "--state-dir", setup.state.to_str().unwrap()])
            .env("SGW_TEST_PIN", &setup.pin_file)
            .stdin(std::process::Stdio::null())
            .stdout(std::process::Stdio::piped())
            .stderr(std::process::Stdio::piped())
            .spawn()
            .unwrap();
        let (out, err) = (Shared::default(), Shared::default());
        let mut readers = Vec::new();
        for (mut pipe, mut sink) in [
            (
                Box::new(child.stdout.take().unwrap()) as Box<dyn Read + Send>,
                out.clone(),
            ),
            (
                Box::new(child.stderr.take().unwrap()) as Box<dyn Read + Send>,
                err.clone(),
            ),
        ] {
            readers.push(std::thread::spawn(move || {
                let _ = std::io::copy(&mut pipe, &mut sink);
            }));
        }
        Self {
            child,
            out,
            err,
            readers,
        }
    }

    pub fn pid(&self) -> u32 {
        self.child.id()
    }

    /// SIGTERM, then its exit code, with all its output read.
    pub fn stop(mut self) -> i32 {
        let sent = std::process::Command::new("kill")
            .args(["-TERM", &self.child.id().to_string()])
            .status()
            .unwrap();
        assert!(sent.success());
        let code = self.child.wait().unwrap().code().unwrap_or(-1);
        for reader in self.readers.drain(..) {
            let _ = reader.join();
        }
        code
    }
}

impl Drop for Process {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}
