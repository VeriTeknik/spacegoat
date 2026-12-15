// SPDX-License-Identifier: AGPL-3.0-or-later
//! What `enroll` was told (`config.json`), what `pause` and `drain` ask of the running worker (`control.json`), and the
//! `workerId` the hub service gave at pairing (`worker.id`).
//!
//! `config.json` is `{"version": 1, "baseUrl": "https://panel", "relay": "wss://relay"}`: the panel's origin, where
//! pairing and the model list are asked for, and the relay's origin, whose `/v1/worker/connect` the worker connects to
//! (`spec/worker.md` sections 3 and 4.1). Both are origins only: no path, query, fragment or credentials, since the
//! request path is part of what is signed. `https` and `wss` only. Plain `http` and `ws` only for this very machine
//! (`127.0.0.1` or `[::1]`), and only when the caller allows them (`cli::Options::allow_loopback_http`, set by tests
//! and never by the binary). A `config.json` is read with that allowance, since only a caller that had it could have
//! written such addresses; what connects refuses plain `http` again unless it has it too (`enroll::Panel`).
//!
//! `control.json` is `{"version": 1, "mode": "pause" | "drain", "since": <UTC text>}`. It is a request the running
//! worker reads while it runs (`engine`, `relay`), without a restart: `pause` takes no new job and keeps the
//! connection; `drain` takes no new job, lets the open one finish and then stops `run`. `pause --off` and `drain --off`
//! remove the marker. The worker that stopped after a drain removes its marker; a drain marker found when `run`
//! starts (asked of a worker that was not running) is removed then, and the worker runs.

use std::fmt;
use std::fs::OpenOptions;
use std::io::{self, Read};
use std::net::{Ipv4Addr, Ipv6Addr};
use std::path::Path;

use crate::fsutil::{open_regular, remove_own_file, write_own_file};

/// The format of `config.json` and `control.json`.
pub const FORMAT_VERSION: u64 = 1;

/// The largest file of this module that is read.
const MAX_FILE: u64 = 4096;

/// The optional keys of `config.json` that `models::Settings` reads: set by hand, kept by `Config::write`.
pub const MODEL_SETTINGS: [&str; 4] = [
    "trustedListKey",
    "memoryBudgetBytes",
    "diskQuotaBytes",
    "freeMemoryFloorBytes",
];

/// The hosts plain `http` and `ws` are allowed to.
const LOCAL_HOSTS: [&str; 2] = ["127.0.0.1", "::1"];

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Config {
    pub base_url: String,
    pub relay: String,
}

/// Why a file of this module could not be read or written, with its name.
#[derive(Debug)]
pub struct FileError(pub &'static str, pub io::Error);

impl fmt::Display for FileError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}: {}", self.0, self.1)
    }
}

impl std::error::Error for FileError {}

/// `config.json` as an object of format `FORMAT_VERSION`, or `None` when there is none (`models::Settings`).
pub(crate) fn read_config_object(path: &Path) -> io::Result<Option<serde_json::Map<String, serde_json::Value>>> {
    match read_small(path)? {
        Some(text) => object_of(&text, "not a worker configuration").map(Some),
        None => Ok(None),
    }
}

fn read_small(path: &Path) -> io::Result<Option<Vec<u8>>> {
    let file = match open_regular(path, OpenOptions::new().read(true)) {
        Ok(file) => file,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(error) => return Err(error),
    };
    // One byte past the limit is read, so a longer file is refused rather than read as its first part.
    let mut text = Vec::new();
    file.take(MAX_FILE + 1).read_to_end(&mut text)?;
    if text.len() as u64 > MAX_FILE {
        return Err(invalid("over 4096 bytes"));
    }
    Ok(Some(text))
}

fn invalid(what: &'static str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, what)
}

