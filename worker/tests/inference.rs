// SPDX-License-Identifier: AGPL-3.0-or-later
//! The model process (`spec/worker.md` section 8) and the memory budget.
//!
//! The model process here is `examples/fake-llama-server.rs`, copied to `bin/llama-server` in a fresh state
//! directory, whose digest is written into a test pin. Its behaviour comes from the model file the tests write (see
//! that example), and every start leaves a record of its arguments and environment.
#![allow(clippy::unwrap_used, clippy::expect_used, clippy::panic, clippy::indexing_slicing)]

use std::io;
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::time::{Duration, Instant};

use serde_json::Value;
use sha2::{Digest, Sha256};
use spacegoat_worker::budget::{Budget, MemoryReader, SystemMemory};
use spacegoat_worker::inference::{
    BIN_DIR, NotAdmitted, NotStartable, PLATFORMS, Pin, SERVER_FILE, SOCKET_FILE, Status, Supervisor, Timing,
    current_platform, verify_binary,
};
use spacegoat_worker::models::Model;
use spacegoat_worker::statedir::{MODEL_PID_FILE, MODELS_DIR};

/// A private directory (0700) under the system temporary directory, removed on drop. Its name is short: the model
/// process's socket lives in it, and a socket's path has a length limit (about 104 bytes on macOS).
struct TempDir(PathBuf);

