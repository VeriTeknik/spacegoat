// SPDX-License-Identifier: AGPL-3.0-or-later
//! The relay connection and the job loop (`spec/worker.md` sections 4 to 6), against a fake relay in this process
//! that checks every connect request and `hello` as the relay would, and the fake llama-server as the model process.
#![allow(clippy::unwrap_used, clippy::expect_used, clippy::panic, clippy::indexing_slicing)]

mod common;

use std::time::{Duration, Instant, SystemTime};

use common::*;
use serde_json::{Value, json};
use spacegoat_worker::config::{self, Mode};
use spacegoat_worker::statedir::CONTROL_FILE;

/// The clock a test's worker judges its model list with: an hour behind this computer's until `pass`, then an hour
/// ahead. The list expires when the test says, however long the worker took to load its model on a busy machine.
struct ListClock(std::sync::Arc<std::sync::atomic::AtomicBool>);

impl ListClock {
    fn new() -> Self {
        Self(std::sync::Arc::default())
    }

    fn clock(&self) -> spacegoat_worker::engine::Clock {
        let passed = std::sync::Arc::clone(&self.0);
        std::sync::Arc::new(move || {
            if passed.load(std::sync::atomic::Ordering::SeqCst) {
                SystemTime::now() + Duration::from_secs(3600)
            } else {
                SystemTime::now() - Duration::from_secs(3600)
            }
        })
    }

    /// From now on every list held expired.
    fn pass(&self) {
        self.0.store(true, std::sync::atomic::Ordering::SeqCst);
    }
}

fn answer_pieces() -> Vec<String> {
    vec![
        json!({"object": "chat.completion.chunk", "choices": [{"index": 0, "delta": {"content": "Hel"}}]}).to_string(),
        json!({"object": "chat.completion.chunk", "choices": [{"index": 0, "delta": {"content": "lo"}}]}).to_string(),
        json!({"object": "chat.completion.chunk", "choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}],
               "usage": {"prompt_tokens": 17, "completion_tokens": 2, "total_tokens": 19}})
        .to_string(),
    ]
}

fn request() -> Value {
    json!({"model": "whatever-the-caller-said", "messages": [{"role": "user", "content": "hi"}], "stream": true,
           "temperature": 0.25, "max_tokens": 64})
}

