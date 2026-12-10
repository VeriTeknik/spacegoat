// SPDX-License-Identifier: AGPL-3.0-or-later
//! One job (`spec/worker.md` sections 5.4 to 5.7): its request to the model process and its answer, piece by piece.
//!
//! - **Admission.** Asked of the `engine` at once, on a blocking thread (reading the system's free memory can take a
//!   moment): the owner's marker (`pause`, `drain`), the model list's readiness with the clock of that moment, and
//!   the model process (`inference::Supervisor::admit`: ready, free memory over the floor). A job not admitted ends
//!   `refused`, usage 0/0, and nothing of it reaches the model; the worker's own words for why go to the log.
//! - **The request.** `req` is sent to the model process (`POST /v1/chat/completions`, over its Unix socket, with the
//!   key of its current start) as it came, except `model`, which names the model loaded, and
//!   `stream_options.include_usage`, which is `true` (the contract). The body is in memory only: it is never logged,
//!   written or put into an error. A job not admitted ends `refused`: nothing of it reached the model.
//! - **The answer.** Each `data:` line of the event stream becomes one `chunk` whose `sse` is the text after `data:`
//!   and its one space. `[DONE]` is not sent: it ends the job with `ok`. The usage is the last `usage` object a piece
//!   carried (`prompt_tokens`, `completion_tokens`), each count at most 10,000,000, 0/0 when none did.
//!   A stream that ends without `[DONE]`, an answer that is not `200`, silence over `stall`, or a piece that would
//!   make a frame over 1 MiB, ends the job with `error`. A piece is never split: one line is one JSON value.
//! - **Cancel.** The task running a job is dropped (`relay`), which drops the response and closes its connection
//!   at once. That llama-server then stops generating for that slot is not proven here; it is to be checked against the release chosen.

use std::sync::Arc;
use std::time::Duration;

use serde_json::{Map, Value};
use tokio::sync::mpsc;

use crate::engine::Engine;
use crate::relay::{MAX_FRAME, Outbound, TooLarge};

/// The path of the model process's chat completions.
pub const COMPLETIONS_PATH: &str = "/v1/chat/completions";

/// How a job ended (`job_close.status`).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum JobStatus {
    Ok,
    Error,
    Cancelled,
    /// Not taken: no piece was sent and nothing reached the model (section 5.6).
    Refused,
}

impl JobStatus {
    pub fn as_str(self) -> &'static str {
        match self {
            Self::Ok => "ok",
            Self::Error => "error",
            Self::Cancelled => "cancelled",
            Self::Refused => "refused",
        }
    }
}

/// A job's tokens as the model reported them.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Usage {
    pub prompt: u64,
    pub completion: u64,
}

/// How a job ended, with what the log may say of it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct JobOutcome {
    pub status: JobStatus,
    pub usage: Usage,
    /// The pieces sent, and their `sse` bytes.
    pub chunks: u64,
    pub bytes: u64,
    /// The worker's own words for an `error`.
    pub why: Option<String>,
}

/// What a job's task tells the connection.
pub enum JobEvent {
    Chunk { job: String, frame: Outbound },
    Done { job: String, outcome: JobOutcome },
}

/// Never shows a piece of the answer.
impl std::fmt::Debug for JobEvent {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Chunk { job, frame } => f.debug_struct("Chunk").field("job", job).field("frame", frame).finish(),
            Self::Done { job, outcome } => f
                .debug_struct("Done")
                .field("job", job)
                .field("outcome", outcome)
                .finish(),
        }
    }
}

/// Run one job and report its pieces and its end on `events`.
pub async fn run(
    job: String,
    req: Map<String, Value>,
    engine: Arc<Engine>,
    stall: Duration,
    events: mpsc::Sender<JobEvent>,
) {
    let outcome = execute(&job, req, engine, stall, &events).await;
    let _ = events.send(JobEvent::Done { job, outcome }).await;
}

struct Progress {
    usage: Usage,
    chunks: u64,
    bytes: u64,
}

impl Progress {
    fn error(&self, why: impl Into<String>) -> JobOutcome {
        JobOutcome {
            status: JobStatus::Error,
            usage: self.usage,
            chunks: self.chunks,
            bytes: self.bytes,
            why: Some(why.into()),
        }
    }

    /// Not taken: nothing was sent to the model, and no piece to the relay.
    fn refused(why: impl Into<String>) -> JobOutcome {
        JobOutcome {
            status: JobStatus::Refused,
            usage: Usage::default(),
            chunks: 0,
            bytes: 0,
            why: Some(why.into()),
        }
    }
}