/// A JSON object of format `FORMAT_VERSION`; a newer or unknown format is refused, never read as something else.
fn object_of(text: &[u8], what: &'static str) -> io::Result<serde_json::Map<String, serde_json::Value>> {
    let value: serde_json::Value = serde_json::from_slice(text).map_err(|_| invalid(what))?;
    let serde_json::Value::Object(object) = value else {
        return Err(invalid(what));
    };
    match object.get("version").and_then(serde_json::Value::as_u64) {
        Some(FORMAT_VERSION) => Ok(object),
        Some(_) => Err(invalid("written by another version of this program")),
        None => Err(invalid(what)),
    }
}

impl Config {
    /// The two addresses, checked (see the module). Plain `http` and `ws` to this very machine only when
    /// `allow_loopback` is set.
    pub fn new(base_url: &str, relay: &str, allow_loopback: bool) -> Result<Self, String> {
        Ok(Self {
            base_url: origin(base_url, "https", "http", allow_loopback).map_err(|why| format!("--base-url: {why}"))?,
            relay: relay_origin(relay, allow_loopback).map_err(|why| format!("--relay: {why}"))?,
        })
    }

    pub fn read(path: &Path) -> Result<Option<Self>, FileError> {
        let error = |e| FileError(crate::statedir::CONFIG_FILE, e);
        let Some(text) = read_small(path).map_err(error)? else {
            return Ok(None);
        };
        let object = object_of(&text, "not a worker configuration").map_err(error)?;
        let field = |name: &str| object.get(name).and_then(serde_json::Value::as_str);
        match (field("baseUrl"), field("relay")) {
            (Some(base_url), Some(relay)) => Self::new(base_url, relay, true)
                .map(Some)
                .map_err(|why| error(io::Error::new(io::ErrorKind::InvalidData, why))),
            _ => Err(error(invalid("not a worker configuration"))),
        }
    }

    /// Record the two addresses. The model settings a person put in `config.json` by hand (`MODEL_SETTINGS`, read by
    /// `models::Settings`) are kept as they were; a file that cannot be read keeps nothing.
    pub fn write(&self, path: &Path) -> Result<(), FileError> {
        let mut body = serde_json::Map::new();
        body.insert("version".to_owned(), FORMAT_VERSION.into());
        body.insert("baseUrl".to_owned(), self.base_url.clone().into());
        body.insert("relay".to_owned(), self.relay.clone().into());
        if let Ok(Some(text)) = read_small(path)
            && let Ok(old) = object_of(&text, "not a worker configuration")
        {
            for name in MODEL_SETTINGS {
                if let Some(value) = old.get(name) {
                    body.insert(name.to_owned(), value.clone());
                }
            }
        }
        let body = serde_json::Value::Object(body);
        write_own_file(path, format!("{body}\n").as_bytes()).map_err(|e| FileError(crate::statedir::CONFIG_FILE, e))
    }
}

/// `scheme://host[:port]` with the scheme and host in lowercase, or why `url` is not one. `secure` is the scheme
/// required; `local` the plain one allowed for this very machine only, and only when `allow_local`.
fn origin(url: &str, secure: &str, local: &str, allow_local: bool) -> Result<String, &'static str> {
    let (scheme, rest) = url.split_once("://").ok_or("not a URL")?;
    let scheme = scheme.to_ascii_lowercase();
    if scheme != secure && !(allow_local && scheme == local) {
        return Err(if secure == "https" {
            "must be https"
        } else {
            "must be wss"
        });
    }
    let end = rest.find(['/', '?', '#']).unwrap_or(rest.len());
    let (authority, tail) = rest.split_at(end);
    if !tail.is_empty() && tail != "/" {
        return Err("an origin only: no path, query or fragment");
    }
    if authority.contains('@') {
        return Err("an origin only: no credentials");
    }
    let (host, port) = split_host_port(authority)?;
    let host = host.to_ascii_lowercase();
    if scheme == local && !LOCAL_HOSTS.contains(&host.as_str()) {
        return Err(if secure == "https" {
            "must be https (http only for 127.0.0.1 or [::1])"
        } else {
            "must be wss (ws only for 127.0.0.1 or [::1])"
        });
    }
    let name = if host.contains(':') { format!("[{host}]") } else { host };
    Ok(match port {
        Some(port) => format!("{scheme}://{name}:{port}"),
        None => format!("{scheme}://{name}"),
    })
}

