// SPDX-License-Identifier: AGPL-3.0-or-later
//! A stand-in for `llama-server`, for `tests/inference.rs` only: the tests copy this binary to `bin/llama-server`
//! and pin its digest in a test pin. It is never part of a release.
//!
//! It reads what to do from the file given as `--model` (the tests control the model's bytes), a JSON object:
//! - `record`: a directory; every start writes `start-<pid>.json` there with its arguments, its environment and the
//!   time, so a test can check how it was started;
//! - `loadMs`: `/health` answers 503 "Loading model" this long, then 200;
//! - `exitAfterMs`: the process exits (status 3) this long after it started, as a crash;
//! - `growBytes` and `growAfterMs`: that many bytes are allocated and written this long after the start, so the
//!   process's resident memory grows.
//!
//! It listens on the Unix socket given as `--host` (a path ending in `.sock`, as llama-server takes one) and answers
//! `GET /health` without a key, as llama-server does, and every other path only with `Authorization: Bearer <key>`,
//! the key being `LLAMA_API_KEY` from its environment.

use std::error::Error;
use std::io::{BufRead, BufReader, Write};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::PathBuf;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

fn main() -> Result<(), Box<dyn Error>> {
    let started = Instant::now();
    let args: Vec<String> = std::env::args().skip(1).collect();
    let value = |name: &str| {
        args.iter()
            .position(|arg| arg == name)
            .and_then(|at| args.get(at + 1))
            .cloned()
    };
    let socket = PathBuf::from(value("--host").ok_or("no --host")?);
    let model = PathBuf::from(value("--model").ok_or("no --model")?);
    let behaviour: serde_json::Value = serde_json::from_slice(&std::fs::read(&model)?)?;
    let number = |name: &str| behaviour.get(name).and_then(serde_json::Value::as_u64);

    if let Some(record) = behaviour.get("record").and_then(serde_json::Value::as_str) {
        let env: serde_json::Map<String, serde_json::Value> = std::env::vars()
            .map(|(name, value)| (name, serde_json::Value::String(value)))
            .collect();
        let at = SystemTime::now().duration_since(UNIX_EPOCH)?.as_millis();
        let entry = serde_json::json!({
            "pid": std::process::id(),
            "args": args,
            "env": env,
            "atMs": u64::try_from(at)?,
        });
        // Written under another name and renamed, so a test never reads half a record.
        let path = PathBuf::from(record).join(format!("start-{}.json", std::process::id()));
        let partial = PathBuf::from(record).join(format!(".partial-{}", std::process::id()));
        std::fs::write(&partial, serde_json::to_vec(&entry)?)?;
        std::fs::rename(&partial, path)?;
    }

    if let Some(after) = number("exitAfterMs") {
        std::thread::spawn(move || {
            std::thread::sleep(Duration::from_millis(after));
            std::process::exit(3);
        });
    }
    if let Some(bytes) = number("growBytes") {
        let after = number("growAfterMs").unwrap_or(0);
        std::thread::spawn(move || {
            std::thread::sleep(Duration::from_millis(after));
            let size = usize::try_from(bytes).unwrap_or(0);
            // Every byte written, and not the same byte, so no page stays shared or compresses to nothing.
            let held: Vec<u8> = (0..size).map(|i| (i % 251) as u8).collect();
            loop {
                std::hint::black_box(&held);
                std::thread::sleep(Duration::from_secs(1));
            }
        });
    }

    let key = std::env::var("LLAMA_API_KEY").unwrap_or_default();
    let load = Duration::from_millis(number("loadMs").unwrap_or(0));
    let listener = UnixListener::bind(&socket)?;
    for stream in listener.incoming() {
        let Ok(stream) = stream else { continue };
        let _ = answer(stream, &key, started.elapsed() >= load);
    }
    Ok(())
}

fn answer(stream: UnixStream, key: &str, loaded: bool) -> Result<(), Box<dyn Error>> {
    let mut reader = BufReader::new(stream.try_clone()?);
    let mut request_line = String::new();
    reader.read_line(&mut request_line)?;
    let mut authorized = false;
    loop {
        let mut line = String::new();
        if reader.read_line(&mut line)? == 0 || line == "\r\n" {
            break;
        }
        if let Some((name, value)) = line.trim_end().split_once(':')
            && name.eq_ignore_ascii_case("authorization")
            && !key.is_empty()
            && value.trim() == format!("Bearer {key}")
        {
            authorized = true;
        }
    }
    let path = request_line.split(' ').nth(1).unwrap_or("");
    let (status, body) = match path {
        "/health" if loaded => ("200 OK", r#"{"status":"ok"}"#),
        "/health" => (
            "503 Service Unavailable",
            r#"{"error":{"code":503,"message":"Loading model","type":"unavailable_error"}}"#,
        ),
        _ if authorized => ("200 OK", r#"{"ok":true}"#),
        _ => (
            "401 Unauthorized",
            r#"{"error":{"code":401,"message":"Invalid API Key"}}"#,
        ),
    };
    let mut stream = stream;
    write!(
        stream,
        "HTTP/1.1 {status}\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}",
        body.len()
    )?;
    stream.flush()?;
    Ok(())
}