async fn execute(
    job: &str,
    mut req: Map<String, Value>,
    engine: Arc<Engine>,
    stall: Duration,
    events: &mpsc::Sender<JobEvent>,
) -> JobOutcome {
    let mut progress = Progress {
        usage: Usage::default(),
        chunks: 0,
        bytes: 0,
    };
    let admitted = match tokio::task::spawn_blocking(move || engine.admit()).await {
        Ok(Ok(admitted)) => admitted,
        Ok(Err(why)) => return Progress::refused(why),
        Err(_) => return Progress::refused("the admission check failed"),
    };
    req.insert("model".to_owned(), Value::String(admitted.model_name.clone()));
    // So that the model reports the job's usage (section 5.4); any other stream option is kept.
    match req.get_mut("stream_options") {
        Some(Value::Object(options)) => {
            options.insert("include_usage".to_owned(), Value::Bool(true));
        }
        _ => {
            req.insert("stream_options".to_owned(), serde_json::json!({"include_usage": true}));
        }
    }
    let body = match serde_json::to_vec(&Value::Object(req)) {
        Ok(body) => body,
        Err(_) => return progress.error("the request could not be written"),
    };
    let endpoint = admitted.endpoint;
    let client = match endpoint.async_client(stall) {
        Ok(client) => client,
        Err(why) => return progress.error(why),
    };
    let sent = client
        .post(endpoint.url(COMPLETIONS_PATH))
        .header(reqwest::header::AUTHORIZATION, endpoint.authorization())
        .header(reqwest::header::CONTENT_TYPE, "application/json")
        .body(body)
        .send()
        .await;
    let mut response = match sent {
        Ok(response) => response,
        Err(error) if error.is_timeout() => return progress.error("the model process did not answer in time"),
        Err(_) => return progress.error("the model process could not be reached"),
    };
    let status = response.status().as_u16();
    if status != 200 {
        // Its body is never read: it may quote the request.
        return progress.error(format!("the model process answered {status}"));
    }
    let mut lines = SseLines::new(MAX_FRAME + 16);
    loop {
        let piece = match response.chunk().await {
            Ok(Some(piece)) => piece,
            Ok(None) => break,
            Err(error) if error.is_timeout() => {
                return progress.error(format!("the model process was silent for {} s", stall.as_secs()));
            }
            Err(_) => return progress.error("the model process's answer broke off"),
        };
        let Ok(found) = lines.push(&piece) else {
            return progress.error("a line of the model's answer was over 1 MiB");
        };
        for line in found {
            match handle_line(job, &line, &mut progress, events).await {
                Line::More => {}
                Line::Done => {
                    return JobOutcome {
                        status: JobStatus::Ok,
                        usage: progress.usage,
                        chunks: progress.chunks,
                        bytes: progress.bytes,
                        why: None,
                    };
                }
                Line::Failed(why) => return progress.error(why),
            }
        }
    }
    progress.error("the model's answer ended before its end marker")
}

enum Line {
    More,
    Done,
    Failed(&'static str),
}

async fn handle_line(job: &str, line: &[u8], progress: &mut Progress, events: &mpsc::Sender<JobEvent>) -> Line {
    let Some(data) = data_of(line) else {
        // Not a `data:` line (an empty line, a comment, `event:`): nothing to send.
        return Line::More;
    };
    let Ok(data) = std::str::from_utf8(data) else {
        return Line::Failed("a line of the model's answer was not text");
    };
    if data == "[DONE]" {
        return Line::Done;
    }
    if let Some(usage) = usage_of(data) {
        progress.usage = usage;
    }
    let frame = match Outbound::chunk(job, data) {
        Ok(frame) => frame,
        Err(TooLarge) => return Line::Failed("a piece of the answer would make a frame over 1 MiB"),
    };
    progress.chunks = progress.chunks.saturating_add(1);
    progress.bytes = progress.bytes.saturating_add(data.len() as u64);
    if events
        .send(JobEvent::Chunk {
            job: job.to_owned(),
            frame,
        })
        .await
        .is_err()
    {
        return Line::Failed("the connection is gone");
    }
    Line::More
}

/// The value of a `data:` line: what follows `data:` and one space, if there is one.
pub fn data_of(line: &[u8]) -> Option<&[u8]> {
    let rest = line.strip_prefix(b"data:")?;
    Some(rest.strip_prefix(b" ").unwrap_or(rest))
}

/// The largest token count a `job_close` carries (`spec/worker.md` section 5.6): a larger one is sent as this.
pub const MAX_TOKEN_COUNT: u64 = 10_000_000;

/// The usage a piece carries, as OpenAI names it, each count at most `MAX_TOKEN_COUNT`.
pub fn usage_of(data: &str) -> Option<Usage> {
    // Only a piece that names it is parsed: most do not.
    if !data.contains("\"usage\"") {
        return None;
    }
    let value: Value = serde_json::from_str(data).ok()?;
    let usage = value.get("usage")?;
    Some(Usage {
        prompt: usage.get("prompt_tokens")?.as_u64()?.min(MAX_TOKEN_COUNT),
        completion: usage.get("completion_tokens")?.as_u64()?.min(MAX_TOKEN_COUNT),
    })
}

/// The lines of an event stream as its bytes come, in any pieces: a line ends at a line feed, and a carriage return
/// before it is dropped. A line longer than its limit is an error, before it is held whole.
#[derive(Debug)]
pub struct SseLines {
    pending: Vec<u8>,
    limit: usize,
}

/// A line over the limit.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct LineTooLong;

impl SseLines {
    pub fn new(limit: usize) -> Self {
        Self {
            pending: Vec::new(),
            limit,
        }
    }

