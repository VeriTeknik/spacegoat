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
//!   process's resident memory grows;
//! - `answer`: the `data:` values `POST /v1/chat/completions` streams (then `data: [DONE]`), each after
//!   `chunkDelayMs`; with `echo`, one more piece first, whose content is the last message's content reversed;
//!   `noDone` leaves `[DONE]` out; `failWhen`: a last message starting with it is answered 500 with that message in
//!   the body; `healthHangAfterMs`: `/health` stops answering this long after the start.
//!
//! Every completion request leaves `request-<n>.json` (its body and its `Authorization`) in `record`, and
//! `closed-<n>` once a write to its client failed (the client went away).
//!
//! It listens on the Unix socket given as `--host` (a path ending in `.sock`, as llama-server takes one) and answers
//! `GET /health` without a key, as llama-server does, and every other path only with `Authorization: Bearer <key>`,
//! the key being `LLAMA_API_KEY` from its environment.

use std::error::Error;
use std::io::{BufRead, BufReader, Read, Write};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::PathBuf;
use std::sync::atomic::{AtomicU64, Ordering};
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
    let health_hang = number("healthHangAfterMs").map(Duration::from_millis);
    let listener = UnixListener::bind(&socket)?;
    let behaviour = std::sync::Arc::new(behaviour);
    let requests = std::sync::Arc::new(AtomicU64::new(0));
    // One thread per connection, as llama-server serves `/health` while it streams an answer.
    for stream in listener.incoming() {
        let Ok(stream) = stream else { continue };
        let (key, behaviour, requests) = (key.clone(), behaviour.clone(), requests.clone());
        let loaded = started.elapsed() >= load;
        let hanging = health_hang.is_some_and(|after| started.elapsed() >= after);
        std::thread::spawn(move || {
            let _ = answer(stream, &key, loaded, hanging, &behaviour, &requests);
        });
    }
    Ok(())
}

fn answer(
    stream: UnixStream,
    key: &str,
    loaded: bool,
    hanging: bool,
    behaviour: &serde_json::Value,
    requests: &AtomicU64,
) -> Result<(), Box<dyn Error>> {
    let mut reader = BufReader::new(stream.try_clone()?);
    let mut request_line = String::new();
    reader.read_line(&mut request_line)?;
    let mut authorized = false;
    let mut authorization = String::new();
    let mut length = 0usize;
    loop {
        let mut line = String::new();
        if reader.read_line(&mut line)? == 0 || line == "\r\n" {
            break;
        }
        if let Some((name, value)) = line.trim_end().split_once(':') {
            if name.eq_ignore_ascii_case("authorization") {
                authorization = value.trim().to_owned();
                authorized = !key.is_empty() && value.trim() == format!("Bearer {key}");
            }
            if name.eq_ignore_ascii_case("content-length") {
                length = value.trim().parse().unwrap_or(0);
            }
        }
    }
    let path = request_line.split(' ').nth(1).unwrap_or("");
    if path == "/health" && hanging {
        std::thread::sleep(Duration::from_secs(3600));
        return Ok(());
    }
    if path == "/v1/chat/completions" && authorized {
        let mut body = vec![0u8; length];
        reader.read_exact(&mut body)?;
        return complete(stream, &body, &authorization, behaviour, requests);
    }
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

/// A streamed chat completion, as llama-server writes one: `data: <json>` lines, a blank line after each, then
/// `data: [DONE]`.
fn complete(
    mut stream: UnixStream,
    body: &[u8],
    authorization: &str,
    behaviour: &serde_json::Value,
    requests: &AtomicU64,
) -> Result<(), Box<dyn Error>> {
    let n = requests.fetch_add(1, Ordering::SeqCst);
    let record = behaviour
        .get("record")
        .and_then(serde_json::Value::as_str)
        .map(PathBuf::from);
    let request: serde_json::Value = serde_json::from_slice(body)?;
    if let Some(record) = &record {
        let entry = serde_json::json!({"body": request, "authorization": authorization});
        let partial = record.join(format!(".partial-request-{n}"));
        std::fs::write(&partial, serde_json::to_vec(&entry)?)?;
        std::fs::rename(&partial, record.join(format!("request-{n}.json")))?;
    }
    let last = request
        .get("messages")
        .and_then(serde_json::Value::as_array)
        .and_then(|messages| messages.last())
        .and_then(|message| message.get("content"))
        .and_then(serde_json::Value::as_str)
        .unwrap_or("")
        .to_owned();
    if let Some(fail) = behaviour.get("failWhen").and_then(serde_json::Value::as_str)
        && last.starts_with(fail)
    {
        let body = serde_json::json!({"error": {"code": 500, "message": format!("failed on {last}")}}).to_string();
        write!(
            stream,
            "HTTP/1.1 500 Internal Server Error\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}",
            body.len()
        )?;
        return Ok(());
    }
    let delay = Duration::from_millis(
        behaviour
            .get("chunkDelayMs")
            .and_then(serde_json::Value::as_u64)
            .unwrap_or(0),
    );
    let mut pieces: Vec<String> = Vec::new();
    if behaviour.get("echo").and_then(serde_json::Value::as_bool) == Some(true) {
        let reversed: String = last.chars().rev().collect();
        pieces.push(
            serde_json::json!({"object": "chat.completion.chunk", "choices": [{"index": 0, "delta": {"content": reversed}}]})
                .to_string(),
        );
    }
    if let Some(answer) = behaviour.get("answer").and_then(serde_json::Value::as_array) {
        pieces.extend(answer.iter().filter_map(|piece| piece.as_str().map(str::to_owned)));
    }
    let written = (|| -> std::io::Result<()> {
        stream.write_all(b"HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n")?;
        stream.flush()?;
        for piece in &pieces {
            std::thread::sleep(delay);
            stream.write_all(format!("data: {piece}\n\n").as_bytes())?;
            stream.flush()?;
        }
        if behaviour.get("noDone").and_then(serde_json::Value::as_bool) != Some(true) {
            stream.write_all(b"data: [DONE]\n\n")?;
            stream.flush()?;
        }
        // A client that went away is seen at the next write; one more keeps it seen even when the last piece was
        // already buffered.
        std::thread::sleep(delay.max(Duration::from_millis(50)));
        stream.write_all(b": end\n\n")?;
        stream.flush()
    })();
    if written.is_err()
        && let Some(record) = &record
    {
        let _ = std::fs::write(record.join(format!("closed-{n}")), b"");
    }
    Ok(())
}
