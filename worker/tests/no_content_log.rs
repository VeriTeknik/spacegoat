// SPDX-License-Identifier: AGPL-3.0-or-later
//! A prompt and its answer stay in memory (`spec/worker.md` section 8): marked text sent through the worker, run as
//! its own process (`examples/test-worker`), is found neither in anything it printed nor in any file of its state
//! directory. The markers go through every path that could carry them: a job that runs (prompt in, answer out), a
//! job the model answers 500 with the prompt in its body, a frame the worker does not understand, a lease of the
//! wrong form. That the relay did receive the marked answer shows the markers really passed through.
#![allow(clippy::unwrap_used, clippy::expect_used, clippy::panic, clippy::indexing_slicing)]

mod common;

use common::*;
use serde_json::json;

fn marker(what: &str) -> String {
    let mut random = [0u8; 8];
    getrandom::fill(&mut random).unwrap();
    let hex: String = random.iter().map(|b| format!("{b:02x}")).collect();
    format!("{what}mark{hex}")
}

#[tokio::test(flavor = "multi_thread")]
async fn no_prompt_and_no_answer_reach_the_log_or_the_state_directory() {
    let relay = FakeRelay::bind().await;
    let setup = setup(json!({"echo": true, "failWhen": "fail-"}), &relay.url(), NO_PANEL, FAR);
    let prompt = marker("prompt");
    let answer: String = prompt.chars().rev().collect();
    let failing = format!("fail-{}", marker("failing"));
    let frame_marker = marker("frame");
    let lease_marker = marker("lease");

    let worker = Process::start(&setup);
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    let request = |content: &str| {
        json!({"messages": [{"role": "system", "content": "be brief"}, {"role": "user", "content": content}],
               "stream": true})
    };
    let (pieces, close) = conn.job(&job_id(1), request(&prompt)).await;
    assert_eq!(close["status"], "ok", "{close}");
    // The positive control: the marked answer did pass through the worker.
    assert!(pieces.iter().any(|piece| piece.contains(&answer)), "{pieces:?}");
    assert!(setup.requests()[0].to_string().contains(&prompt));

    let (pieces, close) = conn.job(&job_id(2), request(&failing)).await;
    assert!(pieces.is_empty());
    assert_eq!(close["status"], "error");

    conn.send(json!({"t": "nonsense", "x": frame_marker})).await;
    conn.closed(&["error"]).await;
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    conn.send(
        json!({"t": "job_open", "job": job_id(3), "lease": format!("{lease_marker} x"), "req": request(&prompt)}),
    )
    .await;
    conn.closed(&["error"]).await;
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    drop(conn);

    let (out, err) = (worker.out.clone(), worker.err.clone());
    assert_eq!(worker.stop(), 0);
    let printed = format!("{}{}", out.text(), err.text());
    // The log does carry the jobs: their ids, statuses and sizes.
    assert!(
        printed.contains(&job_id(1)) && printed.contains("ok after"),
        "{printed}"
    );
    let markers = [&prompt, &answer, &failing, &frame_marker, &lease_marker];
    for marker in markers {
        assert!(!printed.contains(marker.as_str()), "{marker} was printed:\n{printed}");
    }
    let files = files_under(&setup.state);
    assert!(files.len() > 5, "{files:?}");
    for file in files {
        let bytes = std::fs::read(&file).unwrap();
        for marker in markers {
            assert!(
                !bytes.windows(marker.len()).any(|window| window == marker.as_bytes()),
                "{marker} is in {}",
                file.display()
            );
        }
    }
}