/// The relay's origin: `wss` on port 443 only, so it names no port (`spec/worker.md` section 4.1); plain `ws` to
/// this very machine, on any port, when `allow_local`.
fn relay_origin(url: &str, allow_local: bool) -> Result<String, &'static str> {
    let origin = origin(url, "wss", "ws", allow_local)?;
    // The host name is what the relay's challenge must name (`spec/worker.md` section 4.2): no trailing dot, and a
    // name a certificate can be for. Refused here, at `enroll`, rather than by `run` once paired.
    // An address literal is refused too: the worker compares the challenge's `relay` with the host as it was typed,
    // and the contract supports a host name only (section 4.1). Plain `ws` to this very machine (`127.0.0.1` or
    // `[::1]`, only when `allow_local`) is the one exception, for tests.
    let (scheme, host) = origin.split_once("://").unwrap_or(("", ""));
    let name = if host.starts_with('[') {
        None
    } else {
        Some(host.rsplit_once(':').map_or(host, |(name, _)| name))
    };
    // A resolver also reads the numeric spellings of an IPv4 address (`2130706433`, `127.1`, `0x7f.0.0.1`) as an
    // address. Each of them ends in a label that is all digits or starts with `0x`, and no host name does.
    let literal = name.is_none_or(|name| {
        let last = name.rsplit('.').next().unwrap_or(name);
        name.parse::<Ipv4Addr>().is_ok()
            || (!last.is_empty() && last.bytes().all(|b| b.is_ascii_digit()))
            || last.starts_with("0x")
            || last.starts_with("0X")
    });
    if literal && scheme != "ws" {
        return Err("an IP address: name the relay by its host name");
    }
    if let Some(host) = name.filter(|_| !literal)
        && !is_host_name(host)
    {
        return Err("not a host name: an empty label, a trailing dot, or a label that starts or ends with a hyphen");
    }
    match origin.strip_prefix("wss://") {
        Some(authority) => {
            let host_end = authority.rfind(']').map_or(0, |at| at + 1);
            match authority
                .get(host_end..)
                .and_then(|rest| rest.rfind(':').and_then(|at| rest.get(at + 1..)))
            {
                None => Ok(origin),
                Some("443") => Ok(origin.trim_end_matches(":443").to_owned()),
                Some(_) => Err("must be wss on port 443: name no other port"),
            }
        }
        None => Ok(origin),
    }
}

/// Whether `host` is a host name of labels joined by single dots: each label 1 to 63 letters, digits and hyphens,
/// neither starting nor ending with a hyphen, and no dot at either end.
pub fn is_host_name(host: &str) -> bool {
    !host.is_empty()
        && host.len() <= 253
        && host.split('.').all(|label| {
            !label.is_empty()
                && label.len() <= 63
                && !label.starts_with('-')
                && !label.ends_with('-')
                && label.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-')
        })
}

/// The host (an IPv6 address without its brackets) and the port, if one is given.
fn split_host_port(authority: &str) -> Result<(&str, Option<u16>), &'static str> {
    let (host, port) = if let Some(inside) = authority.strip_prefix('[') {
        let (address, after) = inside.split_once(']').ok_or("unclosed IPv6 address")?;
        address.parse::<Ipv6Addr>().map_err(|_| "not an IPv6 address")?;
        let port = match after {
            "" => None,
            _ => Some(after.strip_prefix(':').ok_or("malformed port")?),
        };
        (address, port)
    } else {
        let (host, port) = match authority.split_once(':') {
            Some((host, port)) => (host, Some(port)),
            None => (authority, None),
        };
        let label = |b: u8| b.is_ascii_alphanumeric() || b == b'-' || b == b'.';
        if host.is_empty() || !host.bytes().all(label) {
            return Err("no host, or not a host name");
        }
        (host, port)
    };
    let port = match port {
        None => None,
        Some(digits) => {
            if digits.is_empty() || digits.len() > 5 || !digits.bytes().all(|b| b.is_ascii_digit()) {
                return Err("malformed port");
            }
            match digits.parse::<u16>() {
                Ok(port) if port > 0 => Some(port),
                _ => return Err("malformed port"),
            }
        }
    };
    Ok((host, port))
}