impl TempDir {
    fn new() -> Self {
        let mut random = [0u8; 4];
        getrandom::fill(&mut random).unwrap();
        let name: String = random.iter().map(|b| format!("{b:02x}")).collect();
        let path = std::env::temp_dir().join(format!("sgw-{name}"));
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

fn sha256_hex(data: &[u8]) -> String {
    Sha256::digest(data).iter().map(|b| format!("{b:02x}")).collect()
}

/// The fake server binary cargo built for this test run: `examples/fake-llama-server` in the profile directory,
/// found from this test's own path (`target/<profile>/deps/` with the toolchain pinned here, deeper with newer cargo's
/// build directory layout).
fn fake_binary() -> PathBuf {
    let test = std::env::current_exe().unwrap();
    test.ancestors()
        .skip(1)
        .map(|dir| dir.join("examples").join("fake-llama-server"))
        .find(|path| path.is_file())
        .unwrap_or_else(|| panic!("examples/fake-llama-server was not built beside {}", test.display()))
}

/// A pin that names `digest` for the platform this runs on and none for the others.
fn pin_text(digest: &str) -> String {
    let mut text = String::from("# a test pin\nformat 1\nversion b1\n");
    for platform in PLATFORMS {
        let value = if platform == current_platform() { digest } else { "-" };
        text.push_str(&format!("{platform} {value}\n"));
    }
    text
}

struct Setup {
    _dir: TempDir,
    state: PathBuf,
    records: PathBuf,
    pin: Pin,
    model: Model,
}

/// A state directory with `bin/llama-server` (the fake, 0700) and a model whose bytes tell the fake what to do.
fn setup(behaviour: Value) -> Setup {
    let dir = TempDir::new();
    let state = dir.0.join("s");
    let records = dir.0.join("r");
    for path in [&state, &records] {
        std::fs::create_dir(path).unwrap();
        std::fs::set_permissions(path, std::fs::Permissions::from_mode(0o700)).unwrap();
    }
    let bin = state.join(BIN_DIR);
    std::fs::create_dir(&bin).unwrap();
    std::fs::set_permissions(&bin, std::fs::Permissions::from_mode(0o700)).unwrap();
    let server = bin.join(SERVER_FILE);
    std::fs::copy(fake_binary(), &server).unwrap();
    std::fs::set_permissions(&server, std::fs::Permissions::from_mode(0o700)).unwrap();
    let pin = Pin::parse(&pin_text(&sha256_hex(&std::fs::read(&server).unwrap()))).unwrap();

    let mut behaviour = behaviour;
    behaviour["record"] = Value::String(records.to_str().unwrap().to_owned());
    let content = serde_json::to_vec(&behaviour).unwrap();
    let models = state.join(MODELS_DIR);
    std::fs::create_dir(&models).unwrap();
    std::fs::set_permissions(&models, std::fs::Permissions::from_mode(0o700)).unwrap();
    let sha256 = sha256_hex(&content);
    std::fs::write(models.join(&sha256), &content).unwrap();
    let model = Model {
        name: "fake-model".to_owned(),
        sha256,
        bytes: content.len() as u64,
        license: "apache-2.0".to_owned(),
        min_memory_bytes: 1024 * 1024,
        n_ctx: 16384,
    };
    Setup {
        _dir: dir,
        state,
        records,
        pin,
        model,
    }
}

/// Memory readings a test sets by hand.
#[derive(Default)]
struct Readings {
    resident: AtomicU64,
    free: AtomicU64,
    unreadable: AtomicBool,
}

impl MemoryReader for Readings {
    fn resident_bytes(&self, _pid: u32) -> io::Result<u64> {
        if self.unreadable.load(Ordering::SeqCst) {
            return Err(io::Error::other("unreadable"));
        }
        Ok(self.resident.load(Ordering::SeqCst))
    }

    fn free_bytes(&self) -> io::Result<u64> {
        Ok(self.free.load(Ordering::SeqCst))
    }
}

fn readings(resident: u64, free: u64) -> Arc<Readings> {
    let readings = Readings::default();
    readings.resident.store(resident, Ordering::SeqCst);
    readings.free.store(free, Ordering::SeqCst);
    Arc::new(readings)
}

const GIB: u64 = 1024 * 1024 * 1024;

fn budget(memory: u64, floor: u64) -> Budget {
    Budget {
        memory_bytes: memory,
        free_floor_bytes: floor,
    }
}

/// The contract's timing, made short.
fn fast() -> Timing {
    Timing {
        poll: Duration::from_millis(20),
        health_timeout: Duration::from_millis(500),
        load_timeout: Duration::from_secs(5),
        backoff_base: Duration::from_millis(200),
        backoff_cap: Duration::from_millis(800),
        stable: Duration::from_secs(60),
        watch_every: Duration::from_millis(200),
        watch_timeout: Duration::from_millis(500),
    }
}

fn start(setup: &Setup, budget: Budget, reader: Arc<dyn MemoryReader>) -> Supervisor {
    Supervisor::start(&setup.state, &setup.pin, setup.model.clone(), 1, budget, reader, fast()).unwrap()
}

/// Wait until `check` holds, at most `limit`.
fn wait_for(limit: Duration, mut check: impl FnMut() -> bool) -> bool {
    let deadline = Instant::now() + limit;
    while Instant::now() < deadline {
        if check() {
            return true;
        }
        std::thread::sleep(Duration::from_millis(10));
    }
    check()
}

fn is_ready(supervisor: &Supervisor) -> bool {
    matches!(supervisor.status(), Status::Ready { .. })
}

fn reason(supervisor: &Supervisor) -> String {
    match supervisor.status() {
        Status::NotReady { reason } => reason,
        Status::Ready { .. } => String::new(),
    }
}

/// The starts the fake recorded, oldest first.
fn starts(records: &Path) -> Vec<Value> {
    let mut found: Vec<Value> = std::fs::read_dir(records)
        .unwrap()
        .filter(|entry| {
            entry
                .as_ref()
                .is_ok_and(|entry| entry.file_name().to_string_lossy().starts_with("start-"))
        })
        .map(|entry| serde_json::from_slice(&std::fs::read(entry.unwrap().path()).unwrap()).unwrap())
        .collect();
    found.sort_by_key(|start| start["atMs"].as_u64().unwrap());
    found
}

fn alive(pid: u64) -> bool {
    std::process::Command::new("/bin/ps")
        .args(["-o", "pid=", "-p", &pid.to_string()])
        .env_clear()
        .output()
        .map(|out| out.status.success() && !String::from_utf8_lossy(&out.stdout).trim().is_empty())
        .unwrap_or(false)
}

/// Run the worker's binary.
fn worker(args: &[&str]) -> std::process::Output {
    std::process::Command::new(env!("CARGO_BIN_EXE_spacegoat-worker"))
        .args(args)
        .output()
        .unwrap()
}

/// Run the worker's binary in `dir`.
fn worker_in(dir: &Path, args: &[&str]) -> std::process::Output {
    std::process::Command::new(env!("CARGO_BIN_EXE_spacegoat-worker"))
        .args(args)
        .current_dir(dir)
        .output()
        .unwrap()
}

/// A request to the model process through the endpoint the supervisor hands out, with or without its key.
fn get(supervisor: &Supervisor, path: &str, with_key: bool) -> u16 {
    let endpoint = supervisor.endpoint().expect("an endpoint while ready");
    let client = endpoint.client(Duration::from_secs(5)).unwrap();
    let mut request = client.get(endpoint.url(path));
    if with_key {
        request = request.header(reqwest::header::AUTHORIZATION, endpoint.authorization());
    }
    request.send().unwrap().status().as_u16()
}

#[test]
fn the_model_process_listens_only_on_its_socket_and_takes_a_fresh_key_from_its_environment() {
    let setup = setup(serde_json::json!({ "loadMs": 150 }));
    let supervisor = start(&setup, budget(8 * GIB, 0), readings(10, 10 * GIB));
    assert!(
        wait_for(Duration::from_secs(5), || is_ready(&supervisor)),
        "{}",
        reason(&supervisor)
    );
    assert_eq!(
        supervisor.status(),
        Status::Ready {
            model: setup.model.sha256.clone(),
            slots: 1,
            ctx: 16384
        }
    );

    let recorded = starts(&setup.records);
    assert_eq!(recorded.len(), 1);
    let first = &recorded[0];
    let socket = setup.state.join(SOCKET_FILE);
    let model_path = setup.state.join(MODELS_DIR).join(&setup.model.sha256);
    let expected: Vec<String> = [
        "--host",
        socket.to_str().unwrap(),
        "--model",
        model_path.to_str().unwrap(),
        "--ctx-size",
        "16384",
        "--parallel",
        "1",
        "--no-kv-unified",
        "--jinja",
        "--no-webui",
        "--offline",
        "--log-disable",
    ]
    .iter()
    .map(|s| (*s).to_owned())
    .collect();
    let args: Vec<String> = first["args"]
        .as_array()
        .unwrap()
        .iter()
        .map(|a| a.as_str().unwrap().to_owned())
        .collect();
    assert_eq!(args, expected);
    assert!(!args.iter().any(|arg| arg.contains("0.0.0.0") || arg == "--port"));

    // The environment holds the key and nothing else: no LLAMA_ARG_* of the worker's environment reaches the child.
    let env = first["env"].as_object().unwrap();
    assert_eq!(env.keys().collect::<Vec<_>>(), vec!["LLAMA_API_KEY"]);
    let key = env["LLAMA_API_KEY"].as_str().unwrap().to_owned();
    assert_eq!(key.len(), 64);
    assert!(key.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b)));
    assert!(!args.iter().any(|arg| arg.contains(&key)));

