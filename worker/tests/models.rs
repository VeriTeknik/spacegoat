// SPDX-License-Identifier: AGPL-3.0-or-later
//! The signed model list, the model files and their digests (`spec/worker.md` section 7).
//!
//! Lists are signed here with the published test key `vector-key-1` (private bytes 0, 1, 2, ... 31), which this build
//! embeds in place of the official key and trusts only when asked (`Options.trust_test_list_key`, `allow_test_key`).
//! The panel and the file host are fakes: plain HTTP servers on 127.0.0.1, reached only because these tests allow
//! plain `http` to this very machine.
#![allow(clippy::unwrap_used, clippy::expect_used, clippy::panic, clippy::indexing_slicing)]

use std::ffi::OsString;
use std::io::{BufRead, BufReader, Cursor, Write};
use std::net::{TcpListener, TcpStream};
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::sync::atomic::AtomicBool;
use std::sync::{Arc, Mutex};
use std::time::{Duration, SystemTime};

use base64::Engine;
use base64::engine::general_purpose::URL_SAFE_NO_PAD;
use ed25519_dalek::{Signature, Signer, SigningKey, Verifier, VerifyingKey};
use serde_json::Value;
use sha2::{Digest, Sha256};
use spacegoat_worker::cli::{self, Options};
use spacegoat_worker::consent;
use spacegoat_worker::enroll::Pairing;
use spacegoat_worker::models::{
    Catalog, DownloadError, FetchError, Limits, Model, ModelClient, ModelList, ModelsDir, OfferError, Provenance,
    Readiness, Refusal, Settings, TrustRoot,
};

const WORKER_ID: &str = "00000000-0000-4000-8000-000000000002";
/// A part of the short-lived address that must never appear in any output, error or file.
const ADDRESS_SECRET: &str = "X-Amz-Signature=0badc0ffee";
const GIB: u64 = 1024 * 1024 * 1024;

/// A private directory (0700) under the system temporary directory, removed on drop.
struct TempDir(PathBuf);