/// What the owner asked of the running worker.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Mode {
    Pause,
    Drain,
}

impl Mode {
    pub fn as_str(self) -> &'static str {
        match self {
            Self::Pause => "pause",
            Self::Drain => "drain",
        }
    }
}

/// The marker `pause` and `drain` leave: what was asked, and since when.
pub fn read_control(path: &Path) -> Result<Option<Mode>, FileError> {
    let error = |e| FileError(crate::statedir::CONTROL_FILE, e);
    let Some(text) = read_small(path).map_err(error)? else {
        return Ok(None);
    };
    let object = object_of(&text, "not a control marker").map_err(error)?;
    match object.get("mode").and_then(serde_json::Value::as_str) {
        Some("pause") => Ok(Some(Mode::Pause)),
        Some("drain") => Ok(Some(Mode::Drain)),
        _ => Err(error(invalid("not a control marker"))),
    }
}

pub fn write_control(path: &Path, mode: Mode) -> Result<(), FileError> {
    let body = serde_json::json!({
        "version": FORMAT_VERSION,
        "mode": mode.as_str(),
        "since": crate::consent::utc_now_text(),
    });
    write_own_file(path, format!("{body}\n").as_bytes()).map_err(|e| FileError(crate::statedir::CONTROL_FILE, e))
}

pub fn remove_control(path: &Path) -> Result<bool, FileError> {
    remove_own_file(path).map_err(|e| FileError(crate::statedir::CONTROL_FILE, e))
}

/// The `workerId` pairing recorded: a lowercase UUID on one line.
pub fn read_worker_id(path: &Path) -> Result<Option<String>, FileError> {
    let error = |e| FileError(crate::statedir::ID_FILE, e);
    let Some(text) = read_small(path).map_err(error)? else {
        return Ok(None);
    };
    let id = text.strip_suffix(b"\n").unwrap_or(&text);
    match std::str::from_utf8(id) {
        Ok(id) if is_lowercase_uuid(id) => Ok(Some(id.to_owned())),
        _ => Err(error(invalid("not a worker id"))),
    }
}

/// Record the `workerId` pairing gave: atomically, readable by its owner only (`fsutil::write_own_file`). An id that
/// is not a lowercase UUID is refused, never written.
pub fn write_worker_id(path: &Path, id: &str) -> Result<(), FileError> {
    let error = |e| FileError(crate::statedir::ID_FILE, e);
    if !is_lowercase_uuid(id) {
        return Err(error(invalid("not a worker id")));
    }
    write_own_file(path, format!("{id}\n").as_bytes()).map_err(error)
}