    // The endpoint carries that key; the socket answers with it and refuses without it.
    let endpoint = supervisor.endpoint().unwrap();
    assert_eq!(endpoint.authorization().as_bytes(), format!("Bearer {key}").as_bytes());
    assert!(!format!("{endpoint:?}").contains(&key));
    assert_eq!(endpoint.socket(), socket.as_path());
    assert_eq!(get(&supervisor, "/v1/models", true), 200);
    assert_eq!(get(&supervisor, "/v1/models", false), 401);
    assert!(!format!("{:?}", supervisor.status()).contains(&key));

    // `status`, run while the process is up, takes the state directory with `bin/` and the socket in it, says why
    // the binary this build pins would not run, and shows no key.
    let shown = worker(&["status", "--state-dir", setup.state.to_str().unwrap()]);
    assert!(shown.status.success(), "{}", String::from_utf8_lossy(&shown.stderr));
    let out = String::from_utf8(shown.stdout).unwrap();
    assert!(!out.contains(&key));
    let value: Value = serde_json::from_str(&out).unwrap();
    assert!(value["modelProcess"].is_string(), "{out}");

    // Stopped: the child is gone with its socket, and the next start has another key.
    let pid = first["pid"].as_u64().unwrap();
    supervisor.stop();
    assert!(wait_for(Duration::from_secs(2), || !alive(pid)));
    assert!(std::fs::symlink_metadata(&socket).is_err());
    let again = start(&setup, budget(8 * GIB, 0), readings(10, 10 * GIB));
    assert!(
        wait_for(Duration::from_secs(5), || is_ready(&again)),
        "{}",
        reason(&again)
    );
    let recorded = starts(&setup.records);
    assert_eq!(recorded.len(), 2);
    let second_key = recorded[1]["env"]["LLAMA_API_KEY"].as_str().unwrap();
    assert_ne!(second_key, key);
    let second_pid = recorded[1]["pid"].as_u64().unwrap();
    drop(again);
    assert!(wait_for(Duration::from_secs(2), || !alive(second_pid)));
}

