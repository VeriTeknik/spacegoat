// SPDX-License-Identifier: AGPL-3.0-or-later
//! The worker as its own process, with the switches the real binary never sets, for `tests/no_listen.rs` and
//! `tests/no_content_log.rs` only: plain `ws` and `http` to 127.0.0.1, the published test key for model lists, the
//! model process pin of the file named by `SGW_TEST_PIN` (the fake llama-server's digest), and short waits. It is
//! built by `cargo test` and never part of a release.

use std::process::ExitCode;
use std::time::Duration;

use spacegoat_worker::cli::{self, Options, RunSetup};
use spacegoat_worker::{engine, inference, relay};

fn main() -> ExitCode {
    let pin = std::env::var_os("SGW_TEST_PIN")
        .and_then(|path| std::fs::read_to_string(path).ok())
        .and_then(|text| inference::Pin::parse(&text).ok());
    let options = Options {
        allow_loopback_http: true,
        trust_test_list_key: true,
        run: RunSetup {
            pin,
            relay: relay::Timing {
                reconnect_base: Duration::from_millis(200),
                reconnect_cap: Duration::from_secs(1),
                refused_wait: Duration::from_secs(1),
                tick: Duration::from_millis(100),
                ..relay::Timing::contract()
            },
            model_process: inference::Timing {
                poll: Duration::from_millis(50),
                health_timeout: Duration::from_millis(500),
                backoff_base: Duration::from_millis(200),
                backoff_cap: Duration::from_secs(1),
                watch_every: Duration::from_secs(1),
                watch_timeout: Duration::from_secs(1),
                ..inference::Timing::contract()
            },
            manager: engine::ManagerTiming {
                retry_base: Duration::from_millis(200),
                retry_cap: Duration::from_secs(1),
                tick: Duration::from_millis(100),
                ..engine::ManagerTiming::contract()
            },
            ..RunSetup::default()
        },
        ..Options::default()
    };
    let code = cli::run_with_signals(
        std::env::args_os().skip(1),
        &mut std::io::stdin().lock(),
        &mut std::io::stdout().lock(),
        &mut std::io::stderr().lock(),
        options,
    );
    ExitCode::from(code)
}