#[tokio::test(flavor = "multi_thread")]
async fn a_job_runs_end_to_end_after_a_signed_connect_a_hello_and_ready() {
    let relay = FakeRelay::bind().await;
    let setup = setup(json!({"answer": answer_pieces()}), &relay.url(), NO_PANEL, FAR);
    let running = Running::start(&setup, |_| {});
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    let ready = conn.ready().await;
    assert_eq!(
        ready,
        json!({"t": "ready", "model": setup.model.sha256, "slots": 1, "ctx": 4096})
    );

    let job = job_id(1);
    let (pieces, close) = conn.job(&job, request()).await;
    // Each data line, in order, as the text after `data: `; no `[DONE]`.
    assert_eq!(pieces, answer_pieces());
    assert_eq!(
        close,
        json!({"t": "job_close", "job": job, "status": "ok", "usage": {"prompt": 17, "completion": 2}})
    );
    // The request reached the model process as given, except `model`, with the key of its start.
    let requests = setup.requests();
    assert_eq!(requests.len(), 1);
    let mut expected = request();
    expected["model"] = json!("fake-model");
    expected["stream_options"] = json!({"include_usage": true});
    assert_eq!(requests[0]["body"], expected);
    assert!(requests[0]["authorization"].as_str().unwrap().starts_with("Bearer "));

    // `ping` is answered with `pong`.
    conn.send(json!({"t": "ping"})).await;
    assert_eq!(conn.next().await, json!({"t": "pong"}));

    // A second job on the same connection.
    let (pieces, close) = conn.job(&job_id(2), request()).await;
    assert_eq!(pieces.len(), 3);
    assert_eq!(close["status"], "ok");
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn a_challenge_for_another_relay_or_of_another_form_is_not_answered_and_the_worker_connects_again() {
    let relay = FakeRelay::bind().await;
    let setup = setup(json!({}), &relay.url(), NO_PANEL, FAR);
    let running = Running::start(&setup, |_| {});
    let bad = [
        json!({"t": "challenge", "nonce": random_nonce(), "relay": "relay.example"}),
        json!({"t": "challenge", "nonce": random_nonce(), "relay": "127.0.0.1:1"}),
        json!({"t": "challenge", "nonce": "short", "relay": "127.0.0.1"}),
        json!({"t": "challenge", "nonce": format!("{}\n", &random_nonce()[..42]), "relay": "127.0.0.1"}),
        json!({"t": "ping"}),
    ];
    for frame in bad {
        let mut conn = relay.accept().await;
        conn.send(frame.clone()).await;
        // No hello: the worker closes without answering.
        match conn.next_within(WAIT).await {
            Ok(None) => {}
            other => panic!("{frame}: {other:?}"),
        }
    }
    // A good challenge is then answered.
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn cancel_drops_the_request_at_once_and_answers_cancelled() {
    let relay = FakeRelay::bind().await;
    let many: Vec<String> = (0..200)
        .map(|i| json!({"choices": [{"delta": {"content": format!("p{i}")}}]}).to_string())
        .collect();
    let setup = setup(json!({"answer": many, "chunkDelayMs": 50}), &relay.url(), NO_PANEL, FAR);
    let running = Running::start(&setup, |_| {});
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    let job = job_id(1);
    conn.send(json!({"t": "job_open", "job": job, "lease": "lease-1", "req": request()}))
        .await;
    assert_eq!(conn.next().await["t"], "chunk");
    let asked = Instant::now();
    conn.send(json!({"t": "cancel", "job": job})).await;
    let close = loop {
        let frame = conn.next().await;
        if frame["t"] == "job_close" {
            break frame;
        }
        // Pieces already on their way before the cancel may still come; none after the job_close.
        assert_eq!(frame["t"], "chunk", "{frame}");
    };
    assert_eq!(
        close,
        json!({"t": "job_close", "job": job, "status": "cancelled", "usage": {"prompt": 0, "completion": 0}})
    );
    assert!(asked.elapsed() < Duration::from_secs(2), "{:?}", asked.elapsed());
    // The model process sees its client go away (it writes a piece every 50 ms).
    eventually_async(Duration::from_secs(5), "the request was not dropped", || {
        setup.closed(0)
    })
    .await;
    // Nothing more for that job; a cancel for a job not open is ignored.
    conn.send(json!({"t": "cancel", "job": job})).await;
    assert!(conn.next_within(Duration::from_millis(400)).await.is_err());
    // The connection still works.
    conn.send(json!({"t": "ping"})).await;
    assert_eq!(conn.next().await["t"], "pong");
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn pause_sends_ready_with_no_slots_refuses_jobs_and_keeps_the_connection_until_withdrawn() {
    let relay = FakeRelay::bind().await;
    let setup = setup(json!({"answer": answer_pieces()}), &relay.url(), NO_PANEL, FAR);
    let running = Running::start(&setup, |_| {});
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    // Read by the running worker without a restart; on the wire, `ready` with `slots` 0.
    config::write_control(&setup.state.join(CONTROL_FILE), Mode::Pause).unwrap();
    assert_eq!(
        conn.next().await,
        json!({"t": "ready", "model": setup.model.sha256, "slots": 0, "ctx": 4096})
    );
    let (pieces, close) = conn.job(&job_id(1), request()).await;
    assert!(pieces.is_empty());
    assert_eq!(
        close,
        json!({"t": "job_close", "job": job_id(1), "status": "refused", "usage": {"prompt": 0, "completion": 0}})
    );
    assert!(setup.requests().is_empty(), "a paused worker sent a job to its model");
    conn.send(json!({"t": "ping"})).await;
    assert_eq!(conn.next().await["t"], "pong");
    assert!(running.err.text().contains("paused"), "{}", running.err.text());

    config::remove_control(&setup.state.join(CONTROL_FILE)).unwrap();
    assert_eq!(conn.ready().await["slots"], 1);
    let (pieces, close) = conn.job(&job_id(2), request()).await;
    assert_eq!(pieces.len(), 3);
    assert_eq!(close["status"], "ok");
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn a_worker_paused_when_it_connects_sends_ready_with_no_slots_and_its_loaded_model() {
    let relay = FakeRelay::bind().await;
    let setup = setup(json!({"answer": answer_pieces()}), &relay.url(), NO_PANEL, FAR);
    config::write_control(&setup.state.join(CONTROL_FILE), Mode::Pause).unwrap();
    let running = Running::start(&setup, |_| {});
    let paused = json!({"t": "ready", "model": setup.model.sha256, "slots": 0, "ctx": 4096});
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    // No `ready` with slots has come first on this connection: the paused worker still shows as paused.
    assert_eq!(conn.next().await, paused);
    let (pieces, close) = conn.job(&job_id(1), request()).await;
    assert!(pieces.is_empty());
    assert_eq!(close["status"], "refused");
    // Connecting again while paused: the same.
    drop(conn);
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    assert_eq!(conn.next().await, paused);
    assert!(setup.requests().is_empty(), "a paused worker sent a job to its model");

    config::remove_control(&setup.state.join(CONTROL_FILE)).unwrap();
    assert_eq!(conn.ready().await["slots"], 1);
    let (pieces, close) = conn.job(&job_id(2), request()).await;
    assert_eq!(pieces.len(), 3);
    assert_eq!(close["status"], "ok");
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn a_standard_error_that_blocks_holds_up_neither_pong_nor_jobs() {
    let relay = FakeRelay::bind().await;
    let setup = setup(json!({"answer": answer_pieces()}), &relay.url(), NO_PANEL, FAR);
    let running = Running::start(&setup, |_| {});
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    // Nobody reads the worker's standard error any more: every write to it waits. The guard lets writes through
    // again however the test ends, so a failure fails instead of hanging on the worker's thread.
    struct Release(std::sync::Arc<std::sync::atomic::AtomicBool>);
    impl Drop for Release {
        fn drop(&mut self) {
            self.0.store(false, std::sync::atomic::Ordering::SeqCst);
        }
    }
    let _release = Release(std::sync::Arc::clone(&running.err.1));
    running.err.1.store(true, std::sync::atomic::Ordering::SeqCst);
    for n in 1..=3 {
        conn.send(json!({"t": "ping"})).await;
        assert_eq!(conn.next().await["t"], "pong");
        // Each job logs a line, and the worker still answers.
        let (pieces, close) = conn.job(&job_id(n), request()).await;
        assert_eq!(pieces.len(), 3);
        assert_eq!(close["status"], "ok");
    }
    running.err.1.store(false, std::sync::atomic::Ordering::SeqCst);
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn drain_sends_drain_lets_the_open_job_finish_then_closes_and_stops() {
    let relay = FakeRelay::bind().await;
    let pieces: Vec<String> = (0..12)
        .map(|i| json!({"choices": [{"delta": {"content": format!("p{i}")}}]}).to_string())
        .collect();
    let setup = setup(
        json!({"answer": pieces, "chunkDelayMs": 100}),
        &relay.url(),
        NO_PANEL,
        FAR,
    );
    let running = Running::start(&setup, |_| {});
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    let job = job_id(1);
    conn.send(json!({"t": "job_open", "job": job, "lease": "lease-1", "req": request()}))
        .await;
    assert_eq!(conn.next().await["t"], "chunk");
    config::write_control(&setup.state.join(CONTROL_FILE), Mode::Drain).unwrap();
    // `drain` comes while the job still runs; the job then runs to its end.
    let mut seen_drain = false;
    let mut chunks = 1;
    let mut refused = None;
    let close = loop {
        let frame = conn.next().await;
        match frame["t"].as_str() {
            Some("drain") => {
                seen_drain = true;
                // A job offered once `drain` came is not taken.
                conn.send(json!({"t": "job_open", "job": job_id(2), "lease": "lease-2", "req": request()}))
                    .await;
            }
            Some("chunk") if frame["job"] == job => chunks += 1,
            Some("job_close") if frame["job"] == job_id(2) => refused = Some(frame),
            Some("job_close") if frame["job"] == job => break frame,
            _ => panic!("{frame}"),
        }
    };
    assert!(seen_drain, "no drain before the job ended");
    let refused = refused.expect("the job offered during the drain was not answered before the open one ended");
    assert_eq!(refused["status"], "refused", "{refused}");
    assert_eq!(close["job"], job);
    assert_eq!(close["status"], "ok");
    assert_eq!(chunks, 12);
    conn.closed(&[]).await;
    assert_eq!(running.wait(Duration::from_secs(10)), 0);
    // The marker went with the drain.
    assert!(!setup.state.join(CONTROL_FILE).exists());
    assert_eq!(setup.requests().len(), 1);
}

#[tokio::test(flavor = "multi_thread")]
async fn an_expired_list_means_ready_with_no_slots_and_jobs_refused() {
    let relay = FakeRelay::bind().await;
    // Ready while the list holds, withdrawn when it lapses: the worker's list clock passes the expiry once it is
    // ready. `status` judges with this computer's clock, which passes it 10 s from now.
    let expires = expires_at(SystemTime::now() + Duration::from_secs(10));
    let setup = setup(json!({"answer": answer_pieces()}), &relay.url(), NO_PANEL, &expires);
    let list_clock = ListClock::new();
    // The manager looks at the list once a minute here: the relay's own readiness check must catch the expiry.
    let running = Running::start(&setup, |options| {
        options.run.manager.tick = Duration::from_secs(60);
        options.run.clock = Some(list_clock.clock());
    });
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    list_clock.pass();
    // When it expires: `ready` with `slots` 0 on the same connection, no drain.
    let withdrawn = conn.next_within(Duration::from_secs(12)).await.unwrap().unwrap();
    assert_eq!(
        withdrawn,
        json!({"t": "ready", "model": setup.model.sha256, "slots": 0, "ctx": 4096})
    );
    assert!(conn.next_within(Duration::from_secs(1)).await.is_err());
    let (pieces, close) = conn.job(&job_id(1), request()).await;
    assert!(pieces.is_empty());
    assert_eq!(close["status"], "refused");
    assert_eq!(close["usage"], json!({"prompt": 0, "completion": 0}));
    assert!(running.err.text().contains("expired"), "{}", running.err.text());
    // `status` says why, once this computer's clock has passed the expiry too.
    eventually_async(Duration::from_secs(15), "status does not say the list expired", || {
        setup.status()["modelReason"]
            .as_str()
            .is_some_and(|why| why.contains("expired"))
    })
    .await;
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn a_worker_started_on_an_expired_list_never_sends_ready() {
    let relay = FakeRelay::bind().await;
    let setup = setup(json!({}), &relay.url(), NO_PANEL, FAR);
    // The clock the list is judged with is a year past its expiry.
    let running = Running::start(&setup, |options| {
        options.run.clock = Some(std::sync::Arc::new(|| {
            SystemTime::UNIX_EPOCH + Duration::from_secs(4_102_444_800 + 365 * 86_400)
        }));
    });
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    assert!(conn.next_within(Duration::from_secs(2)).await.is_err());
    let (pieces, close) = conn.job(&job_id(1), request()).await;
    assert!(pieces.is_empty());
    assert_eq!(close["status"], "refused");
    // The model was never loaded.
    assert!(
        !std::fs::read_dir(&setup.records)
            .unwrap()
            .any(|e| { e.unwrap().file_name().to_string_lossy().starts_with("start-") })
    );
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn a_lost_connection_and_duplicate_are_waited_out_with_a_growing_back_off() {
    let relay = FakeRelay::bind().await;
    let setup = setup(json!({}), &relay.url(), NO_PANEL, FAR);
    let running = Running::start(&setup, |_| {});
    // fast_relay(): 300 ms doubling to 1200 ms, with at most a quarter added.
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    drop(conn);
    let lost = Instant::now();
    let mut conn = relay.accept().await;
    let first = lost.elapsed();
    conn.handshake(&setup.public_key()).await;
    conn.send(json!({"t": "error", "code": "duplicate"})).await;
    conn.closed(&["ready"]).await;
    let lost = Instant::now();
    let mut conn = relay.accept().await;
    let second = lost.elapsed();
    conn.send(json!({"t": "error", "code": "shutdown"})).await;
    conn.closed(&[]).await;
    let lost = Instant::now();
    let _conn = relay.accept().await;
    let third = lost.elapsed();
    // The worker starts each wait about when it closes (or sees closed) the connection, and this test reads the
    // clock once it has seen that: the two can be some milliseconds apart either way, so the lower bound allows 50.
    let within = |wait: Duration, base: u64| {
        let base = Duration::from_millis(base);
        wait + Duration::from_millis(50) >= base && wait <= base + base / 4 + Duration::from_millis(400)
    };
    assert!(within(first, 300), "{first:?}");
    assert!(within(second, 600), "{second:?}");
    assert!(within(third, 1200), "{third:?}");
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn revoked_stops_the_worker_for_good_with_exit_1() {
    let relay = FakeRelay::bind().await;
    let setup = setup(json!({}), &relay.url(), NO_PANEL, FAR);
    let running = Running::start(&setup, |_| {});
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.send(json!({"t": "error", "code": "revoked"})).await;
    conn.closed(&["ready"]).await;
    let err = running.err.clone();
    assert_eq!(running.wait(Duration::from_secs(10)), 1);
    assert!(err.text().contains("revoked"), "{}", err.text());
    // It does not come back.
    assert!(
        tokio::time::timeout(Duration::from_secs(2), relay.accept_tcp())
            .await
            .is_err()
    );
}

#[tokio::test(flavor = "multi_thread")]
async fn a_401_on_the_upgrade_is_said_once_and_asked_again_after_the_refused_wait() {
    let relay = FakeRelay::bind().await;
    let setup = setup(json!({}), &relay.url(), NO_PANEL, FAR);
    let running = Running::start(&setup, |_| {});
    relay.refuse().await;
    let refused = Instant::now();
    relay.refuse().await;
    let wait = refused.elapsed();
    // fast_relay(): 1500 ms, not the doubling back-off.
    assert!(
        wait >= Duration::from_millis(1500) && wait < Duration::from_millis(2500),
        "{wait:?}"
    );
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    let err = running.err.text();
    assert_eq!(err.matches("identity was refused").count(), 1, "{err}");
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn a_frame_not_understood_is_answered_bad_frame_and_the_connection_closed() {
    let relay = FakeRelay::bind().await;
    let setup = setup(json!({}), &relay.url(), NO_PANEL, FAR);
    let running = Running::start(&setup, |_| {});
    for bad in [
        "not json".to_owned(),
        json!({"t": "what"}).to_string(),
        json!({"t": "hello", "sig": "x"}).to_string(),
        json!({"t": "challenge", "nonce": random_nonce(), "relay": "127.0.0.1"}).to_string(),
        json!({"t": "job_open", "job": job_id(1), "lease": "has space", "req": {}}).to_string(),
        json!({"t": "ping", "pad": "x".repeat(1024 * 1024)}).to_string(),
        // An `error` without its code, or with a code that is not a string: a field missing or out of its form.
        json!({"t": "error"}).to_string(),
        json!({"t": "error", "code": 5}).to_string(),
    ] {
        let mut conn = relay.accept().await;
        conn.handshake(&setup.public_key()).await;
        conn.send_text(bad.clone()).await;
        let mut got = None;
        while let Some(frame) = conn.next_within(WAIT).await.unwrap() {
            if frame["t"] == "error" {
                got = Some(frame);
            }
        }
        assert_eq!(
            got,
            Some(json!({"t": "error", "code": "bad_frame"})),
            "{}",
            &bad[..bad.len().min(80)]
        );
    }
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn a_message_over_4_mib_closes_the_connection_unread() {
    let relay = FakeRelay::bind().await;
    let setup = setup(json!({}), &relay.url(), NO_PANEL, FAR);
    let running = Running::start(&setup, |_| {});
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    let big = json!({"t": "job_open", "job": job_id(1), "lease": "l", "req": {"p": "x".repeat(4 * 1024 * 1024)}});
    let _ = futures_util::SinkExt::send(
        &mut conn.ws,
        tokio_tungstenite::tungstenite::Message::text(big.to_string()),
    )
    .await;
    conn.closed(&["ready"]).await;
    // The reason is written once the connection has ended, so it may come just after the close is seen.
    eventually_async(Duration::from_secs(5), "the reason was not written", || {
        running.err.text().contains("over 4 MiB")
    })
    .await;
    // A job_open between 1 and 4 MiB is taken.
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    let mut req = request();
    req["padding"] = json!("x".repeat(2 * 1024 * 1024));
    let (_, close) = conn.job(&job_id(2), req).await;
    assert_eq!(close["status"], "ok");
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn a_model_error_or_an_answer_without_its_end_closes_the_job_with_error() {
    let relay = FakeRelay::bind().await;
    let setup = setup(
        json!({"answer": answer_pieces(), "failWhen": "fail", "noDone": true}),
        &relay.url(),
        NO_PANEL,
        FAR,
    );
    let running = Running::start(&setup, |_| {});
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    let mut failing = request();
    failing["messages"] = json!([{"role": "user", "content": "fail now"}]);
    let (pieces, close) = conn.job(&job_id(1), failing).await;
    assert!(pieces.is_empty());
    assert_eq!(close["status"], "error");
    // No `[DONE]`: the pieces are sent, and the job ends with error.
    let (pieces, close) = conn.job(&job_id(2), request()).await;
    assert_eq!(pieces.len(), 3);
    assert_eq!(close["status"], "error");
    assert_eq!(close["usage"], json!({"prompt": 17, "completion": 2}));
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn a_stop_mid_job_closes_the_job_and_stops_the_model_process() {
    let relay = FakeRelay::bind().await;
    let many: Vec<String> = (0..200).map(|i| json!({"n": i}).to_string()).collect();
    let setup = setup(json!({"answer": many, "chunkDelayMs": 50}), &relay.url(), NO_PANEL, FAR);
    let running = Running::start(&setup, |_| {});
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    let pid = std::fs::read_to_string(setup.state.join("llama.pid")).unwrap();
    let job = job_id(1);
    conn.send(json!({"t": "job_open", "job": job, "lease": "lease-1", "req": request()}))
        .await;
    assert_eq!(conn.next().await["t"], "chunk");
    running.stop.store(true, std::sync::atomic::Ordering::SeqCst);
    let close = loop {
        let frame = conn.next().await;
        if frame["t"] == "job_close" {
            break frame;
        }
    };
    assert_eq!(close["job"], job);
    assert_eq!(close["status"], "error");
    conn.closed(&[]).await;
    assert_eq!(running.wait(Duration::from_secs(10)), 0);
    let alive = std::process::Command::new("kill")
        .args(["-0", pid.trim()])
        .stderr(std::process::Stdio::null())
        .status()
        .unwrap()
        .success();
    assert!(!alive, "the model process outlived the worker");
    assert!(!setup.state.join("llama.sock").exists());
}

#[test]
fn plain_ws_is_refused_by_the_relay_client_without_the_test_switch() {
    let setup = setup(json!({}), "ws://127.0.0.1:9", NO_PANEL, FAR);
    let running = Running::start(&setup, |options| options.allow_loopback_http = false);
    let err = running.err.clone();
    assert_eq!(running.wait(Duration::from_secs(10)), 2);
    assert!(err.text().contains("must be wss"), "{}", err.text());
}

#[test]
fn an_unpaired_worker_does_not_run() {
    let setup = setup(json!({}), "ws://127.0.0.1:9", NO_PANEL, FAR);
    std::fs::remove_file(setup.state.join("worker.id")).unwrap();
    let running = Running::start(&setup, |_| {});
    let err = running.err.clone();
    assert_eq!(running.wait(Duration::from_secs(10)), 2);
    assert!(err.text().contains("not paired"), "{}", err.text());
}

/// A panel that answers every request with the model list answer it holds now.
struct FakePanel {
    port: u16,
    answer: std::sync::Arc<std::sync::Mutex<Vec<u8>>>,
    asked: std::sync::Arc<std::sync::atomic::AtomicU64>,
}

impl FakePanel {
    fn start(answer: Vec<u8>) -> Self {
        use std::io::{BufRead, BufReader, Write};
        let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let port = listener.local_addr().unwrap().port();
        let answer = std::sync::Arc::new(std::sync::Mutex::new(answer));
        let asked = std::sync::Arc::new(std::sync::atomic::AtomicU64::new(0));
        let (held, count) = (answer.clone(), asked.clone());
        std::thread::spawn(move || {
            for stream in listener.incoming() {
                let Ok(mut stream) = stream else { continue };
                let mut reader = BufReader::new(stream.try_clone().unwrap());
                loop {
                    let mut line = String::new();
                    if reader.read_line(&mut line).unwrap_or(0) == 0 || line == "\r\n" {
                        break;
                    }
                }
                count.fetch_add(1, std::sync::atomic::Ordering::SeqCst);
                let body = held.lock().unwrap().clone();
                let _ = write!(
                    stream,
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                    body.len()
                );
                let _ = stream.write_all(&body);
            }
        });
        Self { port, answer, asked }
    }

    fn url(&self) -> String {
        format!("http://127.0.0.1:{}", self.port)
    }
}

#[tokio::test(flavor = "multi_thread")]
async fn a_newer_list_that_drops_the_loaded_model_withdraws_ready() {
    let relay = FakeRelay::bind().await;
    let panel = FakePanel::start(Vec::new());
    let setup = setup(json!({}), &relay.url(), &panel.url(), FAR);
    // The panel serves the list the worker holds: it stays ready.
    *panel.answer.lock().unwrap() = signed_list(1, FAR, vec![setup.model.clone()]);
    let running = Running::start(&setup, |options| {
        options.run.manager.refresh = Duration::from_millis(300);
    });
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    assert!(conn.next_within(Duration::from_secs(1)).await.is_err());
    assert!(panel.asked.load(std::sync::atomic::Ordering::SeqCst) >= 2);
    // A newer list with only a model over the memory budget: nothing fits, ready is withdrawn with `slots` 0.
    let mut big = setup.model.clone();
    big.sha256 = "ab".repeat(32);
    big.min_memory_bytes = 1024 * GIB;
    *panel.answer.lock().unwrap() = signed_list(2, FAR, vec![big]);
    let withdrawn = conn.next().await;
    assert_eq!(withdrawn["t"], "ready", "{withdrawn}");
    assert_eq!(withdrawn["slots"], 0);
    assert!(conn.next_within(Duration::from_secs(2)).await.is_err());
    let (_, close) = conn.job(&job_id(1), request()).await;
    assert_eq!(close["status"], "refused");
    assert_eq!(setup.status()["listSeq"], 2);
    assert!(
        running.err.text().contains("model list 2 taken"),
        "{}",
        running.err.text()
    );
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn a_model_changed_while_paused_is_not_named_until_the_worker_takes_work_again() {
    let relay = FakeRelay::bind().await;
    let panel = FakePanel::start(Vec::new());
    let setup = setup(json!({}), &relay.url(), &panel.url(), FAR);
    *panel.answer.lock().unwrap() = signed_list(1, FAR, vec![setup.model.clone()]);
    // A second model, already in models/ under its digest, with another context size.
    let content = serde_json::to_vec(&json!({"record": setup.records.to_str().unwrap(), "second": true})).unwrap();
    let mut second = setup.model.clone();
    second.sha256 = sha256_hex(&content);
    second.bytes = content.len() as u64;
    second.n_ctx = 2048;
    let file = setup.state.join("models").join(&second.sha256);
    std::fs::write(&file, &content).unwrap();
    std::fs::set_permissions(&file, std::os::unix::fs::PermissionsExt::from_mode(0o600)).unwrap();
    let running = Running::start(&setup, |options| {
        options.run.manager.refresh = Duration::from_millis(300);
    });
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    let first = conn.ready().await;
    assert_eq!(first["model"], setup.model.sha256);
    config::write_control(&setup.state.join(CONTROL_FILE), Mode::Pause).unwrap();
    let paused = conn.next().await;
    assert_eq!(
        paused,
        json!({"t": "ready", "model": setup.model.sha256, "slots": 0, "ctx": 4096})
    );
    // While paused the list moves to the second model and it is loaded: `ready` with `slots` 0 keeps naming the
    // last `ready`'s model and context (section 5.3), so nothing new is sent.
    *panel.answer.lock().unwrap() = signed_list(2, FAR, vec![second.clone()]);
    eventually_async(Duration::from_secs(10), "the second model was not loaded", || {
        running
            .err
            .text()
            .contains(&format!("model {} (fake-model) is being loaded", second.sha256))
    })
    .await;
    if let Ok(frame) = conn.next_within(Duration::from_secs(2)).await {
        assert_eq!(
            frame,
            Some(json!({"t": "ready", "model": setup.model.sha256, "slots": 0, "ctx": 4096}))
        );
    }
    // Unpaused, it names the model it has now.
    config::remove_control(&setup.state.join(CONTROL_FILE)).unwrap();
    let back = conn.next().await;
    assert_eq!(
        back,
        json!({"t": "ready", "model": second.sha256, "slots": 1, "ctx": 2048})
    );
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn drain_off_before_the_drain_is_done_lets_the_job_end_and_connects_again() {
    let relay = FakeRelay::bind().await;
    let pieces: Vec<String> = (0..10).map(|i| json!({"n": i}).to_string()).collect();
    let setup = setup(
        json!({"answer": pieces, "chunkDelayMs": 100}),
        &relay.url(),
        NO_PANEL,
        FAR,
    );
    let running = Running::start(&setup, |_| {});
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    let job = job_id(1);
    conn.send(json!({"t": "job_open", "job": job, "lease": "lease-1", "req": request()}))
        .await;
    assert_eq!(conn.next().await["t"], "chunk");
    config::write_control(&setup.state.join(CONTROL_FILE), Mode::Drain).unwrap();
    let close = loop {
        let frame = conn.next().await;
        if frame["t"] == "drain" {
            // Seen: withdraw it while the job still runs.
            config::remove_control(&setup.state.join(CONTROL_FILE)).unwrap();
        }
        if frame["t"] == "job_close" {
            break frame;
        }
    };
    assert_eq!(close["status"], "ok");
    conn.closed(&[]).await;
    // The worker did not stop: it connects again and is ready.
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    assert!(!running.finished());
    assert!(running.err.text().contains("drain withdrawn"), "{}", running.err.text());
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn drain_off_just_before_the_job_ends_still_connects_again() {
    let relay = FakeRelay::bind().await;
    let pieces: Vec<String> = (0..100).map(|i| json!({"n": i}).to_string()).collect();
    let setup = setup(
        json!({"answer": pieces, "chunkDelayMs": 100}),
        &relay.url(),
        NO_PANEL,
        FAR,
    );
    // The marker is looked at every 2 s: the drain is withdrawn and the job ended between two looks.
    let running = Running::start(&setup, |options| options.run.relay.tick = Duration::from_secs(2));
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    let job = job_id(1);
    conn.send(json!({"t": "job_open", "job": job, "lease": "lease-1", "req": request()}))
        .await;
    assert_eq!(conn.next().await["t"], "chunk");
    config::write_control(&setup.state.join(CONTROL_FILE), Mode::Drain).unwrap();
    while conn.next().await["t"] != "drain" {}
    config::remove_control(&setup.state.join(CONTROL_FILE)).unwrap();
    conn.send(json!({"t": "cancel", "job": job})).await;
    let close = loop {
        let frame = conn.next().await;
        if frame["t"] == "job_close" {
            break frame;
        }
    };
    assert_eq!(close["status"], "cancelled");
    conn.closed(&[]).await;
    // The worker did not stop: it connects again and is ready.
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    assert!(!running.finished());
    assert!(running.err.text().contains("drain withdrawn"), "{}", running.err.text());
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn a_job_open_when_the_list_expires_runs_to_its_end_and_no_new_job_is_taken() {
    let relay = FakeRelay::bind().await;
    let pieces: Vec<String> = (0..40).map(|i| json!({"n": i}).to_string()).collect();
    // Within the hour the list clock moves: it holds before `pass` and has expired after.
    let expires = expires_at(SystemTime::now() + Duration::from_secs(600));
    let setup = setup(
        json!({"answer": pieces, "chunkDelayMs": 150}),
        &relay.url(),
        NO_PANEL,
        &expires,
    );
    let list_clock = ListClock::new();
    let running = Running::start(&setup, |options| options.run.clock = Some(list_clock.clock()));
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    // 40 pieces 150 ms apart: about 6 s; the list expires after the fifth.
    let job = job_id(1);
    conn.send(json!({"t": "job_open", "job": job, "lease": "lease-1", "req": request()}))
        .await;
    let mut chunks = 0;
    let mut withdrawn = false;
    let close = loop {
        let frame = conn.next().await;
        match frame["t"].as_str() {
            Some("chunk") => {
                chunks += 1;
                if chunks == 5 {
                    list_clock.pass();
                }
            }
            Some("ready") => {
                assert_eq!(frame["slots"], 0, "{frame}");
                withdrawn = true;
                // A job offered now is refused, while the open one goes on.
                conn.send(json!({"t": "job_open", "job": job_id(2), "lease": "lease-2", "req": request()}))
                    .await;
            }
            Some("job_close") if frame["job"] == job_id(2) => assert_eq!(frame["status"], "refused"),
            Some("job_close") => break frame,
            _ => panic!("{frame}"),
        }
    };
    assert!(withdrawn, "no ready with slots 0 while the job ran past the expiry");
    assert_eq!(close["job"], job);
    assert_eq!(close["status"], "ok", "{close}");
    assert_eq!(chunks, 40);
    assert!(!setup.closed(0), "the model process lost its client mid-job");
    // Once the job is closed the model is unloaded, and no job is taken.
    eventually_async(Duration::from_secs(5), "the model was not unloaded", || {
        running.err.text().contains("unloaded")
    })
    .await;
    let (_, close) = conn.job(&job_id(3), request()).await;
    assert_eq!(close["status"], "refused");
    assert_eq!(setup.requests().len(), 1);
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn a_model_process_over_its_budget_mid_job_is_stopped_and_the_job_ends_with_error() {
    let relay = FakeRelay::bind().await;
    let pieces: Vec<String> = (0..100).map(|i| json!({"n": i}).to_string()).collect();
    let setup = setup(
        json!({"answer": pieces, "chunkDelayMs": 50}),
        &relay.url(),
        NO_PANEL,
        FAR,
    );
    let readings = plenty();
    let held = std::sync::Arc::clone(&readings);
    let running = Running::start(&setup, move |options| {
        options.run.memory = Some(held as std::sync::Arc<dyn spacegoat_worker::budget::MemoryReader>);
    });
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    let job = job_id(1);
    conn.send(json!({"t": "job_open", "job": job, "lease": "lease-1", "req": request()}))
        .await;
    assert_eq!(conn.next().await["t"], "chunk");
    // Over the default 8 GiB budget.
    readings.resident.store(16 * GIB, std::sync::atomic::Ordering::SeqCst);
    let mut withdrawn = false;
    let close = loop {
        let frame = conn.next().await;
        match frame["t"].as_str() {
            Some("chunk") => {}
            Some("ready") => withdrawn = frame["slots"] == 0,
            Some("job_close") => break frame,
            _ => panic!("{frame}"),
        }
    };
    assert_eq!(close["status"], "error", "{close}");
    if !withdrawn {
        assert_eq!(conn.next().await["slots"], 0);
    }
    assert!(running.err.text().contains("budget"), "{}", running.err.text());
    // Over its budget the model is not loaded again, even with the memory back down.
    readings.resident.store(GIB, std::sync::atomic::Ordering::SeqCst);
    let later = conn.next_within(Duration::from_secs(3)).await;
    assert!(
        !matches!(&later, Ok(Some(frame)) if frame["t"] == "ready" && frame["slots"] != 0),
        "{later:?}"
    );
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn a_model_over_its_budget_is_not_loaded_again_when_a_later_list_selects_it_again() {
    let relay = FakeRelay::bind().await;
    let panel = FakePanel::start(Vec::new());
    let setup = setup(json!({}), &relay.url(), &panel.url(), FAR);
    *panel.answer.lock().unwrap() = signed_list(1, FAR, vec![setup.model.clone()]);
    // A second model, already in models/ under its digest.
    let content = serde_json::to_vec(&json!({"record": setup.records.to_str().unwrap(), "second": true})).unwrap();
    let mut second = setup.model.clone();
    second.sha256 = sha256_hex(&content);
    second.bytes = content.len() as u64;
    let file = setup.state.join("models").join(&second.sha256);
    std::fs::write(&file, &content).unwrap();
    std::fs::set_permissions(&file, std::os::unix::fs::PermissionsExt::from_mode(0o600)).unwrap();
    let readings = plenty();
    let held = std::sync::Arc::clone(&readings);
    let running = Running::start(&setup, move |options| {
        options.run.manager.refresh = Duration::from_millis(300);
        options.run.memory = Some(held as std::sync::Arc<dyn spacegoat_worker::budget::MemoryReader>);
    });
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    let first_loads = || {
        running
            .err
            .text()
            .matches(&format!("model {} (fake-model) is being loaded", setup.model.sha256))
            .count()
    };
    assert_eq!(first_loads(), 1);
    // Over the default 8 GiB budget, then back down.
    readings.resident.store(16 * GIB, std::sync::atomic::Ordering::SeqCst);
    eventually_async(Duration::from_secs(10), "readiness was not withdrawn", || {
        running.err.text().contains("budget")
    })
    .await;
    readings.resident.store(GIB, std::sync::atomic::Ordering::SeqCst);
    // A newer list selects the second model: it is loaded, the first one let go.
    *panel.answer.lock().unwrap() = signed_list(2, FAR, vec![second.clone()]);
    eventually_async(Duration::from_secs(10), "the second model was not loaded", || {
        running
            .err
            .text()
            .contains(&format!("model {} (fake-model) is being loaded", second.sha256))
    })
    .await;
    // A newer list selects the first model again: the second is unloaded, and the first is not loaded again.
    *panel.answer.lock().unwrap() = signed_list(3, FAR, vec![setup.model.clone()]);
    eventually_async(Duration::from_secs(10), "the second model was not unloaded", || {
        running
            .err
            .text()
            .contains(&format!("model {} unloaded", second.sha256))
    })
    .await;
    // Many times the manager's tick and load back-off (50 ms and 200 ms in these tests).
    tokio::time::sleep(Duration::from_secs(2)).await;
    assert_eq!(first_loads(), 1, "{}", running.err.text());
    // The last `ready` the relay was sent takes no work, and a job is refused.
    let mut last = None;
    while let Ok(Some(frame)) = conn.next_within(Duration::from_millis(500)).await {
        assert_eq!(frame["t"], "ready", "{frame}");
        last = Some(frame);
    }
    assert_eq!(last.map(|frame| frame["slots"].clone()), Some(json!(0)));
    let (_, close) = conn.job(&job_id(1), request()).await;
    assert_eq!(close["status"], "refused");
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn a_model_process_that_ends_right_after_every_start_is_loaded_again_after_growing_waits() {
    let relay = FakeRelay::bind().await;
    let setup = setup(json!({"answer": answer_pieces()}), &relay.url(), NO_PANEL, FAR);
    let running = Running::start(&setup, |_| {});
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    assert_eq!(conn.ready().await["slots"], 1);
    // From now on `llama.pid` cannot be replaced (a directory holds its name): every start of the model process
    // succeeds, and its supervisor ends at once, before the process runs.
    let pid_file = setup.state.join("llama.pid");
    let pid = std::fs::read_to_string(&pid_file).unwrap();
    std::fs::remove_file(&pid_file).unwrap();
    std::fs::create_dir(&pid_file).unwrap();
    let killed = std::process::Command::new("kill")
        .args(["-KILL", pid.trim()])
        .status()
        .unwrap();
    assert!(killed.success());
    // fast_manager(): 200 ms doubling to 1 s, at most a quarter added.
    let waits = |text: &str| -> Vec<f64> {
        text.lines()
            .filter(|line| line.contains("ended:") && line.contains("loading it again in"))
            .filter_map(|line| {
                line.rsplit("loading it again in ")
                    .next()?
                    .strip_suffix(" s")?
                    .parse()
                    .ok()
            })
            .collect()
    };
    eventually(Duration::from_secs(15), "four reloads", || {
        waits(&running.err.text()).len() >= 4
    });
    let seen = waits(&running.err.text());
    assert!(seen[0] < 0.3, "{seen:?}");
    assert!(seen[3] >= 0.95, "the wait did not grow: {seen:?}");
    std::fs::remove_dir(&pid_file).unwrap();
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn a_model_process_that_ends_on_a_missing_model_file_is_loaded_again_once_the_file_is_back() {
    let relay = FakeRelay::bind().await;
    let setup = setup(json!({"answer": answer_pieces()}), &relay.url(), NO_PANEL, FAR);
    let running = Running::start(&setup, |_| {});
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    assert_eq!(conn.ready().await["slots"], 1);
    // The file goes, and the model process with it: the restart finds no file and the supervisor gives up.
    let file = setup.state.join("models").join(&setup.model.sha256);
    let content = std::fs::read(&file).unwrap();
    std::fs::remove_file(&file).unwrap();
    let pid = std::fs::read_to_string(setup.state.join("llama.pid")).unwrap();
    let killed = std::process::Command::new("kill")
        .args(["-KILL", pid.trim()])
        .status()
        .unwrap();
    assert!(killed.success());
    assert_eq!(conn.ready().await["slots"], 0);
    // Well past the model process's back-off (fast_process: 200 ms), so the supervisor has ended for want of the file.
    tokio::time::sleep(Duration::from_secs(2)).await;
    std::fs::write(&file, &content).unwrap();
    std::fs::set_permissions(&file, std::os::unix::fs::PermissionsExt::from_mode(0o600)).unwrap();
    // The manager loads it again (fast_manager: retries within a second), and the worker takes work again.
    let ready = loop {
        let frame = conn.next().await;
        if frame["t"] == "ready" && frame["slots"] != 0 {
            break frame;
        }
    };
    assert_eq!(ready["model"], setup.model.sha256);
    let (pieces, close) = conn.job(&job_id(1), request()).await;
    assert_eq!(pieces.len(), 3);
    assert_eq!(close["status"], "ok");
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn a_second_job_or_a_request_without_stream_is_refused_and_a_reused_id_is_bad_frame() {
    let relay = FakeRelay::bind().await;
    let pieces: Vec<String> = (0..20).map(|i| json!({"n": i}).to_string()).collect();
    let setup = setup(
        json!({"answer": pieces, "chunkDelayMs": 50}),
        &relay.url(),
        NO_PANEL,
        FAR,
    );
    let running = Running::start(&setup, |_| {});
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    let mut no_stream = request();
    no_stream["stream"] = json!(false);
    let (pieces, close) = conn.job(&job_id(1), no_stream).await;
    assert!(pieces.is_empty());
    assert_eq!(close["status"], "refused");
    assert!(
        setup.requests().is_empty(),
        "a request without stream reached the model"
    );

    conn.send(json!({"t": "job_open", "job": job_id(2), "lease": "lease-2", "req": request()}))
        .await;
    assert_eq!(conn.next().await["t"], "chunk");
    conn.send(json!({"t": "job_open", "job": job_id(3), "lease": "lease-3", "req": request()}))
        .await;
    let close = loop {
        let frame = conn.next().await;
        if frame["t"] == "job_close" {
            break frame;
        }
    };
    assert_eq!(close["job"], job_id(3));
    assert_eq!(close["status"], "refused");
    let (_, close) = conn.collect(&job_id(2)).await;
    assert_eq!(close["status"], "ok");

    // An id already used on this connection, even one refused: bad_frame, and the connection closes.
    conn.send(json!({"t": "job_open", "job": job_id(1), "lease": "lease-4", "req": request()}))
        .await;
    assert_eq!(conn.next().await, json!({"t": "error", "code": "bad_frame"}));
    conn.closed(&[]).await;
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn after_its_bad_frame_error_the_worker_sends_nothing_more_not_even_the_open_job_s_close() {
    let relay = FakeRelay::bind().await;
    let pieces: Vec<String> = (0..100).map(|i| json!({"n": i}).to_string()).collect();
    let setup = setup(
        json!({"answer": pieces, "chunkDelayMs": 50}),
        &relay.url(),
        NO_PANEL,
        FAR,
    );
    let running = Running::start(&setup, |_| {});
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    conn.send(json!({"t": "job_open", "job": job_id(1), "lease": "lease-1", "req": request()}))
        .await;
    assert_eq!(conn.next().await["t"], "chunk");
    conn.send(json!({"t": "nonsense"})).await;
    let mut after_error = Vec::new();
    let mut errored = false;
    while let Some(frame) = conn.next_within(WAIT).await.unwrap() {
        if errored {
            after_error.push(frame);
        } else if frame["t"] == "error" {
            assert_eq!(frame["code"], "bad_frame");
            errored = true;
        }
    }
    assert!(errored);
    assert!(after_error.is_empty(), "{after_error:?}");
    // The job was stopped: the model process sees its client go away.
    eventually_async(Duration::from_secs(5), "the job was not stopped", || setup.closed(0)).await;
    assert_eq!(running.stop(), 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn no_challenge_within_its_wait_closes_the_connection_and_the_worker_connects_again() {
    let relay = FakeRelay::bind().await;
    let setup = setup(json!({}), &relay.url(), NO_PANEL, FAR);
    // fast_relay(): the challenge is waited for 500 ms.
    let running = Running::start(&setup, |_| {});
    let mut conn = relay.accept().await;
    let upgraded = Instant::now();
    conn.closed(&[]).await;
    let waited = upgraded.elapsed();
    // The worker starts its wait when it reads the upgrade's answer, about when this test does: 50 ms either way.
    assert!(
        waited >= Duration::from_millis(450) && waited < Duration::from_secs(3),
        "{waited:?}"
    );
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    assert!(running.err.text().contains("no challenge"), "{}", running.err.text());
    assert_eq!(running.stop(), 0);
}