#[test]
fn a_binary_whose_digest_is_not_the_pinned_one_is_never_started() {
    let mut setup = setup(serde_json::json!({}));
    let run = |setup: &Setup| {
        Supervisor::start(
            &setup.state,
            &setup.pin,
            setup.model.clone(),
            1,
            budget(8 * GIB, 0),
            readings(10, 10 * GIB),
            fast(),
        )
    };

    // Another digest.
    setup.pin = Pin::parse(&pin_text(&"ab".repeat(32))).unwrap();
    let refused = run(&setup).expect_err("refused");
    assert!(matches!(refused, NotStartable::DigestMismatch { .. }), "{refused:?}");
    assert!(
        refused.to_string().contains("does not match the pinned digest"),
        "{refused}"
    );

    // No digest for this platform: never started, said in plain words.
    setup.pin = Pin::parse(&pin_text("-")).unwrap();
    let refused = run(&setup).expect_err("refused");
    assert!(matches!(refused, NotStartable::NotPinned { .. }), "{refused:?}");
    assert!(
        refused
            .to_string()
            .contains(&format!("no llama-server release is pinned for {}", current_platform())),
        "{refused}"
    );

    // The right digest, but a file others may write, a link, or nothing.
    let server = setup.state.join(BIN_DIR).join(SERVER_FILE);
    setup.pin = Pin::parse(&pin_text(&sha256_hex(&std::fs::read(&server).unwrap()))).unwrap();
    std::fs::set_permissions(&server, std::fs::Permissions::from_mode(0o720)).unwrap();
    let refused = run(&setup).expect_err("refused");
    assert!(refused.to_string().contains("writable by others"), "{refused}");
    std::fs::set_permissions(&server, std::fs::Permissions::from_mode(0o700)).unwrap();
    let real = setup.state.join("real-server");
    std::fs::rename(&server, &real).unwrap();
    std::os::unix::fs::symlink(&real, &server).unwrap();
    let refused = run(&setup).expect_err("refused");
    assert!(refused.to_string().contains("not a regular file"), "{refused}");
    std::fs::remove_file(&server).unwrap();
    let refused = run(&setup).expect_err("refused");
    assert!(matches!(refused, NotStartable::Missing { .. }), "{refused:?}");

    // A model over the budget is refused before anything runs.
    std::fs::rename(&real, &server).unwrap();
    let refused = Supervisor::start(
        &setup.state,
        &setup.pin,
        setup.model.clone(),
        1,
        budget(setup.model.min_memory_bytes - 1, 0),
        readings(10, 10 * GIB),
        fast(),
    )
    .expect_err("refused");
    assert!(matches!(refused, NotStartable::OverBudget { .. }), "{refused:?}");

    // Nothing of the above started the process.
    assert!(starts(&setup.records).is_empty());

    // And the right one starts.
    let supervisor = run(&setup).unwrap();
    assert!(
        wait_for(Duration::from_secs(5), || is_ready(&supervisor)),
        "{}",
        reason(&supervisor)
    );
    assert_eq!(starts(&setup.records).len(), 1);
}

#[test]
fn over_the_budget_readiness_is_withdrawn_and_the_model_unloaded_for_good() {
    let setup = setup(serde_json::json!({}));
    let reader = readings(GIB, 10 * GIB);
    let supervisor = start(&setup, budget(2 * GIB, 0), reader.clone());
    assert!(
        wait_for(Duration::from_secs(5), || is_ready(&supervisor)),
        "{}",
        reason(&supervisor)
    );
    let pid = starts(&setup.records)[0]["pid"].as_u64().unwrap();

    // At the budget is within it.
    reader.resident.store(2 * GIB, Ordering::SeqCst);
    std::thread::sleep(Duration::from_millis(200));
    assert!(is_ready(&supervisor));

    // An unreadable reading withdraws readiness and keeps the process; a good one gives it back.
    reader.unreadable.store(true, Ordering::SeqCst);
    assert!(wait_for(Duration::from_secs(2), || !is_ready(&supervisor)));
    assert!(
        reason(&supervisor).contains("cannot be read"),
        "{}",
        reason(&supervisor)
    );
    assert!(supervisor.endpoint().is_none());
    assert!(alive(pid));
    reader.unreadable.store(false, Ordering::SeqCst);
    assert!(wait_for(Duration::from_secs(2), || is_ready(&supervisor)));

    // One byte over: not ready, the process stopped, and it is not started again.
    reader.resident.store(2 * GIB + 1, Ordering::SeqCst);
    assert!(wait_for(Duration::from_secs(2), || !is_ready(&supervisor)));
    assert!(supervisor.endpoint().is_none());
    assert!(supervisor.admit().is_err());
    // Readiness goes first ("being stopped"), then the reason is the budget.
    assert!(
        wait_for(Duration::from_secs(2), || reason(&supervisor).contains("memory budget")),
        "{}",
        reason(&supervisor)
    );
    assert!(wait_for(Duration::from_secs(2), || !alive(pid)));
    assert!(supervisor.child_pid().is_none());
    std::thread::sleep(fast().backoff_cap * 2);
    assert_eq!(starts(&setup.records).len(), 1);
    assert!(!is_ready(&supervisor));
}