/// `xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx` in lowercase hexadecimal.
pub fn is_lowercase_uuid(text: &str) -> bool {
    text.len() == 36
        && text.bytes().enumerate().all(|(i, b)| match i {
            8 | 13 | 18 | 23 => b == b'-',
            _ => b.is_ascii_digit() || (b'a'..=b'f').contains(&b),
        })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_file_over_the_limit_is_refused_not_read_as_its_first_part() {
        let dir = std::env::temp_dir().join(format!("spacegoat-worker-config-limit-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        assert!(std::fs::create_dir_all(&dir).is_ok());
        let path = dir.join("config.json");
        let good = r#"{"version":1,"baseUrl":"https://panel.example","relay":"wss://relay.example"}"#;
        // A whole configuration in the first 4096 bytes, then more than the limit allows.
        let mut text = good.to_owned();
        text.push_str(&" ".repeat(4096 - good.len()));
        text.push_str("not json");
        assert!(std::fs::write(&path, &text).is_ok());
        assert!(Config::read(&path).is_err());
        // Exactly at the limit it is read.
        assert!(std::fs::write(&path, &text[..4096]).is_ok());
        assert!(matches!(Config::read(&path), Ok(Some(_))));
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn an_origin_is_kept_in_lowercase_and_nothing_else_is_taken() {
        assert_eq!(
            origin("HTTPS://Panel.Example/", "https", "http", false),
            Ok("https://panel.example".to_owned())
        );
        assert_eq!(
            origin("wss://relay.example:8443", "wss", "ws", false),
            Ok("wss://relay.example:8443".to_owned())
        );
        assert_eq!(
            origin("ws://[::1]:9000", "wss", "ws", true),
            Ok("ws://[::1]:9000".to_owned())
        );
        assert_eq!(origin("ws://[::1]:9000", "wss", "ws", false), Err("must be wss"));
        assert_eq!(
            origin("http://127.0.0.1:8080", "https", "http", false),
            Err("must be https")
        );
        for refused in [
            "http://127.0.0.1.evil.example",
            "https://panel.example?x",
            "https://panel.example:0",
            "https://panel.example:65536",
            "https://",
            "panel.example",
        ] {
            assert!(origin(refused, "https", "http", true).is_err(), "{refused}");
        }
    }

    #[test]
    fn the_relay_is_wss_on_port_443_only() {
        assert_eq!(
            relay_origin("wss://relay.example", false),
            Ok("wss://relay.example".to_owned())
        );
        assert_eq!(
            relay_origin("wss://relay.example:443", false),
            Ok("wss://relay.example".to_owned())
        );
        assert!(relay_origin("wss://relay.example:8443", false).is_err());
        assert!(relay_origin("wss://[2001:db8::1]:8443", false).is_err());
        assert_eq!(
            relay_origin("ws://127.0.0.1:9000", true),
            Ok("ws://127.0.0.1:9000".to_owned())
        );
        assert_eq!(relay_origin("ws://[::1]:9000", true), Ok("ws://[::1]:9000".to_owned()));
        assert!(Config::new("https://panel.example", "wss://relay.example:8443", false).is_err());
    }

    #[test]
    fn a_relay_host_name_with_an_empty_label_a_trailing_dot_or_a_hyphen_at_a_label_s_end_is_refused() {
        for refused in [
            "wss://relay.example.",
            "wss://relay..example",
            "wss://.relay.example",
            "wss://-relay.example",
            "wss://relay-.example",
            "wss://relay.-example",
            "wss://relay.example-",
        ] {
            assert!(relay_origin(refused, false).is_err(), "{refused}");
            assert!(
                Config::new("https://panel.example", refused, false).is_err(),
                "{refused}"
            );
        }
        for taken in ["wss://relay.example", "wss://re-lay.example", "wss://r.e"] {
            assert!(relay_origin(taken, false).is_ok(), "{taken}");
        }
    }

    #[test]
    fn a_relay_named_by_an_ip_address_is_refused_but_plain_ws_to_this_machine() {
        // The challenge names the relay by its host name (`spec/worker.md` sections 4.1 and 4.2): an address literal
        // is not supported, except plain `ws` to this very machine, which only a caller allowing it gets (tests).
        for refused in [
            "wss://[2001:db8::1]",
            "wss://[::1]",
            "wss://192.0.2.1",
            "wss://127.0.0.1",
            "wss://192.0.2.1:443",
            "wss://2130706433",
            "wss://127.1",
            "wss://0x7f.0.0.1",
            "wss://0X7F000001",
            "wss://relay.example.123",
        ] {
            for allow_local in [false, true] {
                assert_eq!(
                    relay_origin(refused, allow_local),
                    Err("an IP address: name the relay by its host name"),
                    "{refused}"
                );
            }
            assert!(
                Config::new("https://panel.example", refused, false).is_err(),
                "{refused}"
            );
        }
        assert!(relay_origin("ws://127.0.0.1:9000", true).is_ok());
        assert!(relay_origin("ws://[::1]:9000", true).is_ok());
    }

    #[test]
    fn a_worker_id_is_a_lowercase_uuid() {
        assert!(is_lowercase_uuid("00000000-0000-4000-8000-000000000002"));
        assert!(!is_lowercase_uuid("00000000-0000-4000-8000-00000000000A"));
        assert!(!is_lowercase_uuid("00000000000040008000000000000002"));
    }
}
