// SPDX-License-Identifier: AGPL-3.0-or-later
//! The worker opens no listening socket of its own, and its model process listens only on its Unix socket
//! (`spec/worker.md` section 8): checked on the worker run as its own process (`examples/test-worker`) while it is
//! connected to a relay and has run a job. Its only TCP connections are to the relay (the panel of this test is not
//! reachable). On Linux the sockets are read from `/proc` (`/proc/<pid>/fd` against `/proc/net/{tcp,tcp6,udp,udp6,
//! unix}`); on macOS from `lsof` and `netstat`. Elsewhere, or with neither, the test fails unless `SPACEGOAT_SKIP_NO_LISTEN` is set,
//! and then says that it was skipped and why.
#![allow(clippy::unwrap_used, clippy::expect_used, clippy::panic, clippy::indexing_slicing)]

mod common;

use std::path::Path;

use common::*;
use serde_json::json;

/// One socket of a process: what it is, and whether it listens.
#[derive(Debug)]
struct SocketSeen {
    kind: &'static str,
    listening: bool,
    /// For TCP, the remote port of a connection; for a Unix socket, its path.
    detail: String,
}

#[cfg(target_os = "linux")]
fn sockets_of(pid: u32) -> Result<Vec<SocketSeen>, String> {
    use std::collections::HashSet;
    let mut inodes = HashSet::new();
    let fds = std::fs::read_dir(format!("/proc/{pid}/fd")).map_err(|e| format!("/proc/{pid}/fd: {e}"))?;
    for fd in fds.flatten() {
        if let Ok(target) = std::fs::read_link(fd.path()) {
            let target = target.to_string_lossy().into_owned();
            if let Some(inode) = target.strip_prefix("socket:[").and_then(|rest| rest.strip_suffix(']')) {
                inodes.insert(inode.to_owned());
            }
        }
    }
    let mut seen = Vec::new();
    for (file, kind) in [("tcp", "tcp"), ("tcp6", "tcp"), ("udp", "udp"), ("udp6", "udp")] {
        let text = match std::fs::read_to_string(format!("/proc/{pid}/net/{file}")) {
            Ok(text) => text,
            // A table that is not there is a family this kernel does not have (IPv6 turned off): no socket of it is
            // open. Any other error is a reading this test cannot trust.
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => String::new(),
            Err(error) => return Err(format!("/proc/{pid}/net/{file}: {error}")),
        };
        for line in text.lines().skip(1) {
            let fields: Vec<&str> = line.split_whitespace().collect();
            if fields.len() < 10 || !inodes.contains(fields[9]) {
                continue;
            }
            let remote_port = fields[2]
                .rsplit(':')
                .next()
                .and_then(|hex| u16::from_str_radix(hex, 16).ok());
            seen.push(SocketSeen {
                kind,
                // TCP state 0A is LISTEN; a bound UDP socket takes datagrams from anyone.
                listening: kind == "udp" || fields[3] == "0A",
                detail: format!("remote port {}", remote_port.unwrap_or(0)),
            });
        }
    }
    let text = std::fs::read_to_string(format!("/proc/{pid}/net/unix")).map_err(|e| format!("/proc/net/unix: {e}"))?;
    for line in text.lines().skip(1) {
        let fields: Vec<&str> = line.split_whitespace().collect();
        if fields.len() < 7 || !inodes.contains(fields[6]) {
            continue;
        }
        let flags = u32::from_str_radix(fields[3], 16).unwrap_or(0);
        seen.push(SocketSeen {
            kind: "unix",
            // __SO_ACCEPTCON: the socket listens.
            listening: flags & 0x0001_0000 != 0,
            detail: fields.get(7).copied().unwrap_or("").to_owned(),
        });
    }
    Ok(seen)
}