#[test]
fn the_real_reader_sees_a_child_that_grows_past_the_budget() {
    // 192 MiB written after the process is ready, against a 96 MiB budget, read by the system's own counters.
    let setup = setup(serde_json::json!({ "growBytes": 192 * 1024 * 1024, "growAfterMs": 400 }));
    let supervisor = start(&setup, budget(96 * 1024 * 1024, 0), Arc::new(SystemMemory));
    assert!(
        wait_for(Duration::from_secs(5), || is_ready(&supervisor)),
        "{}",
        reason(&supervisor)
    );
    let pid = starts(&setup.records)[0]["pid"].as_u64().unwrap();
    assert!(
        wait_for(Duration::from_secs(15), || reason(&supervisor)
            .contains("memory budget")),
        "{}",
        reason(&supervisor)
    );
    assert!(wait_for(Duration::from_secs(2), || !alive(pid)));

    // The system's free memory is a number this machine has.
    let free = SystemMemory.free_bytes().unwrap();
    assert!(free > 0);
}

#[test]
fn no_job_is_admitted_while_free_memory_is_under_the_floor_or_the_model_is_not_ready() {
    let setup = setup(serde_json::json!({ "loadMs": 300 }));
    let reader = readings(GIB, 500);
    let supervisor = start(&setup, budget(8 * GIB, 1000), reader.clone());

    // Still loading: not admitted, whatever the memory.
    assert!(matches!(supervisor.admit(), Err(NotAdmitted::NotReady(_))));
    assert!(
        wait_for(Duration::from_secs(5), || is_ready(&supervisor)),
        "{}",
        reason(&supervisor)
    );

    // Under the floor: no job; at it and over: a job, with the endpoint to send it to.
    let refused = supervisor.admit().expect_err("refused");
    assert!(
        matches!(refused, NotAdmitted::LowMemory { free: 500, floor: 1000 }),
        "{refused:?}"
    );
    assert!(refused.to_string().contains("free memory"), "{refused}");
    reader.free.store(1000, Ordering::SeqCst);
    let endpoint = supervisor.admit().unwrap();
    assert_eq!(endpoint.socket(), setup.state.join(SOCKET_FILE).as_path());
    reader.free.store(999, Ordering::SeqCst);
    assert!(supervisor.admit().is_err());
}

#[test]
fn a_crashed_model_process_is_started_again_after_a_growing_back_off() {
    // Each start lives 150 ms, then exits as a crash.
    let setup = setup(serde_json::json!({ "exitAfterMs": 150 }));
    let supervisor = start(&setup, budget(8 * GIB, 0), readings(10, 10 * GIB));
    assert!(wait_for(Duration::from_secs(10), || starts(&setup.records).len() >= 4));

    let recorded = starts(&setup.records);
    let at: Vec<u64> = recorded.iter().map(|s| s["atMs"].as_u64().unwrap()).collect();
    let pids: Vec<u64> = recorded.iter().map(|s| s["pid"].as_u64().unwrap()).collect();
    assert!(pids.windows(2).all(|pair| pair[0] != pair[1]));
    // 150 ms of life, then 200, 400 and 800 ms of back-off (the cap), each with at most a quarter added.
    for (index, wait) in [200u64, 400, 800].iter().enumerate() {
        let gap = at[index + 1] - at[index];
        assert!(gap >= 150 + wait, "gap {index} was {gap} ms");
        assert!(gap < 150 + wait + wait / 4 + 600, "gap {index} was {gap} ms");
    }
    // Between starts it says why and when.
    assert!(
        wait_for(Duration::from_secs(3), || {
            let why = reason(&supervisor);
            why.contains("the model process exited") && why.contains("starting it again in")
        }),
        "{}",
        reason(&supervisor)
    );

    // This process is alive and in charge: a stop ends the loop and the last child.
    supervisor.stop();
    let last = *pids.last().unwrap();
    assert!(wait_for(Duration::from_secs(2), || !alive(last)));
    let count = starts(&setup.records).len();
    std::thread::sleep(Duration::from_secs(1));
    assert_eq!(starts(&setup.records).len(), count);
}