    /// The lines `bytes` completes.
    pub fn push(&mut self, mut bytes: &[u8]) -> Result<Vec<Vec<u8>>, LineTooLong> {
        let mut lines = Vec::new();
        while let Some(at) = bytes.iter().position(|&b| b == b'\n') {
            let (head, tail) = bytes.split_at(at);
            if self.pending.len().saturating_add(head.len()) > self.limit {
                return Err(LineTooLong);
            }
            self.pending.extend_from_slice(head);
            let mut line = std::mem::take(&mut self.pending);
            if line.last() == Some(&b'\r') {
                line.pop();
            }
            lines.push(line);
            bytes = tail.get(1..).unwrap_or_default();
        }
        if self.pending.len().saturating_add(bytes.len()) > self.limit {
            return Err(LineTooLong);
        }
        self.pending.extend_from_slice(bytes);
        Ok(lines)
    }
}

#[cfg(test)]
#[allow(clippy::unwrap_used, clippy::expect_used, clippy::panic, clippy::indexing_slicing)]
mod tests {
    use super::*;

    #[test]
    fn lines_are_found_across_pieces_and_carriage_returns_dropped() {
        let mut lines = SseLines::new(64);
        assert_eq!(lines.push(b"data: {\"a\""), Ok(vec![]));
        assert_eq!(
            lines.push(b":1}\r\n\r\nda"),
            Ok(vec![b"data: {\"a\":1}".to_vec(), vec![]])
        );
        assert_eq!(lines.push(b"ta: [DONE]\n"), Ok(vec![b"data: [DONE]".to_vec()]));
        assert_eq!(lines.push(b"\n\n"), Ok(vec![vec![], vec![]]));
    }

    #[test]
    fn a_line_over_the_limit_is_refused_before_it_is_held() {
        let mut lines = SseLines::new(8);
        assert_eq!(lines.push(b"12345678\n"), Ok(vec![b"12345678".to_vec()]));
        assert_eq!(lines.push(b"12345"), Ok(vec![]));
        assert_eq!(lines.push(b"6789"), Err(LineTooLong));
        let mut lines = SseLines::new(8);
        assert_eq!(lines.push(b"123456789\n"), Err(LineTooLong));
    }

    #[test]
    fn data_lines_and_usage_are_read_as_openai_writes_them() {
        assert_eq!(data_of(b"data: {}"), Some(&b"{}"[..]));
        assert_eq!(data_of(b"data:{}"), Some(&b"{}"[..]));
        assert_eq!(data_of(b"data:  x"), Some(&b" x"[..]));
        assert_eq!(data_of(b"event: x"), None);
        assert_eq!(data_of(b": comment"), None);
        assert_eq!(
            usage_of(r#"{"choices":[],"usage":{"prompt_tokens":12,"completion_tokens":3,"total_tokens":15}}"#),
            Some(Usage {
                prompt: 12,
                completion: 3
            })
        );
        assert_eq!(usage_of(r#"{"choices":[{"delta":{"content":"usage"}}]}"#), None);
        assert_eq!(usage_of(r#"{"usage":null}"#), None);
        assert_eq!(
            usage_of(r#"{"usage":{"prompt_tokens":-1,"completion_tokens":3}}"#),
            None
        );
        // A count past the contract's bound is sent as the bound.
        assert_eq!(
            usage_of(r#"{"usage":{"prompt_tokens":10000001,"completion_tokens":18446744073709551615}}"#),
            Some(Usage {
                prompt: MAX_TOKEN_COUNT,
                completion: MAX_TOKEN_COUNT
            })
        );
        assert_eq!(MAX_TOKEN_COUNT, 10_000_000);
    }
}