#[cfg(target_os = "macos")]
fn sockets_of(pid: u32) -> Result<Vec<SocketSeen>, String> {
    let lsof = |args: &[&str]| -> Result<Vec<String>, String> {
        let output = std::process::Command::new("/usr/sbin/lsof")
            .args(["-nP", "-a", "-p", &pid.to_string(), "-F", "n"])
            .args(args)
            .output()
            .map_err(|e| format!("lsof: {e}"))?;
        Ok(String::from_utf8_lossy(&output.stdout)
            .lines()
            .filter_map(|line| line.strip_prefix('n').map(str::to_owned))
            .collect())
    };
    let mut seen = Vec::new();
    for name in lsof(&["-iTCP", "-sTCP:LISTEN"])? {
        seen.push(SocketSeen {
            kind: "tcp",
            listening: true,
            detail: name,
        });
    }
    for name in lsof(&["-iTCP", "-sTCP:ESTABLISHED"])? {
        let remote = name.rsplit("->").next().unwrap_or("").rsplit(':').next().unwrap_or("0");
        seen.push(SocketSeen {
            kind: "tcp",
            listening: false,
            detail: format!("remote port {remote}"),
        });
    }
    for name in lsof(&["-iUDP"])? {
        seen.push(SocketSeen {
            kind: "udp",
            listening: true,
            detail: name,
        });
    }
    // lsof shows a Unix socket's path on the socket bound to it and also on every connection that socket accepted
    // (and a connecting end as `->0x...`), so the path alone does not tell a listener. netstat does: only the bound
    // socket holds the file's vnode (its `Inode` column); an accepted connection shows 0. lsof's device field (`d`)
    // is the socket's address, netstat's first column.
    let netstat = std::process::Command::new("/usr/sbin/netstat")
        .args(["-f", "unix", "-an"])
        .output()
        .map_err(|e| format!("netstat: {e}"))?;
    let vnode_of: std::collections::HashMap<String, String> = String::from_utf8_lossy(&netstat.stdout)
        .lines()
        .filter_map(|line| {
            let fields: Vec<&str> = line.split_whitespace().collect();
            Some((fields.first()?.to_lowercase(), (*fields.get(4)?).to_owned()))
        })
        .collect();
    let output = std::process::Command::new("/usr/sbin/lsof")
        .args(["-nP", "-a", "-p", &pid.to_string(), "-U", "-F", "dn"])
        .output()
        .map_err(|e| format!("lsof: {e}"))?;
    let mut address = String::new();
    for line in String::from_utf8_lossy(&output.stdout).lines() {
        if let Some(device) = line.strip_prefix('d') {
            device.trim_start_matches("0x").to_lowercase().clone_into(&mut address);
        } else if let Some(name) = line.strip_prefix('n') {
            // A socket netstat did not list (it closed in between) counts as bound if it shows a path: a reading that
            // cannot tell is never read as "not listening".
            let listening = match vnode_of.get(&address) {
                Some(vnode) => vnode != "0",
                None => name.starts_with('/'),
            };
            seen.push(SocketSeen {
                kind: "unix",
                listening,
                detail: name.to_owned(),
            });
        }
    }
    Ok(seen)
}

#[cfg(not(any(target_os = "linux", target_os = "macos")))]
fn sockets_of(_pid: u32) -> Result<Vec<SocketSeen>, String> {
    Err("this platform has neither /proc nor the lsof this test reads".to_owned())
}

fn skip_or_fail(why: &str) {
    if std::env::var_os("SPACEGOAT_SKIP_NO_LISTEN").is_some() {
        eprintln!("no_listen SKIPPED: {why} (SPACEGOAT_SKIP_NO_LISTEN is set)");
        return;
    }
    panic!("no_listen cannot read this machine's sockets: {why}; set SPACEGOAT_SKIP_NO_LISTEN to skip it");
}

#[tokio::test(flavor = "multi_thread")]
async fn the_worker_listens_on_nothing_and_its_model_process_only_on_its_socket() {
    let relay = FakeRelay::bind().await;
    let setup = setup(
        json!({"answer": [json!({"choices": [{"delta": {"content": "x"}}]}).to_string()], "chunkDelayMs": 0}),
        &relay.url(),
        NO_PANEL,
        FAR,
    );
    let worker = Process::start(&setup);
    let mut conn = relay.accept().await;
    conn.handshake(&setup.public_key()).await;
    conn.ready().await;
    let (_, close) = conn
        .job(
            &job_id(1),
            json!({"messages": [{"role": "user", "content": "hi"}], "stream": true}),
        )
        .await;
    assert_eq!(close["status"], "ok");
    let child: u32 = std::fs::read_to_string(setup.state.join("llama.pid"))
        .unwrap()
        .trim()
        .parse()
        .unwrap();
    // A connection held open to the model process's socket, as the worker's own requests hold one while they run:
    // the end the model process accepted carries the socket's path too, and must not be read as a second listener.
    let _held = std::os::unix::net::UnixStream::connect(setup.state.join("llama.sock")).unwrap();
    std::thread::sleep(std::time::Duration::from_millis(300));

    let worker_sockets = match sockets_of(worker.pid()) {
        Ok(seen) => seen,
        Err(why) => {
            drop(worker);
            return skip_or_fail(&why);
        }
    };
    let child_sockets = sockets_of(child).unwrap();
    eprintln!(
        "worker {}: {worker_sockets:?}\nmodel process {child}: {child_sockets:?}",
        worker.pid()
    );

    // The worker: no socket that listens, and TCP connections only to the relay.
    for socket in &worker_sockets {
        assert!(!socket.listening, "the worker listens: {socket:?}");
        if socket.kind == "tcp" {
            assert_eq!(socket.detail, format!("remote port {}", relay.port), "{socket:?}");
        }
    }
    assert!(
        worker_sockets.iter().any(|s| s.kind == "tcp"),
        "the relay connection was not seen, so the reading is not trusted: {worker_sockets:?}"
    );
    // The model process: one listening socket, its Unix socket in the state directory.
    let socket_path = setup.state.join("llama.sock");
    let listening: Vec<&SocketSeen> = child_sockets.iter().filter(|s| s.listening).collect();
    assert_eq!(listening.len(), 1, "{child_sockets:?}");
    assert_eq!(listening[0].kind, "unix");
    assert!(
        Path::new(&listening[0].detail).ends_with(socket_path.strip_prefix("/").unwrap_or(&socket_path)),
        "{:?} is not {}",
        listening[0],
        socket_path.display()
    );
    assert!(child_sockets.iter().all(|s| s.kind == "unix"), "{child_sockets:?}");
    assert_eq!(worker.stop(), 0);
}