#[test]
fn leave_removes_a_socket_left_behind_and_keeps_the_binary() {
    let setup = setup(serde_json::json!({}));
    let socket = setup.state.join(SOCKET_FILE);
    drop(std::os::unix::net::UnixListener::bind(&socket).unwrap());
    assert!(std::fs::symlink_metadata(&socket).is_ok());
    let left = worker(&["leave", "--state-dir", setup.state.to_str().unwrap(), "--yes"]);
    assert!(left.status.success(), "{}", String::from_utf8_lossy(&left.stderr));
    assert!(std::fs::symlink_metadata(&socket).is_err());
    assert!(setup.state.join(BIN_DIR).join(SERVER_FILE).is_file());

    // A file of another kind at the socket's name is a person's to look at: `leave` stops there.
    std::fs::write(&socket, b"not a socket").unwrap();
    let left = worker(&["leave", "--state-dir", setup.state.to_str().unwrap(), "--yes"]);
    assert!(!left.status.success());
    assert!(String::from_utf8_lossy(&left.stderr).contains("is not a socket"));
    assert!(socket.is_file());
}

#[test]
fn a_state_directory_too_deep_for_a_socket_is_refused_in_plain_words() {
    let setup = setup(serde_json::json!({}));
    let deep = setup.state.join("d".repeat(120));
    let refused = Supervisor::start(
        &deep,
        &setup.pin,
        setup.model.clone(),
        1,
        budget(8 * GIB, 0),
        readings(10, 10 * GIB),
        fast(),
    )
    .expect_err("refused");
    assert!(matches!(refused, NotStartable::SocketPathTooLong { .. }), "{refused:?}");
    assert!(refused.to_string().contains("shorter path"), "{refused}");
    assert!(starts(&setup.records).is_empty());
}

#[test]
fn the_back_off_starts_from_its_base_again_once_a_process_was_ready_long_enough() {
    // Each start is ready at once and lives 400 ms, well over `stable` here: every crash follows a stable run, so
    // every wait is the base (1 s, at most a quarter added), never the doubled 2 s. The base is long next to the
    // time a start itself takes on a busy machine (spawning, the first health answer, seeing the exit): a doubled
    // wait stays told apart from one base wait with that time added.
    let setup = setup(serde_json::json!({ "exitAfterMs": 400 }));
    let timing = Timing {
        stable: Duration::from_millis(60),
        backoff_base: Duration::from_secs(1),
        backoff_cap: Duration::from_secs(4),
        ..fast()
    };
    let supervisor = Supervisor::start(
        &setup.state,
        &setup.pin,
        setup.model.clone(),
        1,
        budget(8 * GIB, 0),
        readings(10, 10 * GIB),
        timing,
    )
    .unwrap();
    assert!(wait_for(Duration::from_secs(20), || starts(&setup.records).len() >= 4));
    supervisor.stop();
    let at: Vec<u64> = starts(&setup.records)
        .iter()
        .map(|s| s["atMs"].as_u64().unwrap())
        .collect();
    for index in 0..3 {
        let gap = at[index + 1] - at[index];
        assert!(gap >= 400 + 1000, "gap {index} was {gap} ms");
        // Under 400 + 2000: a back-off that had doubled even once would be over this.
        assert!(gap < 400 + 2000, "gap {index} was {gap} ms");
    }
}