impl TempDir {
    fn new() -> Self {
        let mut random = [0u8; 12];
        getrandom::fill(&mut random).unwrap();
        let name: String = random.iter().map(|b| format!("{b:02x}")).collect();
        let path = std::env::temp_dir().join(format!("spacegoat-worker-models-{name}"));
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

struct Ran {
    code: u8,
    out: String,
    err: String,
}

fn cli(args: &[&str], trust_test_list_key: bool) -> Ran {
    let (mut out, mut err) = (Vec::new(), Vec::new());
    let options = Options {
        stop: Arc::new(AtomicBool::new(true)),
        pairing: Pairing::Skip,
        trust_test_list_key,
        ..Options::default()
    };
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

/// An enrolled and paired state directory.
fn paired(dir: &TempDir) -> PathBuf {
    let state = dir.state();
    let ran = cli(
        &[
            "enroll",
            "--state-dir",
            state.to_str().unwrap(),
            "--base-url",
            "https://panel.example",
            "--relay",
            "wss://relay.example",
            "--accept-consent",
            consent::VERSION,
        ],
        false,
    );
    assert_eq!(ran.code, 0, "{}", ran.err);
    std::fs::write(state.join("worker.id"), format!("{WORKER_ID}\n")).unwrap();
    state
}

fn status(state: &Path, trust_test_list_key: bool) -> Value {
    let ran = cli(&["status", "--state-dir", state.to_str().unwrap()], trust_test_list_key);
    assert_eq!(ran.code, 0, "{}", ran.err);
    serde_json::from_str(&ran.out).unwrap()
}

fn list_key() -> SigningKey {
    SigningKey::from_bytes(&core::array::from_fn(|i| i as u8))
}

/// The second published test key (`vector-key-2`): a key this worker does not trust.
fn other_key() -> SigningKey {
    SigningKey::from_bytes(&core::array::from_fn(|i| (i + 32) as u8))
}

fn root() -> TrustRoot {
    TrustRoot::resolve(&Settings::default(), true).unwrap()
}

fn sha256_hex(data: &[u8]) -> String {
    Sha256::digest(data).iter().map(|b| format!("{b:02x}")).collect()
}

fn model(name: &str, content: &[u8], min_memory: u64) -> Model {
    Model {
        name: name.to_owned(),
        sha256: sha256_hex(content),
        bytes: content.len() as u64,
        license: "apache-2.0".to_owned(),
        min_memory_bytes: min_memory,
        n_ctx: 8192,
    }
}

/// A list answer signed with `key`, written with spacing and keys out of order (the worker canonicalises it).
fn answer_signed(key: &SigningKey, seq: u64, expires: &str, models: Vec<Model>) -> Vec<u8> {
    let list = ModelList::new(seq, expires, models).unwrap();
    let sig = URL_SAFE_NO_PAD.encode(key.sign(&list.message()).to_bytes());
    let value: Value = serde_json::from_str(&list.canonical_json()).unwrap();
    format!(
        "{{ \"sig\" : \"{sig}\",\n  \"list\": {} }}",
        serde_json::to_string_pretty(&value).unwrap()
    )
    .into_bytes()
}

fn answer(seq: u64, expires: &str, models: Vec<Model>) -> Vec<u8> {
    answer_signed(&list_key(), seq, expires, models)
}

const LATER: &str = "2999-01-01T00:00:00.000Z";

fn at(text_seconds: u64) -> SystemTime {
    SystemTime::UNIX_EPOCH + Duration::from_secs(text_seconds)
}

fn refusal(result: Result<&ModelList, OfferError>) -> Refusal {
    match result {
        Err(OfferError::Refused(refusal)) => refusal,
        other => panic!("expected a refusal, got {other:?}"),
    }
}

// ---------------------------------------------------------------------------------------------------------------
// A small HTTP server that answers by path and records each request.

#[derive(Debug, Clone)]
struct Seen {
    request_line: String,
    headers: Vec<(String, String)>,
}

impl Seen {
    fn header(&self, name: &str) -> Option<&str> {
        self.headers.iter().find(|(n, _)| n == name).map(|(_, v)| v.as_str())
    }
}

#[derive(Clone)]
struct Reply {
    status: u16,
    headers: Vec<(String, String)>,
    body: Vec<u8>,
    /// Sent in chunks, with no `Content-Length`: the worker learns the length only by reading.
    chunked: bool,
}

fn ok(body: &[u8]) -> Reply {
    Reply {
        status: 200,
        headers: Vec::new(),
        body: body.to_vec(),
        chunked: false,
    }
}

type Route = Box<dyn Fn(&str) -> Reply + Send + Sync>;

struct Server {
    origin: String,
    seen: Arc<Mutex<Vec<Seen>>>,
}

impl Server {
    fn start(route: Route) -> Self {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let origin = format!("http://127.0.0.1:{}", listener.local_addr().unwrap().port());
        let seen = Arc::new(Mutex::new(Vec::new()));
        let recorded = Arc::clone(&seen);
        std::thread::spawn(move || {
            for stream in listener.incoming() {
                let Ok(stream) = stream else { return };
                serve(stream, &recorded, &route);
            }
        });
        Self { origin, seen }
    }

    fn seen(&self) -> Vec<Seen> {
        self.seen.lock().unwrap().clone()
    }
}

fn serve(stream: TcpStream, recorded: &Mutex<Vec<Seen>>, route: &Route) {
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
    let request_line = request_line.trim_end().to_owned();
    let path = request_line.split(' ').nth(1).unwrap_or_default().to_owned();
    recorded.lock().unwrap().push(Seen { request_line, headers });
    let reply = route(&path);
    let mut stream = stream;
    let mut head = format!(
        "HTTP/1.1 {} X\r\nConnection: close\r\n{}\r\n",
        reply.status,
        if reply.chunked {
            "Transfer-Encoding: chunked".to_owned()
        } else {
            format!("Content-Length: {}", reply.body.len())
        }
    );
    for (name, value) in &reply.headers {
        head.push_str(&format!("{name}: {value}\r\n"));
    }
    head.push_str("\r\n");
    let _ = stream.write_all(head.as_bytes());
    if reply.chunked {
        for chunk in reply.body.chunks(5) {
            let _ = write!(stream, "{:x}\r\n", chunk.len());
            let _ = stream.write_all(chunk);
            let _ = stream.write_all(b"\r\n");
        }
        let _ = stream.write_all(b"0\r\n\r\n");
    } else {
        let _ = stream.write_all(&reply.body);
    }
    let _ = stream.flush();
}

/// The panel (answers the list and, for one model, its download address) and the file host (serves `file`).
struct Fakes {
    panel: Server,
    host: Server,
}

fn fakes(list_answer: Vec<u8>, file: Reply, address: Option<String>) -> Fakes {
    let host = Server::start(Box::new(move |_| file.clone()));
    let url = address.unwrap_or_else(|| format!("{}/blob?{ADDRESS_SECRET}", host.origin));
    let panel = Server::start(Box::new(move |path| {
        if path == "/api/ops/workers/models" {
            ok(&list_answer)
        } else if path.ends_with("/download") {
            ok(
                serde_json::json!({ "url": url, "expiresAt": "2999-01-01T00:00:00.000Z" })
                    .to_string()
                    .as_bytes(),
            )
        } else {
            Reply {
                status: 404,
                ..ok(b"{}")
            }
        }
    }));
    Fakes { panel, host }
}

fn fast() -> Limits {
    Limits {
        panel_request: Duration::from_secs(10),
        stall: Duration::from_secs(5),
        ..Limits::contract()
    }
}

fn client(panel: &Server) -> ModelClient {
    ModelClient::new(&panel.origin, true, fast()).unwrap()
}

fn worker_key(state: &Path) -> SigningKey {
    spacegoat_worker::keystore::FileKeyStore::new(state.join("worker.key"))
        .load()
        .unwrap()
}

/// Everything in `models/`.
fn models_listing(state: &Path) -> Vec<String> {
    let mut names: Vec<String> = std::fs::read_dir(state.join("models"))
        .unwrap()
        .map(|entry| entry.unwrap().file_name().into_string().unwrap())
        .collect();
    names.sort();
    names
}

/// No file under `state` holds `needle`.
fn assert_no_file_holds(state: &Path, needle: &str) {
    for entry in std::fs::read_dir(state).unwrap() {
        let path = entry.unwrap().path();
        if path.is_dir() {
            assert_no_file_holds(&path, needle);
        } else if let Ok(text) = std::fs::read(&path) {
            assert!(
                !String::from_utf8_lossy(&text).contains(needle),
                "{} holds the short-lived address",
                path.display()
            );
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The brief's cases

#[test]
fn a_list_whose_signature_does_not_verify_is_refused_and_the_held_one_is_kept() {
    let dir = TempDir::new();
    let state = paired(&dir);
    let mut catalog = Catalog::open(&state, root()).unwrap();
    let small = model("small", b"small model", GIB);
    catalog.offer(&answer(3, LATER, vec![small.clone()]), at(0)).unwrap();

    // Signed with a key this worker does not trust.
    let foreign = answer_signed(&other_key(), 4, LATER, vec![small.clone()]);
    assert_eq!(refusal(catalog.offer(&foreign, at(0))), Refusal::Signature);
    // Signed with the trusted key, then changed: one byte of a model's size.
    let changed = String::from_utf8(answer(4, LATER, vec![small.clone()]))
        .unwrap()
        .replace("\"bytes\": 11", "\"bytes\": 12");
    assert_eq!(refusal(catalog.offer(changed.as_bytes(), at(0))), Refusal::Signature);
    // A signature over the bare list, without the prefix.
    let list = ModelList::new(4, LATER, vec![small.clone()]).unwrap();
    let bare = format!(
        r#"{{"list":{},"sig":"{}"}}"#,
        list.canonical_json(),
        URL_SAFE_NO_PAD.encode(list_key().sign(list.canonical_json().as_bytes()).to_bytes())
    );
    assert_eq!(refusal(catalog.offer(bare.as_bytes(), at(0))), Refusal::Signature);

    // Nothing changed: the list held is still 3, and so is the floor.
    assert_eq!(catalog.held().unwrap().seq(), 3);
    assert_eq!(catalog.floor(), Some(3));
    assert_eq!(std::fs::read_to_string(state.join("model-list.seq")).unwrap(), "3\n");
    assert_eq!(catalog.readiness(at(0), &Settings::default()).model(), Some(&small));
    // `status` shows the refusal, and still the model of the list held.
    let shown = status(&state, true);
    assert_eq!(shown["listSeq"], 3);
    assert_eq!(shown["listKey"], "test_key");
    assert!(
        shown["listRefused"]
            .as_str()
            .unwrap()
            .contains("signature does not verify"),
        "{shown}"
    );
}

#[test]
fn a_list_older_than_one_taken_is_refused_even_after_a_restart() {
    let dir = TempDir::new();
    let state = paired(&dir);
    let small = model("small", b"small model", GIB);
    let mut catalog = Catalog::open(&state, root()).unwrap();
    catalog.offer(&answer(5, LATER, vec![small.clone()]), at(0)).unwrap();
    assert_eq!(
        refusal(catalog.offer(&answer(4, LATER, vec![small.clone()]), at(0))),
        Refusal::Older { seq: 4, floor: 5 }
    );
    // The same seq again is not lower: taken.
    catalog.offer(&answer(5, LATER, vec![small.clone()]), at(0)).unwrap();
    assert_eq!(catalog.held().unwrap().seq(), 5);

    // A restart: a new catalog on the same directory knows 5.
    let mut restarted = Catalog::open(&state, root()).unwrap();
    assert_eq!(restarted.floor(), Some(5));
    assert_eq!(restarted.held().unwrap().seq(), 5);
    assert_eq!(
        refusal(restarted.offer(&answer(4, LATER, vec![small.clone()]), at(0))),
        Refusal::Older { seq: 4, floor: 5 }
    );

    // Without the list kept (deleted by hand), the floor alone still keeps the older list out, and no model is offered.
    std::fs::remove_file(state.join("model-list.json")).unwrap();
    let mut bare = Catalog::open(&state, root()).unwrap();
    assert_eq!(bare.floor(), Some(5));
    assert!(bare.held().is_none());
    assert_eq!(
        refusal(bare.offer(&answer(4, LATER, vec![small.clone()]), at(0))),
        Refusal::Older { seq: 4, floor: 5 }
    );
    let readiness = bare.readiness(at(0), &Settings::default());
    assert_eq!(readiness.model(), None);
    assert!(readiness.to_string().contains("no model list"), "{readiness}");
    let shown = status(&state, true);
    assert_eq!(shown["model"], Value::Null);
    assert!(
        shown["listRefused"]
            .as_str()
            .unwrap()
            .contains("list 4 is older than list 5"),
        "{shown}"
    );

    // A floor that cannot be read is an error, never read as no floor.
    std::fs::write(state.join("model-list.seq"), "five\n").unwrap();
    assert!(Catalog::open(&state, root()).is_err());
    let ran = cli(&["status", "--state-dir", state.to_str().unwrap()], true);
    assert_eq!(ran.code, 2, "{}", ran.out);
}

#[test]
fn a_list_that_cannot_be_recorded_leaves_the_one_kept_usable_after_a_restart() {
    let dir = TempDir::new();
    let state = paired(&dir);
    let small = model("small", b"small model", GIB);
    let mut catalog = Catalog::open(&state, root()).unwrap();
    catalog.offer(&answer(5, LATER, vec![small.clone()]), at(0)).unwrap();
    // The list's name holds a directory for a while: the newer list cannot be written there.
    let list_file = state.join("model-list.json");
    let kept = std::fs::read(&list_file).unwrap();
    std::fs::remove_file(&list_file).unwrap();
    std::fs::create_dir(&list_file).unwrap();
    assert!(matches!(
        catalog.offer(&answer(6, LATER, vec![small.clone()]), at(0)),
        Err(OfferError::NotRecorded(_))
    ));
    assert_eq!(catalog.held().unwrap().seq(), 5);
    // Put right, a restart still holds the list kept: the floor was not moved past it.
    std::fs::remove_dir(&list_file).unwrap();
    std::fs::write(&list_file, &kept).unwrap();
    let restarted = Catalog::open(&state, root()).unwrap();
    assert_eq!(restarted.floor(), Some(5));
    assert_eq!(restarted.held().map(ModelList::seq), Some(5));

    // The list written but not its floor: the list kept carries the floor across a restart, and older lists stay out.
    let seq_file = state.join("model-list.seq");
    std::fs::remove_file(&seq_file).unwrap();
    std::fs::create_dir(&seq_file).unwrap();
    assert!(matches!(
        catalog.offer(&answer(6, LATER, vec![small.clone()]), at(0)),
        Err(OfferError::NotRecorded(_))
    ));
    assert_eq!(
        refusal(catalog.offer(&answer(5, LATER, vec![small.clone()]), at(0))),
        Refusal::Older { seq: 5, floor: 6 }
    );
    std::fs::remove_dir(&seq_file).unwrap();
    let mut restarted = Catalog::open(&state, root()).unwrap();
    assert_eq!(restarted.floor(), Some(6));
    assert_eq!(restarted.held().map(ModelList::seq), Some(6));
    // The next list taken writes the floor that was missed.
    restarted.offer(&answer(6, LATER, vec![small.clone()]), at(0)).unwrap();
    assert_eq!(std::fs::read_to_string(&seq_file).unwrap(), "6\n");
}

#[test]
fn an_expired_list_offers_no_model_and_status_says_why() {
    let dir = TempDir::new();
    let state = paired(&dir);
    let small = model("small", b"small model", GIB);
    let expires = "2001-01-01T00:00:00.000Z";
    let expiry = at(978_307_200);
    let mut catalog = Catalog::open(&state, root()).unwrap();

    // Offered already expired, by any margin: refused, nothing recorded.
    for now in [expiry, expiry + Duration::from_millis(1)] {
        assert_eq!(
            refusal(catalog.offer(&answer(2, expires, vec![small.clone()]), now)),
            Refusal::Expired {
                seq: 2,
                expires: expires.to_owned()
            }
        );
    }
    assert!(catalog.held().is_none());
    assert!(!state.join("model-list.seq").exists());

    // Taken before it expired; the model is offered until the clock reaches `expires`, and not from then on.
    let before = expiry - Duration::from_millis(1);
    catalog.offer(&answer(2, expires, vec![small.clone()]), before).unwrap();
    assert_eq!(catalog.readiness(before, &Settings::default()).model(), Some(&small));
    let readiness = catalog.readiness(expiry, &Settings::default());
    assert_eq!(readiness.model(), None, "no `ready` with an expired list");
    assert_eq!(readiness, Readiness::Expired { seq: 2, expires });
    assert!(readiness.to_string().contains("expired at 2001-01-01T00:00:00.000Z"));
    assert!(readiness.to_string().contains("takes no new work"));

    // `status`, another process with this computer's clock, says the same.
    let shown = status(&state, true);
    assert_eq!(shown["listSeq"], 2);
    assert_eq!(shown["listExpires"], expires);
    assert_eq!(shown["model"], Value::Null);
    let why = shown["modelReason"].as_str().unwrap();
    assert!(
        why.contains("model list 2 expired at 2001-01-01T00:00:00.000Z"),
        "{why}"
    );
}

#[test]
fn a_file_whose_digest_or_length_does_not_match_is_deleted_and_never_loaded() {
    let content = b"the real model weights".to_vec();
    let listed = model("m", &content, GIB);
    let list_answer = answer(1, LATER, vec![listed.clone()]);
    let wrong = b"other model weights!!!".to_vec();
    assert_eq!(wrong.len(), content.len());
    let mut longer = content.clone();
    longer.extend_from_slice(b"and more");
    type Expected = fn(&DownloadError) -> bool;
    let cases: Vec<(&str, Reply, Expected)> = vec![
        ("other bytes of the same length", ok(&wrong), |e| {
            matches!(e, DownloadError::Digest)
        }),
        ("a short file", ok(&content[..10]), |e| {
            matches!(e, DownloadError::Length)
        }),
        ("a long file", ok(&longer), |e| matches!(e, DownloadError::Length)),
        (
            "a long file sent in chunks, with no length given",
            Reply {
                chunked: true,
                ..ok(&longer)
            },
            |e| matches!(e, DownloadError::Length),
        ),
        (
            "a short file sent in chunks, with no length given",
            Reply {
                chunked: true,
                ..ok(&content[..10])
            },
            |e| matches!(e, DownloadError::Length),
        ),
        (
            "other bytes of the same length, sent in chunks",
            Reply {
                chunked: true,
                ..ok(&wrong)
            },
            |e| matches!(e, DownloadError::Digest),
        ),
    ];
    for (case, reply, expected) in cases {
        let dir = TempDir::new();
        let state = paired(&dir);
        let fakes = fakes(list_answer.clone(), reply, None);
        let client = client(&fakes.panel);
        let mut catalog = Catalog::open(&state, root()).unwrap();
        catalog
            .offer(
                &client
                    .fetch_list(&worker_key(&state), WORKER_ID, &AtomicBool::new(false))
                    .unwrap(),
                at(0),
            )
            .unwrap();
        let models = ModelsDir::prepare(&state).unwrap();
        let result = client.ensure(
            &worker_key(&state),
            WORKER_ID,
            catalog.held().unwrap(),
            &listed,
            &models,
            Settings::default().disk_quota,
            &AtomicBool::new(false),
        );
        let error = result.unwrap_err();
        assert!(expected(&error), "{case}: {error:?}");
        assert!(error.to_string().contains("deleted"), "{case}: {error}");
        assert!(!error.to_string().contains(ADDRESS_SECRET));
        // Nothing stays: neither the file nor its temporary.
        assert_eq!(models_listing(&state), Vec::<String>::new(), "{case}");
        assert_eq!(models.verify_installed(&listed, &mut || false).unwrap(), None, "{case}");
        assert_no_file_holds(&state, ADDRESS_SECRET);
    }

    // A file already in models/ under the model's name, with other content: deleted, not loaded, downloaded again.
    let dir = TempDir::new();
    let state = paired(&dir);
    let fakes = fakes(list_answer.clone(), ok(&content), None);
    let client = client(&fakes.panel);
    let mut catalog = Catalog::open(&state, root()).unwrap();
    catalog.offer(&list_answer, at(0)).unwrap();
    let models = ModelsDir::prepare(&state).unwrap();
    std::fs::write(models.file_of(&listed.sha256).unwrap(), &wrong).unwrap();
    assert_eq!(models.verify_installed(&listed, &mut || false).unwrap(), None);
    assert!(!models.file_of(&listed.sha256).unwrap().exists());
    let path = client
        .ensure(
            &worker_key(&state),
            WORKER_ID,
            catalog.held().unwrap(),
            &listed,
            &models,
            Settings::default().disk_quota,
            &AtomicBool::new(false),
        )
        .unwrap();
    assert_eq!(std::fs::read(&path).unwrap(), content);
}

#[test]
fn a_model_whose_min_memory_is_over_the_budget_is_never_selected() {
    let dir = TempDir::new();
    let state = paired(&dir);
    let big = model("big", b"big model", 16 * GIB);
    let small = model("small", b"small model", 4 * GIB);
    let mut catalog = Catalog::open(&state, root()).unwrap();
    catalog
        .offer(&answer(1, LATER, vec![big.clone(), small.clone()]), at(0))
        .unwrap();

    let settings = |memory_budget| Settings {
        memory_budget,
        ..Settings::default()
    };
    // The list's order is its preference: the first that fits.
    assert_eq!(catalog.readiness(at(0), &settings(32 * GIB)).model(), Some(&big));
    assert_eq!(catalog.readiness(at(0), &settings(16 * GIB)).model(), Some(&big));
    assert_eq!(catalog.readiness(at(0), &settings(16 * GIB - 1)).model(), Some(&small));
    assert_eq!(catalog.readiness(at(0), &settings(8 * GIB)).model(), Some(&small));
    let none = catalog.readiness(at(0), &settings(4 * GIB - 1));
    assert_eq!(none.model(), None);
    assert!(none.to_string().contains("memory budget"), "{none}");
    // The default budget, 8 GiB, without a setting.
    assert_eq!(catalog.readiness(at(0), &Settings::default()).model(), Some(&small));

    // `status` reads the budget from config.json.
    let config_path = state.join("config.json");
    let mut config: Value = serde_json::from_str(&std::fs::read_to_string(&config_path).unwrap()).unwrap();
    config["memoryBudgetBytes"] = (2 * GIB).into();
    std::fs::write(&config_path, config.to_string()).unwrap();
    let shown = status(&state, true);
    assert_eq!(shown["model"], Value::Null);
    assert!(
        shown["modelReason"].as_str().unwrap().contains("memory budget"),
        "{shown}"
    );
    config["memoryBudgetBytes"] = (32 * GIB).into();
    std::fs::write(&config_path, config.to_string()).unwrap();
    let shown = status(&state, true);
    assert_eq!(shown["model"], big.sha256);
    assert!(
        shown["modelReason"].as_str().unwrap().contains("not downloaded"),
        "{shown}"
    );
}

// ---------------------------------------------------------------------------------------------------------------
// Around them

#[test]
fn a_good_file_is_installed_under_its_digest_and_the_file_host_sees_no_signed_header() {
    let dir = TempDir::new();
    let state = paired(&dir);
    let content: Vec<u8> = (0..3 * 1024 * 1024 + 7).map(|i| (i % 251) as u8).collect();
    let listed = model("m", &content, GIB);
    let list_answer = answer(1, LATER, vec![listed.clone()]);
    let fakes = fakes(list_answer, ok(&content), None);
    let client = client(&fakes.panel);
    let key = worker_key(&state);
    let mut catalog = Catalog::open(&state, root()).unwrap();
    catalog
        .offer(
            &client.fetch_list(&key, WORKER_ID, &AtomicBool::new(false)).unwrap(),
            at(0),
        )
        .unwrap();
    let models = ModelsDir::prepare(&state).unwrap();
    let path = client
        .ensure(
            &key,
            WORKER_ID,
            catalog.held().unwrap(),
            &listed,
            &models,
            Settings::default().disk_quota,
            &AtomicBool::new(false),
        )
        .unwrap();
    assert_eq!(path, state.join("models").join(&listed.sha256));
    assert_eq!(std::fs::read(&path).unwrap(), content);
    assert_eq!(std::fs::metadata(&path).unwrap().permissions().mode() & 0o777, 0o600);
    assert_eq!(models_listing(&state), vec![listed.sha256.clone()]);
    // Asked again, the file in place is checked and given; nothing is fetched.
    let before = fakes.host.seen().len();
    let again = client
        .ensure(
            &key,
            WORKER_ID,
            catalog.held().unwrap(),
            &listed,
            &models,
            Settings::default().disk_quota,
            &AtomicBool::new(false),
        )
        .unwrap();
    assert_eq!(again, path);
    assert_eq!(fakes.host.seen().len(), before);

    // The panel's two requests are signed as worker:<id>, GET, no body.
    let panel = fakes.panel.seen();
    let paths = [
        "/api/ops/workers/models".to_owned(),
        format!("/api/ops/workers/models/{}/download", listed.sha256),
    ];
    assert_eq!(panel.len(), 2);
    for (seen, path) in panel.iter().zip(&paths) {
        assert_eq!(seen.request_line, format!("GET {path} HTTP/1.1"));
        assert_eq!(
            seen.header("x-vt-principal"),
            Some(format!("worker:{WORKER_ID}").as_str())
        );
        assert_eq!(seen.header("x-vt-key-id"), Some("worker-key-1"));
        assert_eq!(seen.header("origin"), None);
        let timestamp = seen.header("x-vt-timestamp").unwrap();
        let message = format!(
            "vt-machine/v1\nworker:{WORKER_ID}\nGET {path}\n{timestamp}\n{}",
            sha256_hex(b"")
        );
        let signature: [u8; 64] = URL_SAFE_NO_PAD
            .decode(seen.header("x-vt-signature").unwrap())
            .unwrap()
            .try_into()
            .unwrap();
        VerifyingKey::from_bytes(&key.verifying_key().to_bytes())
            .unwrap()
            .verify(message.as_bytes(), &Signature::from_bytes(&signature))
            .expect("the signature verifies");
    }
    // The file host gets the address as given, and none of the worker's headers.
    let host = fakes.host.seen();
    assert_eq!(host.len(), 1);
    assert_eq!(host[0].request_line, format!("GET /blob?{ADDRESS_SECRET} HTTP/1.1"));
    for (name, _) in &host[0].headers {
        assert!(!name.starts_with("x-vt-"), "{name} reached the file host");
    }
    assert_eq!(host[0].header("referer"), None);
    assert_no_file_holds(&state, ADDRESS_SECRET);

    // `status` names the model, and nothing about why not.
    let shown = status(&state, true);
    assert_eq!(shown["model"], listed.sha256);
    assert_eq!(shown["modelReason"], Value::Null);
    assert_eq!(shown["listRefused"], Value::Null);
}

#[test]
fn addresses_and_answers_the_worker_does_not_take_fetch_nothing() {
    let content = b"weights".to_vec();
    let listed = model("m", &content, GIB);
    let list_answer = answer(1, LATER, vec![listed.clone()]);
    let unused_host = Server::start(Box::new(|_| ok(b"weights")));
    let port = unused_host.origin.rsplit(':').next().unwrap().to_owned();
    for address in [
        format!("http://localhost:{port}/blob?{ADDRESS_SECRET}"),
        format!("http://192.0.2.1:{port}/blob?{ADDRESS_SECRET}"),
        format!("ftp://127.0.0.1:{port}/blob?{ADDRESS_SECRET}"),
        format!("http://user:pass@127.0.0.1:{port}/blob?{ADDRESS_SECRET}"),
        "not an address".to_owned(),
    ] {
        let dir = TempDir::new();
        let state = paired(&dir);
        let fakes = fakes(list_answer.clone(), ok(&content), Some(address.clone()));
        let client = client(&fakes.panel);
        let mut catalog = Catalog::open(&state, root()).unwrap();
        catalog.offer(&list_answer, at(0)).unwrap();
        let models = ModelsDir::prepare(&state).unwrap();
        let error = client
            .ensure(
                &worker_key(&state),
                WORKER_ID,
                catalog.held().unwrap(),
                &listed,
                &models,
                Settings::default().disk_quota,
                &AtomicBool::new(false),
            )
            .unwrap_err();
        assert!(matches!(error, DownloadError::BadAddress), "{address}: {error:?}");
        assert!(!format!("{error} {error:?}").contains(ADDRESS_SECRET));
        assert!(unused_host.seen().is_empty(), "{address}");
    }

    // A redirect from the file host is not followed.
    let dir = TempDir::new();
    let state = paired(&dir);
    let redirect = Reply {
        status: 302,
        headers: vec![("Location".to_owned(), format!("{}/elsewhere", unused_host.origin))],
        ..ok(b"")
    };
    let fakes = fakes(list_answer.clone(), redirect, None);
    let client = client(&fakes.panel);
    let mut catalog = Catalog::open(&state, root()).unwrap();
    catalog.offer(&list_answer, at(0)).unwrap();
    let models = ModelsDir::prepare(&state).unwrap();
    let error = client
        .ensure(
            &worker_key(&state),
            WORKER_ID,
            catalog.held().unwrap(),
            &listed,
            &models,
            Settings::default().disk_quota,
            &AtomicBool::new(false),
        )
        .unwrap_err();
    assert!(matches!(error, DownloadError::HostAnswered(302)), "{error:?}");
    assert!(unused_host.seen().is_empty());
    assert_eq!(models_listing(&state), Vec::<String>::new());

    // A model not in the list is not fetched; a 401 and a 404 from the panel are told apart.
    let not_listed = model("other", b"other", GIB);
    let error = client
        .ensure(
            &worker_key(&state),
            WORKER_ID,
            catalog.held().unwrap(),
            &not_listed,
            &models,
            Settings::default().disk_quota,
            &AtomicBool::new(false),
        )
        .unwrap_err();
    assert!(matches!(error, DownloadError::NotListed), "{error:?}");
    for (status, expected) in [
        (401, FetchError::Refused),
        (404, FetchError::NoList),
        (503, FetchError::Answered(503)),
    ] {
        let panel = Server::start(Box::new(move |_| Reply { status, ..ok(b"{}") }));
        assert_eq!(
            ModelClient::new(&panel.origin, true, fast()).unwrap().fetch_list(
                &worker_key(&state),
                WORKER_ID,
                &AtomicBool::new(false)
            ),
            Err(expected)
        );
    }
    // A list the panel does not offer is told in its own words, not as a model it does not offer.
    assert!(FetchError::NoList.to_string().contains("model list"));
    assert!(!FetchError::NoList.to_string().contains("that model"));
    // Plain http to the panel without the test switch.
    assert!(ModelClient::new(&fakes.panel.origin, false, fast()).is_err());
}

#[test]
fn the_disk_quota_holds_and_models_no_longer_listed_are_deleted_first() {
    let dir = TempDir::new();
    let state = paired(&dir);
    let content = vec![7u8; 4096];
    let listed = model("m", &content, GIB);
    let list_answer = answer(2, LATER, vec![listed.clone()]);
    let fakes = fakes(list_answer.clone(), ok(&content), None);
    let client = client(&fakes.panel);
    let mut catalog = Catalog::open(&state, root()).unwrap();
    catalog.offer(&list_answer, at(0)).unwrap();
    let models = ModelsDir::prepare(&state).unwrap();
    let ensure = |quota| {
        client.ensure(
            &worker_key(&state),
            WORKER_ID,
            catalog.held().unwrap(),
            &listed,
            &models,
            quota,
            &AtomicBool::new(false),
        )
    };
    // A model of an older list, still on disk, is deleted before the quota is judged.
    let old = models.file_of(&sha256_hex(b"old")).unwrap();
    std::fs::write(&old, vec![0u8; 8192]).unwrap();
    let error = ensure(4095).unwrap_err();
    assert!(
        matches!(
            error,
            DownloadError::DiskQuota {
                needed: 4096,
                quota: 4095
            }
        ),
        "{error:?}"
    );
    assert!(!old.exists());
    assert!(fakes.host.seen().is_empty());
    ensure(4096).unwrap();
}

#[test]
fn models_must_be_a_real_directory_and_leftovers_are_swept() {
    let dir = TempDir::new();
    let state = paired(&dir);
    let elsewhere = dir.0.join("elsewhere");
    std::fs::create_dir(&elsewhere).unwrap();
    std::os::unix::fs::symlink(&elsewhere, state.join("models")).unwrap();
    let refused = ModelsDir::prepare(&state).unwrap_err();
    assert!(refused.to_string().contains("symbolic link"), "{refused}");
    std::fs::remove_file(state.join("models")).unwrap();
    std::fs::write(state.join("models"), b"").unwrap();
    assert!(
        ModelsDir::prepare(&state)
            .unwrap_err()
            .to_string()
            .contains("not a directory")
    );
    std::fs::remove_file(state.join("models")).unwrap();
    std::fs::create_dir(state.join("models")).unwrap();
    std::fs::set_permissions(state.join("models"), std::fs::Permissions::from_mode(0o755)).unwrap();
    assert!(
        ModelsDir::prepare(&state)
            .unwrap_err()
            .to_string()
            .contains("open to other users")
    );
    std::fs::remove_dir(state.join("models")).unwrap();

    // Created 0700 when missing; a download that died leaves a temporary, which the next start removes.
    let models = ModelsDir::prepare(&state).unwrap();
    assert_eq!(
        std::fs::metadata(models.path()).unwrap().permissions().mode() & 0o777,
        0o700
    );
    let sha = sha256_hex(b"x");
    let leftover = models.path().join(format!(".{sha}.0123456789abcdef0123456789abcdef"));
    let kept = models.path().join("notes.txt");
    std::fs::write(&leftover, b"half").unwrap();
    std::fs::write(&kept, b"mine").unwrap();
    drop(models);
    ModelsDir::prepare(&state).unwrap();
    assert!(!leftover.exists());
    assert!(kept.exists());
}

#[test]
fn a_configured_key_is_self_built_and_the_binary_takes_no_list_without_one() {
    let dir = TempDir::new();
    let state = paired(&dir);
    // The binary's status: the embedded key is the published test key, so no list is taken.
    let shown = status(&state, false);
    assert_eq!(shown["listKey"], Value::Null);
    assert!(
        shown["modelReason"].as_str().unwrap().contains("trustedListKey"),
        "{shown}"
    );

    // A self-built worker configures its own key; re-enrolling keeps it.
    let own = other_key();
    let config_path = state.join("config.json");
    let mut config: Value = serde_json::from_str(&std::fs::read_to_string(&config_path).unwrap()).unwrap();
    config["trustedListKey"] = format!("ed25519:{}", URL_SAFE_NO_PAD.encode(own.verifying_key().to_bytes())).into();
    config["diskQuotaBytes"] = 1_000_000.into();
    std::fs::write(&config_path, config.to_string()).unwrap();
    let ran = cli(
        &[
            "enroll",
            "--state-dir",
            state.to_str().unwrap(),
            "--base-url",
            "https://panel.example",
            "--relay",
            "wss://relay.example",
        ],
        false,
    );
    assert_eq!(ran.code, 0, "{}", ran.err);
    let settings = Settings::read(&config_path).unwrap();
    assert_eq!(settings.trusted_list_key, Some(own.verifying_key()));
    assert_eq!(settings.disk_quota, 1_000_000);
    let root = TrustRoot::resolve(&settings, false).unwrap();
    assert_eq!(root.provenance(), Provenance::SelfBuilt);
    let mut catalog = Catalog::open(&state, root).unwrap();
    let small = model("small", b"small model", GIB);
    // Its own key's list is taken; the embedded test key's is not.
    assert_eq!(
        refusal(catalog.offer(&answer(1, LATER, vec![small.clone()]), at(0))),
        Refusal::Signature
    );
    catalog
        .offer(&answer_signed(&own, 1, LATER, vec![small]), at(0))
        .unwrap();
    assert_eq!(status(&state, false)["listKey"], "self_built");

    // A setting of another form is refused, never replaced by its default.
    config["diskQuotaBytes"] = 1.5.into();
    std::fs::write(&config_path, config.to_string()).unwrap();
    assert!(Settings::read(&config_path).is_err());
    let ran = cli(&["status", "--state-dir", state.to_str().unwrap()], false);
    assert_eq!(ran.code, 2);
}

#[test]
fn leave_deletes_the_model_list_and_its_floor() {
    let dir = TempDir::new();
    let state = paired(&dir);
    let mut catalog = Catalog::open(&state, root()).unwrap();
    catalog
        .offer(&answer(1, LATER, vec![model("m", b"m", GIB)]), at(0))
        .unwrap();
    let _ = catalog.offer(&answer(1, "2001-01-01T00:00:00.000Z", vec![]), at(978_307_200));
    ModelsDir::prepare(&state).unwrap();
    for name in ["model-list.seq", "model-list.json", "model-list.refusal", "models"] {
        assert!(state.join(name).exists(), "{name}");
    }
    let ran = cli(&["leave", "--state-dir", state.to_str().unwrap(), "--yes"], false);
    assert_eq!(ran.code, 0, "{}", ran.err);
    for name in ["model-list.seq", "model-list.json", "model-list.refusal", "models"] {
        assert!(!state.join(name).exists(), "{name} is still there");
    }
    assert!(ran.out.contains("model list"), "{}", ran.out);
}

#[test]
fn a_stop_ends_a_download_and_leaves_nothing() {
    let dir = TempDir::new();
    let state = paired(&dir);
    let content = vec![1u8; 2 * 1024 * 1024];
    let listed = model("m", &content, GIB);
    let list_answer = answer(1, LATER, vec![listed.clone()]);
    // The stop comes once the file host has been asked: the download loop, not the panel request, sees it.
    let stop = Arc::new(AtomicBool::new(false));
    let setter = Arc::clone(&stop);
    let served = content.clone();
    let host = Server::start(Box::new(move |_| {
        setter.store(true, std::sync::atomic::Ordering::Relaxed);
        ok(&served)
    }));
    let url = format!("{}/blob?{ADDRESS_SECRET}", host.origin);
    let panel = Server::start(Box::new(move |_| {
        ok(serde_json::json!({ "url": url }).to_string().as_bytes())
    }));
    let client = client(&panel);
    let mut catalog = Catalog::open(&state, root()).unwrap();
    catalog.offer(&list_answer, at(0)).unwrap();
    let models = ModelsDir::prepare(&state).unwrap();
    let error = client
        .ensure(
            &worker_key(&state),
            WORKER_ID,
            catalog.held().unwrap(),
            &listed,
            &models,
            Settings::default().disk_quota,
            &stop,
        )
        .unwrap_err();
    assert!(matches!(error, DownloadError::Stopped), "{error:?}");
    assert_eq!(host.seen().len(), 1);
    assert_eq!(models_listing(&state), Vec::<String>::new());

    // Set before anything, it stops before the panel is asked.
    let error = client
        .ensure(
            &worker_key(&state),
            WORKER_ID,
            catalog.held().unwrap(),
            &listed,
            &models,
            Settings::default().disk_quota,
            &AtomicBool::new(true),
        )
        .unwrap_err();
    assert!(matches!(error, DownloadError::Fetch(FetchError::Stopped)), "{error:?}");
    assert_eq!(panel.seen().len(), 1);
}

#[test]
fn a_redirect_from_the_panel_is_not_followed_and_takes_no_signed_header_elsewhere() {
    let dir = TempDir::new();
    let state = paired(&dir);
    let listed = model("m", b"weights", GIB);
    let list_answer = answer(1, LATER, vec![listed.clone()]);
    let elsewhere = Server::start(Box::new(|_| ok(b"{}")));
    let target = format!("{}/caught", elsewhere.origin);
    let panel = Server::start(Box::new(move |_| Reply {
        status: 302,
        headers: vec![("Location".to_owned(), target.clone())],
        ..ok(b"")
    }));
    let client = ModelClient::new(&panel.origin, true, fast()).unwrap();
    let key = worker_key(&state);
    assert_eq!(
        client.fetch_list(&key, WORKER_ID, &AtomicBool::new(false)),
        Err(FetchError::Answered(302))
    );
    let mut catalog = Catalog::open(&state, root()).unwrap();
    catalog.offer(&list_answer, at(0)).unwrap();
    let models = ModelsDir::prepare(&state).unwrap();
    let error = client
        .ensure(
            &key,
            WORKER_ID,
            catalog.held().unwrap(),
            &listed,
            &models,
            Settings::default().disk_quota,
            &AtomicBool::new(false),
        )
        .unwrap_err();
    assert!(
        matches!(error, DownloadError::Fetch(FetchError::Answered(302))),
        "{error:?}"
    );
    assert_eq!(panel.seen().len(), 2);
    assert!(
        elsewhere.seen().is_empty(),
        "a signed request was followed to another host"
    );
}

#[test]
fn a_file_host_that_goes_silent_is_given_up_and_leaves_nothing() {
    let dir = TempDir::new();
    let state = paired(&dir);
    let content = vec![3u8; 64];
    let listed = model("m", &content, GIB);
    let list_answer = answer(1, LATER, vec![listed.clone()]);
    // Headers and half the file, then silence with the connection open.
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let host = format!("http://127.0.0.1:{}", listener.local_addr().unwrap().port());
    std::thread::spawn(move || {
        let mut held = Vec::new();
        for stream in listener.incoming() {
            let Ok(mut stream) = stream else { return };
            let mut reader = BufReader::new(stream.try_clone().unwrap());
            let mut line = String::new();
            while reader.read_line(&mut line).unwrap_or(0) > 2 {
                line.clear();
            }
            let _ = write!(stream, "HTTP/1.1 200 X\r\nContent-Length: 64\r\n\r\n");
            let _ = stream.write_all(&[3u8; 32]);
            let _ = stream.flush();
            held.push(stream);
        }
    });
    let url = format!("{host}/blob?{ADDRESS_SECRET}");
    let fakes = fakes(list_answer.clone(), ok(b""), Some(url));
    let client = ModelClient::new(
        &fakes.panel.origin,
        true,
        Limits {
            stall: Duration::from_millis(300),
            ..fast()
        },
    )
    .unwrap();
    let mut catalog = Catalog::open(&state, root()).unwrap();
    catalog.offer(&list_answer, at(0)).unwrap();
    let models = ModelsDir::prepare(&state).unwrap();
    let error = client
        .ensure(
            &worker_key(&state),
            WORKER_ID,
            catalog.held().unwrap(),
            &listed,
            &models,
            Settings::default().disk_quota,
            &AtomicBool::new(false),
        )
        .unwrap_err();
    assert!(matches!(error, DownloadError::TooSlow), "{error:?}");
    assert!(!format!("{error} {error:?}").contains(ADDRESS_SECRET));
    assert_eq!(models_listing(&state), Vec::<String>::new());
}

#[test]
fn a_panel_that_trickles_its_answer_is_given_up_after_the_whole_request_limit() {
    let dir = TempDir::new();
    let state = paired(&dir);
    // Headers at once, then one byte of the body every 100 ms: each read is quick, the whole answer is not.
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let origin = format!("http://127.0.0.1:{}", listener.local_addr().unwrap().port());
    std::thread::spawn(move || {
        for stream in listener.incoming() {
            let Ok(mut stream) = stream else { return };
            std::thread::spawn(move || {
                let mut reader = BufReader::new(stream.try_clone().unwrap());
                let mut line = String::new();
                while reader.read_line(&mut line).unwrap_or(0) > 2 {
                    line.clear();
                }
                let _ = write!(stream, "HTTP/1.1 200 X\r\nContent-Length: 1000\r\n\r\n");
                for _ in 0..1000 {
                    if stream.write_all(b" ").and_then(|()| stream.flush()).is_err() {
                        return;
                    }
                    std::thread::sleep(Duration::from_millis(100));
                }
            });
        }
    });
    let limits = Limits {
        panel_request: Duration::from_millis(700),
        ..fast()
    };
    let client = ModelClient::new(&origin, true, limits).unwrap();
    let started = std::time::Instant::now();
    let result = client.fetch_list(&worker_key(&state), WORKER_ID, &AtomicBool::new(false));
    assert_eq!(result, Err(FetchError::TooSlow));
    assert!(started.elapsed() < Duration::from_secs(3), "{:?}", started.elapsed());

    // A stop set meanwhile ends the wait too.
    let stop = Arc::new(AtomicBool::new(false));
    let setter = Arc::clone(&stop);
    std::thread::spawn(move || {
        std::thread::sleep(Duration::from_millis(250));
        setter.store(true, std::sync::atomic::Ordering::Relaxed);
    });
    let patient = ModelClient::new(
        &origin,
        true,
        Limits {
            panel_request: Duration::from_secs(60),
            ..fast()
        },
    )
    .unwrap();
    let started = std::time::Instant::now();
    assert_eq!(
        patient.fetch_list(&worker_key(&state), WORKER_ID, &stop),
        Err(FetchError::Stopped)
    );
    assert!(started.elapsed() < Duration::from_secs(3), "{:?}", started.elapsed());
}