#[test]
fn a_model_process_left_running_is_named_and_never_started_beside() {
    let setup = setup(serde_json::json!({}));
    let socket = setup.state.join(SOCKET_FILE);
    let pid_file = setup.state.join(MODEL_PID_FILE);
    let run = |setup: &Setup| {
        Supervisor::start(
            &setup.state,
            &setup.pin,
            setup.model.clone(),
            1,
            budget(8 * GIB, 0),
            readings(10, 10 * GIB),
            fast(),
        )
    };

    // Something answers on the socket, and llama.pid names it: refused, named, nothing removed or started.
    let left = std::os::unix::net::UnixListener::bind(&socket).unwrap();
    std::fs::write(&pid_file, b"12345\n").unwrap();
    let refused = run(&setup).expect_err("refused");
    assert_eq!(refused, NotStartable::LeftRunning { pid: Some(12345) });
    assert!(refused.to_string().contains("kill 12345"), "{refused}");
    assert!(std::os::unix::net::UnixStream::connect(&socket).is_ok());
    assert!(pid_file.is_file());

    // `status`, with no worker running, names it; `leave` deletes nothing and names it.
    let shown = worker(&["status", "--state-dir", setup.state.to_str().unwrap()]);
    let value: Value = serde_json::from_slice(&shown.stdout).unwrap();
    assert!(
        value["modelProcessLeft"].as_str().unwrap().contains("process 12345"),
        "{value}"
    );
    let left_out = worker(&["leave", "--state-dir", setup.state.to_str().unwrap(), "--yes"]);
    assert!(!left_out.status.success());
    let said = String::from_utf8_lossy(&left_out.stderr);
    assert!(said.contains("nothing was deleted") && said.contains("12345"), "{said}");
    assert!(setup.state.join(MODELS_DIR).join(&setup.model.sha256).is_file());
    assert!(std::os::unix::net::UnixStream::connect(&socket).is_ok());

    // Without llama.pid it is still refused, and says it cannot name it.
    std::fs::remove_file(&pid_file).unwrap();
    let refused = run(&setup).expect_err("refused");
    assert_eq!(refused, NotStartable::LeftRunning { pid: None });

    // Once it is gone, the socket left is stale: removed with a stale llama.pid, and the model starts. llama.pid
    // then names the worker's own process while it runs, and is removed when it is reaped.
    drop(left);
    std::fs::write(&pid_file, b"12345\n").unwrap();
    let supervisor = run(&setup).unwrap();
    assert!(
        wait_for(Duration::from_secs(5), || is_ready(&supervisor)),
        "{}",
        reason(&supervisor)
    );
    let child = starts(&setup.records)[0]["pid"].as_u64().unwrap();
    assert_eq!(std::fs::read_to_string(&pid_file).unwrap(), format!("{child}\n"));
    assert_eq!(
        std::fs::metadata(&pid_file).unwrap().permissions().mode() & 0o777,
        0o600
    );
    supervisor.stop();
    assert!(std::fs::symlink_metadata(&pid_file).is_err());
    assert!(std::fs::symlink_metadata(&socket).is_err());
}

#[test]
fn a_process_that_takes_the_socket_between_starts_stops_the_restarts() {
    let setup = setup(serde_json::json!({ "exitAfterMs": 150 }));
    let supervisor = start(&setup, budget(8 * GIB, 0), readings(10, 10 * GIB));
    assert!(
        wait_for(Duration::from_secs(5), || reason(&supervisor)
            .contains("starting it again in")),
        "{}",
        reason(&supervisor)
    );
    let socket = setup.state.join(SOCKET_FILE);
    let other = std::os::unix::net::UnixListener::bind(&socket).unwrap();
    assert!(
        wait_for(Duration::from_secs(3), || reason(&supervisor)
            .contains("left by a worker that was killed")),
        "{}",
        reason(&supervisor)
    );
    let count = starts(&setup.records).len();
    std::thread::sleep(fast().backoff_cap);
    assert_eq!(starts(&setup.records).len(), count);
    supervisor.stop();
    // The other process's socket is never unlinked, not even when the supervisor ends.
    assert!(std::os::unix::net::UnixStream::connect(&socket).is_ok());
    drop(other);
}

#[test]
fn something_else_at_the_socket_s_name_or_a_linked_bin_is_refused_at_start() {
    let setup = setup(serde_json::json!({}));
    let run = |setup: &Setup| {
        Supervisor::start(
            &setup.state,
            &setup.pin,
            setup.model.clone(),
            1,
            budget(8 * GIB, 0),
            readings(10, 10 * GIB),
            fast(),
        )
    };
    let socket = setup.state.join(SOCKET_FILE);
    std::fs::write(&socket, b"x").unwrap();
    let refused = run(&setup).expect_err("refused");
    assert!(matches!(refused, NotStartable::SocketNameTaken { .. }), "{refused:?}");
    assert!(refused.to_string().contains("is not a socket"), "{refused}");
    assert!(socket.is_file());
    std::fs::remove_file(&socket).unwrap();

    // `bin/` a link to a directory that holds the right binary.
    let bin = setup.state.join(BIN_DIR);
    let elsewhere = setup.state.join("bin-real");
    std::fs::rename(&bin, &elsewhere).unwrap();
    std::os::unix::fs::symlink(&elsewhere, &bin).unwrap();
    let refused = run(&setup).expect_err("refused");
    assert!(
        refused.to_string().contains("is a link or not a directory"),
        "{refused}"
    );
    assert!(starts(&setup.records).is_empty());
}

#[test]
fn a_relative_state_directory_is_refused_by_the_supervisor_and_made_absolute_by_the_cli() {
    let setup = setup(serde_json::json!({}));
    let relative = Path::new("s");
    let refused = Supervisor::start(
        relative,
        &setup.pin,
        setup.model.clone(),
        1,
        budget(8 * GIB, 0),
        readings(10, 10 * GIB),
        fast(),
    )
    .expect_err("refused");
    assert_eq!(
        refused,
        NotStartable::RelativeStateDir {
            path: relative.to_path_buf()
        }
    );
    assert!(matches!(
        verify_binary(relative, &setup.pin),
        Err(NotStartable::RelativeStateDir { .. })
    ));

    // The command line takes a relative --state-dir as from where it is run: a leftover socket in it is found and
    // removed by `leave`.
    let parent = setup.state.parent().unwrap();
    drop(std::os::unix::net::UnixListener::bind(setup.state.join(SOCKET_FILE)).unwrap());
    let shown = worker_in(parent, &["status", "--state-dir", "s"]);
    assert!(shown.status.success(), "{}", String::from_utf8_lossy(&shown.stderr));
    let left = worker_in(parent, &["leave", "--state-dir", "s", "--yes"]);
    assert!(left.status.success(), "{}", String::from_utf8_lossy(&left.stderr));
    assert!(std::fs::symlink_metadata(setup.state.join(SOCKET_FILE)).is_err());
}

#[test]
fn a_ready_process_that_stops_answering_is_found_and_started_again() {
    // `/health` hangs 600 ms after each start: three misses in a row (every 200 ms, 300 ms each) end it.
    let setup = setup(serde_json::json!({"healthHangAfterMs": 600}));
    let supervisor = start(&setup, budget(8 * GIB, 0), readings(10, 10 * GIB));
    assert!(wait_for(Duration::from_secs(5), || is_ready(&supervisor)));
    let first = supervisor.child_pid().unwrap();
    assert!(
        wait_for(Duration::from_secs(10), || reason(&supervisor)
            .contains("stopped answering")),
        "{}",
        reason(&supervisor)
    );
    assert!(wait_for(Duration::from_secs(10), || starts(&setup.records).len() >= 2));
    assert!(wait_for(Duration::from_secs(5), || supervisor
        .child_pid()
        .is_some_and(|pid| pid != first)));
    supervisor.stop();
}

/// TEMPORARY measurement for the back-off flake: how long the pre-start binary check takes on this machine.
#[test]
fn zz_measure_restart_overhead() {
    let setup = setup(serde_json::json!({}));
    let size = std::fs::metadata(setup.state.join(BIN_DIR).join(SERVER_FILE))
        .unwrap()
        .len();
    let mut ms = Vec::new();
    for _ in 0..5 {
        let at = Instant::now();
        verify_binary(&setup.state, &setup.pin).unwrap();
        ms.push(at.elapsed().as_millis());
    }
    let at = Instant::now();
    let supervisor = start(&setup, budget(8 * GIB, 0), readings(10, 10 * GIB));
    assert!(wait_for(Duration::from_secs(10), || !starts(&setup.records).is_empty()));
    let first = at.elapsed().as_millis();
    supervisor.stop();
    panic!("MEASURE binary {size} bytes; verify_binary ms {ms:?}; start() to first record {first} ms");
}
