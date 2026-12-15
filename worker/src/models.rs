// SPDX-License-Identifier: AGPL-3.0-or-later
//! The signed model list, the model files and their digests (`spec/worker.md` section 7).
//!
//! The hub service tells a worker which models it may load through a list signed by a release key kept offline:
//!
//! ```text
//! GET /api/ops/workers/models, signed as worker:<id>
//! -> {"list":{"v":1,"seq":3,"expires":"2027-01-06T00:00:00.000Z","models":[{...}]},"sig":"<base64url>"}
//! signed bytes: "spacegoat-model-list/v1\n" + canonical JSON of `list` (spec/protocol.md section 2)
//! ```
//!
//! What this module decides, and where:
//!
//! - **Whose list.** `TrustRoot::resolve`: a `trustedListKey` in `config.json` (a build made by someone else) wins and
//!   is `self_built`; otherwise the key this build embeds, `OFFICIAL_LIST_KEY`. No official key exists yet: the one
//!   embedded is the PUBLISHED TEST KEY `vector-key-1` (`OFFICIAL_LIST_KEY_IS_PLACEHOLDER`), whose private half anyone
//!   has, so it is trusted only when the caller asks for it (`cli::Options::trust_test_list_key`, set by tests, never
//!   by the binary) and is reported as `test_key`, never as `official`. A build with the `official-release` feature
//!   does not compile while the placeholder is embedded.
//! - **Which list.** `read_answer` reads the answer strictly: canonical JSON values only (no floating-point number, no
//!   integer beyond 2^53 - 1, no key given twice), exactly the contract's fields, each of its form; it rebuilds the
//!   signed bytes from the typed fields and verifies the signature. `Catalog::offer` then takes it only when
//!   `expires` is later than the clock and `seq` is not lower than the highest `seq` taken before
//!   (`model-list.seq`, which survives restarts). A list not taken changes nothing: the one held is kept.
//! - **Whether a model may run.** `Catalog::readiness`, asked again before every `ready` and every job, never set once
//!   at fetch time: no list, an expired list (the held one expires as the clock passes `expires`), or no model whose
//!   `minMemoryBytes` fits the memory budget and whose `bytes` fit the disk quota, each says why in plain words, and
//!   no model is offered then. The list held is kept on disk (`model-list.json`) and verified again whenever it is
//!   read, so `status` (another process) can say why too.
//! - **The file.** `ModelClient::ensure`: a file already in `models/` is checked again (length and SHA-256) before its
//!   path is given; otherwise the panel is asked for a short-lived address (`GET
//!   /api/ops/workers/models/<sha256>/download`, signed the same way, answered `{"url": "<https address>"}`), the
//!   file is fetched from it WITHOUT the signed headers, streamed into a temporary file in `models/`, hashed while it
//!   streams, cut off past the list's `bytes`, and put in place under its SHA-256 only when its length and digest are
//!   the list's. A file that does not match is deleted and never loaded.
//!
//! Nothing secret is printed or written: the short-lived address grants the file, so it appears in no message, no
//! error and no file (a `reqwest::Error`, whose text carries the URL, is never formatted).

use std::collections::BTreeMap;
use std::fmt;
use std::fs::OpenOptions;
use std::io::{self, Read, Write};
use std::os::unix::fs::{DirBuilderExt, MetadataExt, PermissionsExt};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant, SystemTime};

use base64::Engine;
use base64::engine::general_purpose::URL_SAFE_NO_PAD;
use ed25519_dalek::{Signature, SigningKey, VerifyingKey};
use serde::de::{self, Deserialize, Deserializer, MapAccess, SeqAccess, Visitor};
use sha2::{Digest, Sha256};

use crate::config::{FileError, is_lowercase_uuid};
use crate::fsutil::{self, create_temporary, fsync_directory, open_regular, remove_own_file, temporary_prefix};
use crate::keystore::KEY_ID;
use crate::statedir::{LIST_FILE, LIST_REFUSAL_FILE, LIST_SEQ_FILE, MODELS_DIR};

/// What a list signature is over, before the canonical list: keeps it from being taken for a signature of any other
/// message of the protocol.
pub const LIST_PREFIX: &str = "spacegoat-model-list/v1\n";
/// Where the list is asked for, on the panel's origin.
pub const LIST_PATH: &str = "/api/ops/workers/models";

/// The key official builds verify the model list with: the public half of the offline release key.
///
/// PLACEHOLDER: no official release key exists yet (the owner makes it offline). Until then this is the public half of
/// the published test key `vector-key-1` (`spec/README.md`, private bytes 0, 1, 2, ... 31), whose private half anyone
/// has. Replace it with the release key's public half. `OFFICIAL_LIST_KEY_IS_PLACEHOLDER` is derived from these bytes,
/// so a build with the `official-release` feature refuses to compile while they are still the test key's.
pub const OFFICIAL_LIST_KEY: [u8; 32] = [
    0x03, 0xa1, 0x07, 0xbf, 0xf3, 0xce, 0x10, 0xbe, 0x1d, 0x70, 0xdd, 0x18, 0xe7, 0x4b, 0xc0, 0x99, 0x67, 0xe4, 0xd6,
    0x30, 0x9b, 0xa5, 0x0d, 0x5f, 0x1d, 0xdc, 0x86, 0x64, 0x12, 0x55, 0x31, 0xb8,
];

/// The public half of the published test key `vector-key-1` (private bytes 0, 1, 2, ... 31): what
/// `OFFICIAL_LIST_KEY` must never be in an official release. Pinned to the private bytes by a test.
pub const VECTOR_KEY_1_PUBLIC: [u8; 32] = [
    0x03, 0xa1, 0x07, 0xbf, 0xf3, 0xce, 0x10, 0xbe, 0x1d, 0x70, 0xdd, 0x18, 0xe7, 0x4b, 0xc0, 0x99, 0x67, 0xe4, 0xd6,
    0x30, 0x9b, 0xa5, 0x0d, 0x5f, 0x1d, 0xdc, 0x86, 0x64, 0x12, 0x55, 0x31, 0xb8,
];

/// Whether `OFFICIAL_LIST_KEY` is still the published test key: derived from the bytes, never set by hand, so the
/// flag and the key cannot disagree.
pub const OFFICIAL_LIST_KEY_IS_PLACEHOLDER: bool = same_bytes(&OFFICIAL_LIST_KEY, &VECTOR_KEY_1_PUBLIC);

/// Byte equality usable in a constant. Indexing is safe: both are `[u8; 32]` and `i < 32`.
#[allow(clippy::indexing_slicing)]
const fn same_bytes(a: &[u8; 32], b: &[u8; 32]) -> bool {
    let mut i = 0;
    while i < 32 {
        if a[i] != b[i] {
            return false;
        }
        i += 1;
    }
    true
}

const _: () = assert!(
    !(cfg!(feature = "official-release") && OFFICIAL_LIST_KEY_IS_PLACEHOLDER),
    "an official release must embed the release key's public half in OFFICIAL_LIST_KEY, not the published test key"
);

/// The memory budget when `config.json` sets none (`memoryBudgetBytes`): 8 GiB. A model whose `minMemoryBytes` is
/// over it is never selected. The owner may set a smaller one in `config.json`.
pub const DEFAULT_MEMORY_BUDGET: u64 = 8 * 1024 * 1024 * 1024;
/// The disk quota of `models/` when `config.json` sets none (`diskQuotaBytes`): 32 GiB.
pub const DEFAULT_DISK_QUOTA: u64 = 32 * 1024 * 1024 * 1024;
/// The largest list answer read.
pub const MAX_LIST_ANSWER: usize = 64 * 1024;
/// The largest download-address answer read.
pub const MAX_ADDRESS_ANSWER: usize = 4096;
/// The largest integer canonical JSON carries.
const MAX_SAFE_INTEGER: u64 = (1 << 53) - 1;
/// The read buffer of a download and of a digest check.
const CHUNK: usize = 1024 * 1024;

// ---------------------------------------------------------------------------------------------------------------
// Whose list

/// Whose key a list is verified with, as `status` and `ready` report it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Provenance {
    /// The release key this build embeds.
    Official,
    /// A key given in `config.json` (`trustedListKey`): a build made by someone else.
    SelfBuilt,
    /// The published test key embedded in place of the release key (tests only).
    TestKey,
}

impl Provenance {
    pub fn as_str(self) -> &'static str {
        match self {
            Self::Official => "official",
            Self::SelfBuilt => "self_built",
            Self::TestKey => "test_key",
        }
    }
}

/// The key lists are verified with, and whose it is.
#[derive(Debug, Clone)]
pub struct TrustRoot {
    key: VerifyingKey,
    provenance: Provenance,
}

/// Why no key can verify a list.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum NoTrustRoot {
    /// The build embeds only the published test key, and no `trustedListKey` is configured.
    PlaceholderOnly,
    /// The embedded key is not a usable Ed25519 public key.
    BadEmbedded,
}

impl fmt::Display for NoTrustRoot {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self {
            Self::PlaceholderOnly => {
                "this build embeds no official model list key (only a published test key), so it takes no model \
                 list; a self-built worker sets trustedListKey in config.json"
            }
            Self::BadEmbedded => "the model list key this build embeds is not a usable key",
        })
    }
}

impl TrustRoot {
    /// The configured key (`self_built`) or the embedded one. The embedded key, while it is the published test key, is
    /// taken only when `allow_test_key` (tests).
    pub fn resolve(settings: &Settings, allow_test_key: bool) -> Result<Self, NoTrustRoot> {
        if let Some(key) = settings.trusted_list_key {
            return Ok(Self {
                key,
                provenance: Provenance::SelfBuilt,
            });
        }
        if OFFICIAL_LIST_KEY_IS_PLACEHOLDER && !allow_test_key {
            return Err(NoTrustRoot::PlaceholderOnly);
        }
        let key = VerifyingKey::from_bytes(&OFFICIAL_LIST_KEY).map_err(|_| NoTrustRoot::BadEmbedded)?;
        Ok(Self {
            key,
            provenance: if OFFICIAL_LIST_KEY_IS_PLACEHOLDER {
                Provenance::TestKey
            } else {
                Provenance::Official
            },
        })
    }

    pub fn provenance(&self) -> Provenance {
        self.provenance
    }

    fn verifies(&self, message: &[u8], signature: &Signature) -> bool {
        self.key.verify_strict(message, signature).is_ok()
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Settings

/// What `config.json` may say about models, besides the addresses (`config::MODEL_SETTINGS`), all optional:
///
/// | Key | Value | Default |
/// |---|---|---|
/// | `trustedListKey` | `ed25519:` and the 32-byte public key in base64url without padding | the embedded key |
/// | `memoryBudgetBytes` | a positive integer | `DEFAULT_MEMORY_BUDGET` (8 GiB) |
/// | `diskQuotaBytes` | a positive integer | `DEFAULT_DISK_QUOTA` (32 GiB) |
/// | `freeMemoryFloorBytes` | a positive integer: no job is taken while the system has less memory free | `budget::DEFAULT_FREE_MEMORY_FLOOR` (1 GiB) |
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Settings {
    pub trusted_list_key: Option<VerifyingKey>,
    pub memory_budget: u64,
    pub disk_quota: u64,
    pub free_memory_floor: u64,
}

impl Default for Settings {
    fn default() -> Self {
        Self {
            trusted_list_key: None,
            memory_budget: DEFAULT_MEMORY_BUDGET,
            disk_quota: DEFAULT_DISK_QUOTA,
            free_memory_floor: crate::budget::DEFAULT_FREE_MEMORY_FLOOR,
        }
    }
}

impl Settings {
    /// Read the settings from `config.json`; the defaults when there is none. A value of another form is an error,
    /// never replaced by its default.
    pub fn read(config_path: &Path) -> Result<Self, FileError> {
        let error = |why: &'static str| {
            FileError(
                crate::statedir::CONFIG_FILE,
                io::Error::new(io::ErrorKind::InvalidData, why),
            )
        };
        let object = match crate::config::read_config_object(config_path) {
            Ok(Some(object)) => object,
            Ok(None) => return Ok(Self::default()),
            Err(io_error) => return Err(FileError(crate::statedir::CONFIG_FILE, io_error)),
        };
        let mut settings = Self::default();
        if let Some(value) = object.get("trustedListKey") {
            let key = value
                .as_str()
                .and_then(parse_public_key)
                .ok_or_else(|| error("trustedListKey is not an ed25519: key"))?;
            settings.trusted_list_key = Some(key);
        }
        let positive = |name: &str| -> Result<Option<u64>, FileError> {
            match object.get(name) {
                None => Ok(None),
                Some(value) => match value.as_u64() {
                    Some(n) if n > 0 && n <= MAX_SAFE_INTEGER => Ok(Some(n)),
                    _ => Err(error(
                        "memoryBudgetBytes, diskQuotaBytes and freeMemoryFloorBytes are positive integers",
                    )),
                },
            }
        };
        if let Some(n) = positive("memoryBudgetBytes")? {
            settings.memory_budget = n;
        }
        if let Some(n) = positive("diskQuotaBytes")? {
            settings.disk_quota = n;
        }
        if let Some(n) = positive("freeMemoryFloorBytes")? {
            settings.free_memory_floor = n;
        }
        Ok(settings)
    }
}

/// `ed25519:` and 32 bytes in base64url without padding, a usable (not weak) key.
fn parse_public_key(text: &str) -> Option<VerifyingKey> {
    let encoded = text.strip_prefix("ed25519:")?;
    let bytes: [u8; 32] = URL_SAFE_NO_PAD.decode(encoded).ok()?.try_into().ok()?;
    let key = VerifyingKey::from_bytes(&bytes).ok()?;
    (!key.is_weak()).then_some(key)
}

// ---------------------------------------------------------------------------------------------------------------
// The list

/// One model of a list.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Model {
    pub name: String,
    /// The SHA-256 of the file, 64 lowercase hex digits: also its file name in `models/`.
    pub sha256: String,
    pub bytes: u64,
    pub license: String,
    pub min_memory_bytes: u64,
    pub n_ctx: u64,
}

/// A list of the contract's form (`ModelList::new` and `read_answer` check it).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ModelList {
    seq: u64,
    expires: String,
    /// `expires` in milliseconds since 1970.
    expires_ms: u64,
    models: Vec<Model>,
}

impl ModelList {
    /// A list of the contract's form, or which part is not.
    pub fn new(seq: u64, expires: &str, models: Vec<Model>) -> Result<Self, &'static str> {
        if seq == 0 || seq > MAX_SAFE_INTEGER {
            return Err("seq is not a positive integer within 2^53 - 1");
        }
        let expires_ms = parse_expires(expires).ok_or("expires is not YYYY-MM-DDTHH:MM:SS.fffZ")?;
        for model in &models {
            check_model(model)?;
        }
        Ok(Self {
            seq,
            expires: expires.to_owned(),
            expires_ms,
            models,
        })
    }

    pub fn seq(&self) -> u64 {
        self.seq
    }

    pub fn expires(&self) -> &str {
        &self.expires
    }

    pub fn models(&self) -> &[Model] {
        &self.models
    }

    /// Whether `now` is not before `expires`: a list is good only while its `expires` is later than the clock.
    pub fn is_expired(&self, now: SystemTime) -> bool {
        unix_ms(now) >= self.expires_ms
    }

    /// The first model, in the list's order, whose `minMemoryBytes` fits `memory_budget` and whose `bytes` fit
    /// `disk_quota`.
    pub fn select(&self, memory_budget: u64, disk_quota: u64) -> Option<&Model> {
        self.models
            .iter()
            .find(|model| model.min_memory_bytes <= memory_budget && model.bytes <= disk_quota)
    }

    /// The canonical JSON of the list (spec/protocol.md section 2): keys sorted, no whitespace.
    pub fn canonical_json(&self) -> String {
        let mut out = String::new();
        out.push_str("{\"expires\":");
        push_text(&mut out, &self.expires);
        out.push_str(",\"models\":[");
        for (i, model) in self.models.iter().enumerate() {
            if i > 0 {
                out.push(',');
            }
            out.push_str(&format!("{{\"bytes\":{},\"license\":", model.bytes));
            push_text(&mut out, &model.license);
            out.push_str(&format!(
                ",\"minMemoryBytes\":{},\"nCtx\":{},\"name\":",
                model.min_memory_bytes, model.n_ctx
            ));
            push_text(&mut out, &model.name);
            out.push_str(",\"sha256\":");
            push_text(&mut out, &model.sha256);
            out.push('}');
        }
        out.push_str(&format!("],\"seq\":{},\"v\":1}}", self.seq));
        out
    }

    /// The bytes a list signature is over.
    pub fn message(&self) -> Vec<u8> {
        format!("{LIST_PREFIX}{}", self.canonical_json()).into_bytes()
    }
}

/// The longest model name: a catalog alias of the hub service.
pub const MAX_MODEL_NAME: usize = 128;

/// Whether `name` is of a catalog alias's form (`spec/worker.md` section 7): 1 to 128 characters of `A-Z`, `a-z`,
/// `0-9`, `.`, `_`, `:`, `/` and `-`, the first a letter or a digit, and not 64 hexadecimal digits alone in either
/// case (the relay names a model to the hub service by this name, never by a file's digest).
pub fn is_model_name(name: &str) -> bool {
    let bytes = name.as_bytes();
    let Some(first) = bytes.first() else {
        return false;
    };
    let bare_digest = bytes.len() == 64 && bytes.iter().all(u8::is_ascii_hexdigit);
    bytes.len() <= MAX_MODEL_NAME
        && first.is_ascii_alphanumeric()
        && bytes
            .iter()
            .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'.' | b'_' | b':' | b'/' | b'-'))
        && !bare_digest
}

fn check_model(model: &Model) -> Result<(), &'static str> {
    if !is_model_name(&model.name) {
        return Err("a model's name is not a catalog alias of its form");
    }
    if model.license.is_empty() {
        return Err("a model has an empty licence");
    }
    if !is_sha256(&model.sha256) {
        return Err("a model's sha256 is not 64 lowercase hex digits");
    }
    for n in [model.bytes, model.min_memory_bytes, model.n_ctx] {
        if n == 0 || n > MAX_SAFE_INTEGER {
            return Err("a model's bytes, minMemoryBytes or nCtx is not a positive integer within 2^53 - 1");
        }
    }
    Ok(())
}

/// 64 lowercase hex digits.
pub fn is_sha256(text: &str) -> bool {
    text.len() == 64 && text.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

/// A string as canonical JSON writes it: `"` and `\` escaped, control characters escaped (the short way where JSON
/// has one, otherwise `\u00xx` in lowercase hex), nothing else.
fn push_text(out: &mut String, text: &str) {
    out.push('"');
    for c in text.chars() {
        match c {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\u{8}' => out.push_str("\\b"),
            '\t' => out.push_str("\\t"),
            '\n' => out.push_str("\\n"),
            '\u{c}' => out.push_str("\\f"),
            '\r' => out.push_str("\\r"),
            c if u32::from(c) < 0x20 => out.push_str(&format!("\\u{:04x}", u32::from(c))),
            c => out.push(c),
        }
    }
    out.push('"');
}

/// Milliseconds since 1970 (0 for a clock before it).
fn unix_ms(now: SystemTime) -> u64 {
    now.duration_since(SystemTime::UNIX_EPOCH)
        .map_or(0, |d| u64::try_from(d.as_millis()).unwrap_or(u64::MAX))
}

/// `YYYY-MM-DDTHH:MM:SS.fffZ` exactly, a real date and time from 1970 on, in milliseconds since 1970.
fn parse_expires(text: &str) -> Option<u64> {
    let b = text.as_bytes();
    if b.len() != 24 {
        return None;
    }
    let fixed = [
        (4, b'-'),
        (7, b'-'),
        (10, b'T'),
        (13, b':'),
        (16, b':'),
        (19, b'.'),
        (23, b'Z'),
    ];
    for (at, want) in fixed {
        if b.get(at) != Some(&want) {
            return None;
        }
    }
    let number = |from: usize, to: usize| -> Option<i64> {
        let digits = b.get(from..to)?;
        if !digits.iter().all(u8::is_ascii_digit) {
            return None;
        }
        std::str::from_utf8(digits).ok()?.parse().ok()
    };
    let (year, month, day) = (number(0, 4)?, number(5, 7)?, number(8, 10)?);
    let (hour, minute, second, millis) = (number(11, 13)?, number(14, 16)?, number(17, 19)?, number(20, 23)?);
    let leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    let month_days = match month {
        1 | 3 | 5 | 7 | 8 | 10 | 12 => 31,
        4 | 6 | 9 | 11 => 30,
        2 if leap => 29,
        2 => 28,
        _ => return None,
    };
    if year < 1970 || day < 1 || day > month_days || hour > 23 || minute > 59 || second > 59 {
        return None;
    }
    let days = days_from_civil(year, month, day);
    let seconds = days * 86_400 + hour * 3600 + minute * 60 + second;
    u64::try_from(seconds * 1000 + millis).ok()
}

/// Days from 1970-01-01 to a date of the proleptic Gregorian calendar (H. Hinnant's `days_from_civil`).
fn days_from_civil(year: i64, month: i64, day: i64) -> i64 {
    let y = if month <= 2 { year - 1 } else { year };
    let era = y.div_euclid(400);
    let yoe = y - era * 400;
    let mp = (month + 9) % 12;
    let doy = (153 * mp + 2) / 5 + day - 1;
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    era * 146_097 + doe - 719_468
}

/// Why a list was not taken.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Refusal {
    /// The answer is longer than `MAX_LIST_ANSWER`.
    TooLarge,
    /// Not JSON of canonical values: not JSON, a floating-point number, a negative or too large integer, a key given
    /// twice or an empty or non-printable key.
    Unreadable,
    /// JSON, but not of the contract's form.
    Form(&'static str),
    /// The signature does not verify with the key this worker trusts.
    Signature,
    /// `expires` is not later than the clock.
    Expired { seq: u64, expires: String },
    /// `seq` is lower than the highest taken before.
    Older { seq: u64, floor: u64 },
}

impl fmt::Display for Refusal {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::TooLarge => write!(
                f,
                "the model list offered was not taken: its answer is over {MAX_LIST_ANSWER} bytes"
            ),
            Self::Unreadable => f.write_str(
                "the model list offered was not taken: it is not JSON of canonical values (a floating-point number, \
                 an integer out of range or a key given twice)",
            ),
            Self::Form(why) => write!(f, "the model list offered was not taken: {why}"),
            Self::Signature => f.write_str(
                "the model list offered was not taken: its signature does not verify with the key this worker trusts",
            ),
            Self::Expired { seq, expires } => {
                write!(
                    f,
                    "the model list offered was not taken: list {seq} expired at {expires}"
                )
            }
            Self::Older { seq, floor } => write!(
                f,
                "the model list offered was not taken: list {seq} is older than list {floor}, taken before"
            ),
        }
    }
}

/// Read a list answer (`{"list": {...}, "sig": "..."}`, spacing and key order free) and verify its signature. Not
/// judged here: the clock and the `seq` already taken (`Catalog::offer`).
pub fn read_answer(answer: &[u8], root: &TrustRoot) -> Result<ModelList, Refusal> {
    if answer.len() > MAX_LIST_ANSWER {
        return Err(Refusal::TooLarge);
    }
    let Json::Object(envelope) = serde_json::from_slice::<Json>(answer).map_err(|_| Refusal::Unreadable)? else {
        return Err(Refusal::Form("the answer is not an object"));
    };
    exactly(&envelope, &["list", "sig"]).map_err(Refusal::Form)?;
    let list = match envelope.get("list") {
        Some(Json::Object(list)) => list,
        _ => return Err(Refusal::Form("list is not an object")),
    };
    let signature = match envelope.get("sig") {
        Some(Json::Text(sig)) => URL_SAFE_NO_PAD
            .decode(sig)
            .ok()
            .and_then(|bytes| <[u8; 64]>::try_from(bytes).ok())
            .map(|bytes| Signature::from_bytes(&bytes))
            .ok_or(Refusal::Form("sig is not 64 bytes in base64url without padding"))?,
        _ => return Err(Refusal::Form("sig is not text")),
    };
    let list = typed_list(list).map_err(Refusal::Form)?;
    if !root.verifies(&list.message(), &signature) {
        return Err(Refusal::Signature);
    }
    Ok(list)
}

fn typed_list(list: &BTreeMap<String, Json>) -> Result<ModelList, &'static str> {
    exactly(list, &["v", "seq", "expires", "models"])?;
    if integer(list, "v")? != 1 {
        return Err("v is not 1");
    }
    let seq = integer(list, "seq")?;
    let expires = text(list, "expires")?;
    let Some(Json::Array(entries)) = list.get("models") else {
        return Err("models is not an array");
    };
    let mut models = Vec::with_capacity(entries.len());
    for entry in entries {
        let Json::Object(entry) = entry else {
            return Err("a model is not an object");
        };
        exactly(entry, &["name", "sha256", "bytes", "license", "minMemoryBytes", "nCtx"])?;
        models.push(Model {
            name: text(entry, "name")?.to_owned(),
            sha256: text(entry, "sha256")?.to_owned(),
            bytes: integer(entry, "bytes")?,
            license: text(entry, "license")?.to_owned(),
            min_memory_bytes: integer(entry, "minMemoryBytes")?,
            n_ctx: integer(entry, "nCtx")?,
        });
    }
    ModelList::new(seq, expires, models)
}

/// The object has these keys and no other.
fn exactly(object: &BTreeMap<String, Json>, keys: &[&str]) -> Result<(), &'static str> {
    if object.len() == keys.len() && keys.iter().all(|key| object.contains_key(*key)) {
        Ok(())
    } else {
        Err("a field is missing, or one the contract does not name is there")
    }
}

fn integer(object: &BTreeMap<String, Json>, name: &str) -> Result<u64, &'static str> {
    match object.get(name) {
        Some(Json::Integer(n)) => Ok(*n),
        _ => Err("a field that is an integer is not one"),
    }
}

fn text<'a>(object: &'a BTreeMap<String, Json>, name: &str) -> Result<&'a str, &'static str> {
    match object.get(name) {
        Some(Json::Text(text)) => Ok(text),
        _ => Err("a field that is text is not text"),
    }
}

/// A JSON value of the kinds canonical JSON allows, read strictly: no floating-point number, integers within
/// 0..=2^53 - 1 (the list holds no negative one), no key given twice, keys non-empty printable ASCII.
#[derive(Debug)]
enum Json {
    Null,
    Bool,
    Integer(u64),
    Text(String),
    Array(Vec<Json>),
    Object(BTreeMap<String, Json>),
}

impl<'de> Deserialize<'de> for Json {
    fn deserialize<D: Deserializer<'de>>(deserializer: D) -> Result<Self, D::Error> {
        deserializer.deserialize_any(JsonVisitor)
    }
}

struct JsonVisitor;

impl<'de> Visitor<'de> for JsonVisitor {
    type Value = Json;

    fn expecting(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str("a value of canonical JSON")
    }

    fn visit_unit<E: de::Error>(self) -> Result<Json, E> {
        Ok(Json::Null)
    }

    fn visit_bool<E: de::Error>(self, _: bool) -> Result<Json, E> {
        Ok(Json::Bool)
    }

    fn visit_u64<E: de::Error>(self, value: u64) -> Result<Json, E> {
        if value <= MAX_SAFE_INTEGER {
            Ok(Json::Integer(value))
        } else {
            Err(E::custom("an integer beyond 2^53 - 1"))
        }
    }

    fn visit_i64<E: de::Error>(self, value: i64) -> Result<Json, E> {
        match u64::try_from(value) {
            Ok(value) => self.visit_u64(value),
            Err(_) => Err(E::custom("a negative integer")),
        }
    }

    fn visit_f64<E: de::Error>(self, _: f64) -> Result<Json, E> {
        Err(E::custom("a floating-point number"))
    }

    fn visit_str<E: de::Error>(self, value: &str) -> Result<Json, E> {
        Ok(Json::Text(value.to_owned()))
    }

    fn visit_string<E: de::Error>(self, value: String) -> Result<Json, E> {
        Ok(Json::Text(value))
    }

    fn visit_seq<A: SeqAccess<'de>>(self, mut seq: A) -> Result<Json, A::Error> {
        let mut items = Vec::new();
        while let Some(item) = seq.next_element::<Json>()? {
            items.push(item);
        }
        Ok(Json::Array(items))
    }

    fn visit_map<A: MapAccess<'de>>(self, mut map: A) -> Result<Json, A::Error> {
        let mut object = BTreeMap::new();
        while let Some(key) = map.next_key::<String>()? {
            if key.is_empty() || !key.bytes().all(|b| (0x20..0x7f).contains(&b)) {
                return Err(de::Error::custom("a key that is not printable ASCII"));
            }
            let value = map.next_value::<Json>()?;
            if object.insert(key, value).is_some() {
                return Err(de::Error::custom("a key given twice"));
            }
        }
        Ok(Json::Object(object))
    }
}

// ---------------------------------------------------------------------------------------------------------------
// What the worker holds

/// The list the worker holds and the highest `seq` it has taken, both kept in the state directory. Opened, and
/// offered lists, only with the state directory's lock held.
#[derive(Debug)]
pub struct Catalog {
    state_dir: PathBuf,
    root: TrustRoot,
    floor: Option<u64>,
    held: Option<ModelList>,
    /// Why the list kept on disk is not held, when one is there.
    kept_unusable: Option<&'static str>,
}

/// Why an offered list, which was good, is not taken: it could not be recorded.
#[derive(Debug)]
pub enum OfferError {
    Refused(Refusal),
    NotRecorded(FileError),
}

impl fmt::Display for OfferError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Refused(refusal) => refusal.fmt(f),
            Self::NotRecorded(error) => write!(
                f,
                "the model list offered was not taken: it could not be recorded: {error}"
            ),
        }
    }
}

impl Catalog {
    /// Read what the state directory keeps: the highest `seq` taken (an unreadable one is an error, never read as
    /// none) and the list held, verified again with `root`. A kept list that does not verify, or is below the floor,
    /// is not held (`readiness` says so).
    pub fn open(state_dir: &Path, root: TrustRoot) -> Result<Self, FileError> {
        let floor = read_floor(&state_dir.join(LIST_SEQ_FILE))?;
        let mut catalog = Self {
            state_dir: state_dir.to_path_buf(),
            root,
            floor,
            held: None,
            kept_unusable: None,
        };
        let kept = match read_limited(&state_dir.join(LIST_FILE), MAX_LIST_ANSWER) {
            Ok(kept) => kept,
            Err(error) => return Err(FileError(LIST_FILE, error)),
        };
        if let Some(kept) = kept {
            match read_answer(&kept, &catalog.root) {
                Ok(list) if floor.is_none_or(|floor| list.seq >= floor) => {
                    catalog.floor = Some(floor.unwrap_or(list.seq).max(list.seq));
                    catalog.held = Some(list);
                }
                Ok(_) => catalog.kept_unusable = Some("the model list kept is older than one taken before"),
                Err(_) => {
                    catalog.kept_unusable =
                        Some("the model list kept does not verify with the key this worker trusts now");
                }
            }
        }
        Ok(catalog)
    }

    /// Take `answer` when it is a list of the contract's form, signed with the trusted key, not expired at `now` and
    /// not older than one taken before; the floor and the list are recorded before it is held. A list not taken
    /// changes nothing but the refusal `status` shows.
    pub fn offer(&mut self, answer: &[u8], now: SystemTime) -> Result<&ModelList, OfferError> {
        let list = match self.judge(answer, now) {
            Ok(list) => list,
            Err(refusal) => {
                // Only for `status`; the refusal is returned whether or not it could be written.
                let _ = fsutil::write_own_file(
                    &self.state_dir.join(LIST_REFUSAL_FILE),
                    format!("{refusal}\n").as_bytes(),
                );
                return Err(OfferError::Refused(refusal));
            }
        };
        // The list first, then its floor: a list that cannot be written leaves the pair kept as it was, and a floor
        // that cannot be written is read back from the list (`open` takes the higher of the two). `judge` refused
        // anything below the floor, so `list.seq` is the floor from here on; it is written again whenever a list is
        // taken, so a floor that failed to be written once is put right by the next list taken.
        fsutil::write_own_file(&self.state_dir.join(LIST_FILE), answer)
            .map_err(|error| OfferError::NotRecorded(FileError(LIST_FILE, error)))?;
        self.floor = Some(list.seq);
        fsutil::write_own_file(
            &self.state_dir.join(LIST_SEQ_FILE),
            format!("{}\n", list.seq).as_bytes(),
        )
        .map_err(|error| OfferError::NotRecorded(FileError(LIST_SEQ_FILE, error)))?;
        match remove_own_file(&self.state_dir.join(LIST_REFUSAL_FILE)) {
            Ok(_) => {}
            Err(error) => return Err(OfferError::NotRecorded(FileError(LIST_REFUSAL_FILE, error))),
        }
        self.kept_unusable = None;
        Ok(self.held.insert(list))
    }

    fn judge(&self, answer: &[u8], now: SystemTime) -> Result<ModelList, Refusal> {
        let list = read_answer(answer, &self.root)?;
        if list.is_expired(now) {
            return Err(Refusal::Expired {
                seq: list.seq,
                expires: list.expires,
            });
        }
        if let Some(floor) = self.floor
            && list.seq < floor
        {
            return Err(Refusal::Older { seq: list.seq, floor });
        }
        Ok(list)
    }

    /// The highest `seq` taken, here or before a restart.
    pub fn floor(&self) -> Option<u64> {
        self.floor
    }

    pub fn held(&self) -> Option<&ModelList> {
        self.held.as_ref()
    }

    pub fn provenance(&self) -> Provenance {
        self.root.provenance
    }

    /// Which model may run now, or why none: asked before every `ready` and every job, with the clock of that moment.
    pub fn readiness(&self, now: SystemTime, settings: &Settings) -> Readiness<'_> {
        let Some(list) = &self.held else {
            return Readiness::NoList(self.kept_unusable);
        };
        if list.is_expired(now) {
            return Readiness::Expired {
                seq: list.seq,
                expires: &list.expires,
            };
        }
        match list.select(settings.memory_budget, settings.disk_quota) {
            Some(model) => Readiness::Selected(model),
            None => Readiness::NoneFits {
                memory_budget: settings.memory_budget,
                disk_quota: settings.disk_quota,
            },
        }
    }
}

/// Why the last list offered was not taken, as the worker recorded it (for `status`).
pub fn last_refusal(state_dir: &Path) -> Result<Option<String>, FileError> {
    match read_limited(&state_dir.join(LIST_REFUSAL_FILE), 1024) {
        Ok(Some(text)) => Ok(Some(String::from_utf8_lossy(&text).trim_end().to_owned())),
        Ok(None) => Ok(None),
        Err(error) => Err(FileError(LIST_REFUSAL_FILE, error)),
    }
}

/// Which model may run, or why none may.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Readiness<'a> {
    Selected(&'a Model),
    /// No list is held; the reason the kept one is not, if one is kept.
    NoList(Option<&'static str>),
    Expired {
        seq: u64,
        expires: &'a str,
    },
    NoneFits {
        memory_budget: u64,
        disk_quota: u64,
    },
}

impl Readiness<'_> {
    pub fn model(&self) -> Option<&Model> {
        match self {
            Self::Selected(model) => Some(model),
            _ => None,
        }
    }
}

impl fmt::Display for Readiness<'_> {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Selected(model) => write!(f, "model {} ({}) is selected", model.sha256, model.name),
            Self::NoList(None) => {
                f.write_str("no model list has been taken yet; the worker takes no work until the panel gives one")
            }
            Self::NoList(Some(why)) => write!(f, "{why}; the worker takes no work until the panel gives a list"),
            Self::Expired { seq, expires } => write!(
                f,
                "model list {seq} expired at {expires}; the worker takes no new work until the panel gives a newer list"
            ),
            Self::NoneFits {
                memory_budget,
                disk_quota,
            } => write!(
                f,
                "no model in the list fits this worker's memory budget ({memory_budget} bytes) and disk quota \
                 ({disk_quota} bytes); the worker takes no work"
            ),
        }
    }
}

/// The highest `seq` taken: one positive decimal integer and a line feed, or nothing.
fn read_floor(path: &Path) -> Result<Option<u64>, FileError> {
    let error = |why: &'static str| FileError(LIST_SEQ_FILE, io::Error::new(io::ErrorKind::InvalidData, why));
    let Some(text) = read_limited(path, 32).map_err(|e| FileError(LIST_SEQ_FILE, e))? else {
        return Ok(None);
    };
    let digits = text.strip_suffix(b"\n").unwrap_or(&text);
    if digits.is_empty() || digits.len() > 16 || !digits.iter().all(u8::is_ascii_digit) || digits.first() == Some(&b'0')
    {
        return Err(error("not a model list seq"));
    }
    std::str::from_utf8(digits)
        .ok()
        .and_then(|digits| digits.parse::<u64>().ok())
        .filter(|seq| *seq <= MAX_SAFE_INTEGER)
        .map(Some)
        .ok_or_else(|| error("not a model list seq"))
}

/// A regular file of at most `limit` bytes (a longer one is an error), or `None` when there is none.
fn read_limited(path: &Path, limit: usize) -> io::Result<Option<Vec<u8>>> {
    let file = match open_regular(path, OpenOptions::new().read(true)) {
        Ok(file) => file,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(error) => return Err(error),
    };
    let mut text = Vec::new();
    file.take(limit as u64 + 1).read_to_end(&mut text)?;
    if text.len() > limit {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "longer than this worker reads",
        ));
    }
    Ok(Some(text))
}

// ---------------------------------------------------------------------------------------------------------------
// models/

/// The `models/` directory: a real directory (never a symbolic link), the worker's user's, open to nobody else. A
/// model's file is named by its SHA-256 alone (never by its `name`), and a download is written under a temporary
/// name of that (`.<sha256>.<32 hex>`) until it is checked.
#[derive(Debug)]
pub struct ModelsDir {
    path: PathBuf,
    owner: u32,
}

impl ModelsDir {
    /// Create `models/` (0700) when it is missing, check it, and remove the temporaries a download that died left.
    /// Call with the state directory's lock held, and only for a state directory `statedir::check` accepted.
    pub fn prepare(state_dir: &Path) -> io::Result<Self> {
        let path = state_dir.join(MODELS_DIR);
        match std::fs::symlink_metadata(&path) {
            Ok(_) => {}
            Err(error) if error.kind() == io::ErrorKind::NotFound => {
                std::fs::DirBuilder::new().mode(0o700).create(&path)?;
                std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o700))?;
                fsync_directory(state_dir)?;
            }
            Err(error) => return Err(error),
        }
        let owner = std::fs::metadata(state_dir)?.uid();
        let dir = Self { path, owner };
        dir.check()?;
        dir.remove_leftover_temporaries()?;
        Ok(dir)
    }

    /// That `models/` is still a real directory of the state directory's owner, open to nobody else.
    pub fn check(&self) -> io::Result<()> {
        check_models_dir(&self.path, self.owner)
    }

    pub fn path(&self) -> &Path {
        &self.path
    }

    /// Where the file of the model with this SHA-256 lives. Anything but 64 lowercase hex digits is refused
    /// (`InvalidInput`): a name such as `../x` would reach outside `models/`.
    pub fn file_of(&self, sha256: &str) -> io::Result<PathBuf> {
        if !is_sha256(sha256) {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "a model's sha256 is not 64 lowercase hex digits",
            ));
        }
        Ok(self.path.join(sha256))
    }

    /// The file of `model`, checked again: its length and its SHA-256 are the list's. A file that does not match is
    /// deleted, and `None` is returned, as when there is none. Reads the whole file, asking `stop` before each read:
    /// once it says yes, the check ends with `Interrupted` and the file is left as it is.
    pub fn verify_installed(&self, model: &Model, stop: &mut dyn FnMut() -> bool) -> io::Result<Option<PathBuf>> {
        let path = self.file_of(&model.sha256)?;
        self.check()?;
        let file = match open_regular(&path, OpenOptions::new().read(true)) {
            Ok(file) => file,
            Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(None),
            Err(error) => return Err(error),
        };
        let matches = file.metadata()?.len() == model.bytes && digest_of(file, stop)? == model.sha256;
        if matches {
            return Ok(Some(path));
        }
        remove_own_file(&path)?;
        fsync_directory(&self.path)?;
        Ok(None)
    }

    /// Delete the model files no model of `list` names: a model not in a list the worker holds is never loaded.
    /// Names that are not a model file's are left alone.
    pub fn prune(&self, list: &ModelList) -> io::Result<()> {
        self.check()?;
        let mut removed = false;
        for entry in std::fs::read_dir(&self.path)? {
            let entry = entry?;
            let name = entry.file_name();
            let Some(name) = name.to_str() else { continue };
            if !is_sha256(name) || list.models.iter().any(|model| model.sha256 == name) {
                continue;
            }
            if entry.file_type()?.is_file() {
                remove_own_file(&entry.path())?;
                removed = true;
            }
        }
        if removed {
            fsync_directory(&self.path)?;
        }
        Ok(())
    }

    /// The bytes the regular files in `models/` hold, except the file of `sha256`.
    fn used_bytes_except(&self, sha256: &str) -> io::Result<u64> {
        let mut used: u64 = 0;
        for entry in std::fs::read_dir(&self.path)? {
            let entry = entry?;
            if entry.file_name().to_str() == Some(sha256) {
                continue;
            }
            let meta = entry.metadata()?;
            if meta.file_type().is_file() {
                used = used.saturating_add(meta.len());
            }
        }
        Ok(used)
    }

    /// Remove what a download that died left: files whose names are a temporary of a model file's
    /// (`.<64 hex>.<32 hex>`). Call with the state directory's lock held.
    fn remove_leftover_temporaries(&self) -> io::Result<()> {
        let mut removed = false;
        for entry in std::fs::read_dir(&self.path)? {
            let entry = entry?;
            let name = entry.file_name();
            let Some(name) = name.to_str() else { continue };
            let leftover = name
                .strip_prefix('.')
                .and_then(|rest| rest.split_once('.'))
                .is_some_and(|(sha, _)| is_sha256(sha) && fsutil::is_temporary_of(sha, name));
            if leftover && !entry.file_type()?.is_dir() {
                match std::fs::remove_file(entry.path()) {
                    Ok(()) => removed = true,
                    Err(error) if error.kind() == io::ErrorKind::NotFound => {}
                    Err(error) => return Err(error),
                }
            }
        }
        if removed {
            fsync_directory(&self.path)?;
        }
        Ok(())
    }
}

fn check_models_dir(path: &Path, owner: u32) -> io::Result<()> {
    let refused = |why: &str| {
        Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            format!("{MODELS_DIR} {why}; look at it and remove it by hand"),
        ))
    };
    let meta = std::fs::symlink_metadata(path)?;
    if meta.file_type().is_symlink() {
        return refused("is a symbolic link");
    }
    if !meta.is_dir() {
        return refused("is not a directory");
    }
    if meta.uid() != owner {
        return refused("belongs to another user");
    }
    if meta.permissions().mode() & 0o077 != 0 {
        return refused("is open to other users");
    }
    Ok(())
}

/// Whether the file of `model` is in `models/` with the list's length, without reading it (for `status`, which must
/// not read gigabytes). `models/` must be a real directory.
pub fn looks_installed(state_dir: &Path, model: &Model) -> io::Result<bool> {
    let dir = state_dir.join(MODELS_DIR);
    match std::fs::symlink_metadata(&dir) {
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(false),
        Err(error) => return Err(error),
        Ok(_) => check_models_dir(&dir, std::fs::metadata(state_dir)?.uid())?,
    }
    match std::fs::symlink_metadata(dir.join(&model.sha256)) {
        Ok(meta) => Ok(meta.file_type().is_file() && meta.len() == model.bytes),
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(false),
        Err(error) => Err(error),
    }
}

/// Whether a read of the file host's body failed because the host stayed silent past `Limits::stall`: reqwest's
/// blocking reader gives that as an `Other` error wrapping its own timeout error.
fn is_timeout(error: &io::Error) -> bool {
    error.kind() == io::ErrorKind::TimedOut
        || error
            .get_ref()
            .and_then(|inner| inner.downcast_ref::<reqwest::Error>())
            .is_some_and(reqwest::Error::is_timeout)
}

/// The SHA-256 of `file`, read to its end; `Interrupted` as soon as `stop` says yes (asked before each read), so a
/// stop is not held up by a whole model file.
fn digest_of(mut file: std::fs::File, stop: &mut dyn FnMut() -> bool) -> io::Result<String> {
    let mut hasher = Sha256::new();
    let mut buffer = vec![0u8; CHUNK];
    loop {
        if stop() {
            return Err(io::Error::new(
                io::ErrorKind::Interrupted,
                "stopped while the model file was being checked",
            ));
        }
        let n = match file.read(&mut buffer) {
            Ok(n) => n,
            // A signal that came during the read, not a stop: read again.
            Err(error) if error.kind() == io::ErrorKind::Interrupted => continue,
            Err(error) => return Err(error),
        };
        if n == 0 {
            break;
        }
        hasher.update(buffer.get(..n).unwrap_or_default());
    }
    Ok(fsutil::hex(&hasher.finalize()))
}

// ---------------------------------------------------------------------------------------------------------------
// The panel and the file host

/// The waits of the model requests. `contract()` holds this worker's own values (the contract sets none).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Limits {
    /// The longest a request to the panel may take, from connecting to the last byte of its answer: 30 seconds.
    pub panel_request: Duration,
    /// The longest the file host may stay silent, for its headers or for any read of the file: 60 seconds.
    pub stall: Duration,
    /// A download must go at least this fast on the whole, after `grace`: 256 KiB/s.
    pub min_rate: u64,
    /// What a download may take on top of `bytes / min_rate`: 5 minutes.
    pub grace: Duration,
}

impl Limits {
    pub const fn contract() -> Self {
        Self {
            panel_request: Duration::from_secs(30),
            stall: Duration::from_secs(60),
            min_rate: 256 * 1024,
            grace: Duration::from_secs(300),
        }
    }
}

impl Default for Limits {
    fn default() -> Self {
        Self::contract()
    }
}

/// Why the panel gave no list or address.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum FetchError {
    /// `401`: the panel does not take this worker's identity (revoked, or a clock far off).
    Refused,
    /// `404` to a download address: no such model for this worker.
    NotOffered,
    /// `404` to the model list: the panel offers this worker no list (none is served yet, or workers are switched
    /// off).
    NoList,
    /// Another status.
    Answered(u16),
    /// No answer, or one that could not be read.
    Unavailable(&'static str),
    /// The whole answer did not come within `Limits::panel_request`.
    TooSlow,
    /// The stop flag was set.
    Stopped,
}

impl fmt::Display for FetchError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Refused => f.write_str("the panel refused this worker's identity"),
            Self::NotOffered => f.write_str("the panel does not offer that model to this worker"),
            Self::NoList => f.write_str("the panel offers no model list to this worker (404)"),
            Self::Answered(status) => write!(f, "the panel answered {status}"),
            Self::Unavailable(why) => write!(f, "could not reach the panel ({why})"),
            Self::TooSlow => f.write_str("the panel's answer did not come in time"),
            Self::Stopped => f.write_str("stopped before the panel answered"),
        }
    }
}

/// Why a model file is not ready to load.
#[derive(Debug)]
pub enum DownloadError {
    /// The model is not in the list given.
    NotListed,
    Fetch(FetchError),
    /// The panel's answer is not `{"url": "<https address>"}`; the address is never shown.
    BadAddress,
    /// `models/` would hold more than the disk quota.
    DiskQuota {
        needed: u64,
        quota: u64,
    },
    /// The file host answered with another status than 200.
    HostAnswered(u16),
    /// The file is longer or shorter than the list's `bytes`; it was deleted.
    Length,
    /// The file's SHA-256 is not the list's; it was deleted.
    Digest,
    /// The download went slower than `Limits` allow; what was written was deleted.
    TooSlow,
    /// The stop flag was set; what was written was deleted.
    Stopped,
    /// The transfer broke off; what was written was deleted.
    Transfer(&'static str),
    /// `models/`, or a file in it.
    File(io::Error),
}

impl fmt::Display for DownloadError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::NotListed => f.write_str("that model is not in the list this worker holds"),
            Self::Fetch(error) => error.fmt(f),
            Self::BadAddress => f.write_str("the panel gave no download address this worker takes"),
            Self::DiskQuota { needed, quota } => write!(
                f,
                "the model needs {needed} bytes in models/ with what is there, over the disk quota of {quota} bytes"
            ),
            Self::HostAnswered(status) => write!(f, "the file host answered {status}"),
            Self::Length => {
                f.write_str("the downloaded file's length is not the list's; it was deleted and is not loaded")
            }
            Self::Digest => {
                f.write_str("the downloaded file's SHA-256 is not the list's; it was deleted and is not loaded")
            }
            Self::TooSlow => f.write_str("the download was too slow; what was written was deleted"),
            Self::Stopped => f.write_str("the download was stopped; what was written was deleted"),
            Self::Transfer(why) => write!(f, "the download broke off ({why}); what was written was deleted"),
            Self::File(error) => write!(f, "{MODELS_DIR}: {error}"),
        }
    }
}

impl From<io::Error> for DownloadError {
    fn from(error: io::Error) -> Self {
        Self::File(error)
    }
}

/// The panel's model endpoints and the client that fetches the files.
pub struct ModelClient {
    panel: reqwest::blocking::Client,
    files: reqwest::blocking::Client,
    base_url: String,
    allow_loopback_http: bool,
    limits: Limits,
}

/// The path of the download address of the model with this SHA-256.
pub fn download_path(sha256: &str) -> String {
    format!("{LIST_PATH}/{sha256}/download")
}

impl ModelClient {
    /// `base_url` is an origin checked by `config::Config::new`. Plain `http`, to the panel and to the file host, only
    /// when `allow_loopback_http` (tests), and then only to 127.0.0.1 and [::1].
    pub fn new(base_url: &str, allow_loopback_http: bool, limits: Limits) -> Result<Self, String> {
        if !allow_loopback_http && !base_url.starts_with("https://") {
            return Err("the panel's address must be https".to_owned());
        }
        let build = |timeout: Duration| {
            crate::enroll::client_builder(allow_loopback_http)
                .timeout(timeout)
                .build()
                .map_err(|_| "the HTTP client could not be made".to_owned())
        };
        Ok(Self {
            panel: build(limits.panel_request)?,
            files: build(limits.stall)?,
            base_url: base_url.to_owned(),
            allow_loopback_http,
            limits,
        })
    }

    /// Ask the panel for the model list; the answer's bytes, for `Catalog::offer` (at most `MAX_LIST_ANSWER` and
    /// one byte more, which it refuses).
    pub fn fetch_list(&self, key: &SigningKey, worker_id: &str, stop: &AtomicBool) -> Result<Vec<u8>, FetchError> {
        self.signed_get(key, worker_id, LIST_PATH, MAX_LIST_ANSWER, stop)
            .map_err(|error| match error {
                FetchError::NotOffered => FetchError::NoList,
                other => other,
            })
    }

    /// The file of `model`, a model of `list`, ready to load: the one in `models/` when its length and digest are
    /// the list's, otherwise downloaded (see the module). Before a download, model files no model of `list` names are
    /// deleted, and the download must fit `disk_quota` with what remains.
    #[allow(clippy::too_many_arguments)]
    pub fn ensure(
        &self,
        key: &SigningKey,
        worker_id: &str,
        list: &ModelList,
        model: &Model,
        dir: &ModelsDir,
        disk_quota: u64,
        stop: &AtomicBool,
    ) -> Result<PathBuf, DownloadError> {
        if !list.models.contains(model) {
            return Err(DownloadError::NotListed);
        }
        match dir.verify_installed(model, &mut || stop.load(Ordering::Relaxed)) {
            Ok(Some(path)) => return Ok(path),
            Ok(None) => {}
            Err(error) if error.kind() == io::ErrorKind::Interrupted && stop.load(Ordering::Relaxed) => {
                return Err(DownloadError::Stopped);
            }
            Err(error) => return Err(error.into()),
        }
        dir.prune(list)?;
        let needed = dir.used_bytes_except(&model.sha256)?.saturating_add(model.bytes);
        if needed > disk_quota {
            return Err(DownloadError::DiskQuota {
                needed,
                quota: disk_quota,
            });
        }
        let answer = self
            .signed_get(key, worker_id, &download_path(&model.sha256), MAX_ADDRESS_ANSWER, stop)
            .map_err(DownloadError::Fetch)?;
        let url = self.address(&answer).ok_or(DownloadError::BadAddress)?;
        self.download(url, model, dir, stop)
    }

    /// The short-lived address in `{"url": "..."}`: `https` (plain `http` to 127.0.0.1 or [::1] only in tests), with
    /// a host and without credentials.
    fn address(&self, answer: &[u8]) -> Option<reqwest::Url> {
        if answer.len() > MAX_ADDRESS_ANSWER {
            return None;
        }
        let value: serde_json::Value = serde_json::from_slice(answer).ok()?;
        let url = reqwest::Url::parse(value.as_object()?.get("url")?.as_str()?).ok()?;
        let loopback = matches!(url.host_str(), Some("127.0.0.1" | "[::1]"));
        let scheme_ok = url.scheme() == "https" || (self.allow_loopback_http && url.scheme() == "http" && loopback);
        let plain =
            url.username().is_empty() && url.password().is_none() && url.host_str().is_some_and(|h| !h.is_empty());
        (scheme_ok && plain).then_some(url)
    }

    /// Fetch the file from the short-lived address, without the signed headers, and put it in place only when it is
    /// the list's.
    fn download(
        &self,
        url: reqwest::Url,
        model: &Model,
        dir: &ModelsDir,
        stop: &AtomicBool,
    ) -> Result<PathBuf, DownloadError> {
        dir.file_of(&model.sha256)?;
        dir.check()?;
        let response = self
            .files
            .get(url)
            .send()
            .map_err(|error| DownloadError::Transfer(crate::enroll::reason(&error)))?;
        let status = response.status().as_u16();
        if status != 200 {
            return Err(DownloadError::HostAnswered(status));
        }
        if response.content_length().is_some_and(|length| length != model.bytes) {
            return Err(DownloadError::Length);
        }
        let allowed = self
            .limits
            .grace
            .saturating_add(Duration::from_secs(model.bytes / self.limits.min_rate.max(1)));
        let deadline = Instant::now() + allowed;
        let (mut file, temporary) = create_temporary(&dir.path, &temporary_prefix(&model.sha256))?;
        let written = (|| -> Result<(), DownloadError> {
            let mut body = response.take(model.bytes.saturating_add(1));
            let mut hasher = Sha256::new();
            let mut received: u64 = 0;
            let mut buffer = vec![0u8; CHUNK];
            loop {
                if stop.load(Ordering::Relaxed) {
                    return Err(DownloadError::Stopped);
                }
                if Instant::now() > deadline {
                    return Err(DownloadError::TooSlow);
                }
                let n = match body.read(&mut buffer) {
                    Ok(n) => n,
                    Err(error) if error.kind() == io::ErrorKind::Interrupted => continue,
                    Err(error) if is_timeout(&error) => return Err(DownloadError::TooSlow),
                    Err(_) => return Err(DownloadError::Transfer("the file could not be read")),
                };
                if n == 0 {
                    break;
                }
                received = received.saturating_add(n as u64);
                if received > model.bytes {
                    return Err(DownloadError::Length);
                }
                let chunk = buffer.get(..n).unwrap_or_default();
                hasher.update(chunk);
                file.write_all(chunk)?;
            }
            if received != model.bytes {
                return Err(DownloadError::Length);
            }
            if fsutil::hex(&hasher.finalize()) != model.sha256 {
                return Err(DownloadError::Digest);
            }
            file.sync_all()?;
            Ok(())
        })();
        drop(file);
        let installed = written.and_then(|()| {
            let path = dir.file_of(&model.sha256)?;
            std::fs::rename(&temporary, &path)?;
            fsync_directory(&dir.path)?;
            Ok(path)
        });
        match installed {
            Ok(path) => Ok(path),
            Err(error) => {
                let _ = std::fs::remove_file(&temporary);
                let _ = fsync_directory(&dir.path);
                Err(error)
            }
        }
    }

    /// `GET path` on the panel, signed as `worker:<worker_id>` with no body; the answer's body, at most `limit` and
    /// one byte more, for a `200`. The whole request, from connecting to the last byte, takes at most
    /// `Limits::panel_request`: the client's own timeout bounds only each wait (the headers, then each read), so a
    /// panel sending a byte now and then would otherwise hold it for days. The request is also given that timeout as
    /// a whole, and the body is read in a loop that checks the deadline and the stop flag.
    fn signed_get(
        &self,
        key: &SigningKey,
        worker_id: &str,
        path: &str,
        limit: usize,
        stop: &AtomicBool,
    ) -> Result<Vec<u8>, FetchError> {
        if stop.load(Ordering::Relaxed) {
            return Err(FetchError::Stopped);
        }
        let deadline = Instant::now() + self.limits.panel_request;
        if !is_lowercase_uuid(worker_id) {
            return Err(FetchError::Unavailable("this worker has no id of its form"));
        }
        let principal = format!("worker:{worker_id}");
        let signed = crate::signing::timestamp_now()
            .and_then(|timestamp| crate::signing::sign_request(key, &principal, "GET", path, &timestamp, b""))
            .ok_or(FetchError::Unavailable(
                "this computer's clock gives no timestamp the panel takes",
            ))?;
        let response = self
            .panel
            .get(format!("{}{path}", self.base_url))
            .header("X-VT-Principal", &principal)
            .header("X-VT-Key-Id", KEY_ID)
            .header("X-VT-Timestamp", &signed.timestamp)
            .header("X-VT-Signature", &signed.signature)
            .timeout(self.limits.panel_request)
            .send()
            .map_err(|error| {
                if error.is_timeout() {
                    FetchError::TooSlow
                } else {
                    FetchError::Unavailable(crate::enroll::reason(&error))
                }
            })?;
        match response.status().as_u16() {
            200 => {}
            401 => return Err(FetchError::Refused),
            404 => return Err(FetchError::NotOffered),
            status => return Err(FetchError::Answered(status)),
        }
        let mut reader = response.take(limit as u64 + 1);
        let mut body = Vec::new();
        let mut buffer = [0u8; 4096];
        loop {
            if stop.load(Ordering::Relaxed) {
                return Err(FetchError::Stopped);
            }
            if Instant::now() > deadline {
                return Err(FetchError::TooSlow);
            }
            let n = match reader.read(&mut buffer) {
                Ok(n) => n,
                Err(error) if error.kind() == io::ErrorKind::Interrupted => continue,
                Err(error) if is_timeout(&error) => return Err(FetchError::TooSlow),
                Err(_) => return Err(FetchError::Unavailable("the answer could not be read")),
            };
            if n == 0 {
                break;
            }
            body.extend_from_slice(buffer.get(..n).unwrap_or_default());
        }
        Ok(body)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn vectors() -> serde_json::Value {
        serde_json::from_str(include_str!("../../spec/vectors/worker-signing.json")).unwrap_or_default()
    }

    fn test_root() -> TrustRoot {
        TrustRoot::resolve(&Settings::default(), true).unwrap_or_else(|_| unreachable!())
    }

    #[test]
    fn the_published_model_list_reads_and_its_signed_bytes_are_the_vector_s() {
        let vector = vectors();
        let entry = vector.get("modelList").cloned().unwrap_or_default();
        let envelope = entry
            .get("envelopeText")
            .and_then(serde_json::Value::as_str)
            .unwrap_or_default();
        let list = read_answer(envelope.as_bytes(), &test_root());
        let Ok(list) = list else {
            unreachable!("the vector list does not read: {list:?}")
        };
        assert_eq!(
            fsutil::hex(&list.message()),
            entry
                .get("messageHex")
                .and_then(serde_json::Value::as_str)
                .unwrap_or_default()
        );
        assert_eq!(list.seq(), 3);
        assert_eq!(list.expires(), "2027-01-06T00:00:00.000Z");
        assert_eq!(list.models().len(), 2);
        // The published key is the placeholder, reported as the test key.
        assert_eq!(
            vector.get("publicKey").and_then(serde_json::Value::as_str),
            Some(format!("ed25519:{}", URL_SAFE_NO_PAD.encode(OFFICIAL_LIST_KEY)).as_str())
        );
        assert_eq!(test_root().provenance(), Provenance::TestKey);
    }

    #[test]
    fn the_bare_canonical_list_without_the_prefix_does_not_verify() {
        let vector = vectors();
        let entry = vector.get("modelList").cloned().unwrap_or_default();
        let envelope = entry
            .get("envelopeText")
            .and_then(serde_json::Value::as_str)
            .unwrap_or_default();
        let Ok(list) = read_answer(envelope.as_bytes(), &test_root()) else {
            unreachable!()
        };
        let sig = entry
            .get("signature")
            .and_then(serde_json::Value::as_str)
            .unwrap_or_default();
        let bytes: [u8; 64] = URL_SAFE_NO_PAD
            .decode(sig)
            .ok()
            .and_then(|b| b.try_into().ok())
            .unwrap_or([0; 64]);
        let signature = Signature::from_bytes(&bytes);
        assert!(test_root().verifies(&list.message(), &signature));
        assert!(!test_root().verifies(list.canonical_json().as_bytes(), &signature));
    }

    #[test]
    fn the_placeholder_key_is_trusted_only_when_asked_and_a_configured_key_is_self_built() {
        assert_eq!(
            TrustRoot::resolve(&Settings::default(), false).map(|r| r.provenance()),
            Err(NoTrustRoot::PlaceholderOnly)
        );
        let configured = Settings {
            trusted_list_key: VerifyingKey::from_bytes(&OFFICIAL_LIST_KEY).ok(),
            ..Settings::default()
        };
        for allow in [false, true] {
            assert_eq!(
                TrustRoot::resolve(&configured, allow).map(|r| r.provenance()),
                Ok(Provenance::SelfBuilt)
            );
        }
    }

    #[test]
    fn the_embedded_key_is_still_the_published_test_key() {
        // When the release key replaces it, this test changes with it (OFFICIAL_LIST_KEY_IS_PLACEHOLDER follows the bytes).
        let test_key = SigningKey::from_bytes(&core::array::from_fn(|i| i as u8));
        assert_eq!(test_key.verifying_key().to_bytes(), VECTOR_KEY_1_PUBLIC);
        assert_eq!(OFFICIAL_LIST_KEY, VECTOR_KEY_1_PUBLIC);
        const { assert!(OFFICIAL_LIST_KEY_IS_PLACEHOLDER) };
    }

    #[cfg(feature = "official-release")]
    #[test]
    fn an_official_release_embeds_no_placeholder() {
        const { assert!(!OFFICIAL_LIST_KEY_IS_PLACEHOLDER) };
    }

    #[test]
    fn the_placeholder_flag_follows_the_key_bytes() {
        assert!(same_bytes(&VECTOR_KEY_1_PUBLIC, &VECTOR_KEY_1_PUBLIC));
        let mut other = VECTOR_KEY_1_PUBLIC;
        other[31] ^= 1;
        assert!(!same_bytes(&other, &VECTOR_KEY_1_PUBLIC));
        // Whatever key is embedded, none of the three published test keys may pass as official.
        for first in [0u8, 32, 64] {
            let published = SigningKey::from_bytes(&core::array::from_fn(|i| first + i as u8));
            if published.verifying_key().to_bytes() == OFFICIAL_LIST_KEY {
                assert_eq!(first, 0, "only vector-key-1 may stand in, and it is flagged");
                assert_eq!(published.verifying_key().to_bytes(), VECTOR_KEY_1_PUBLIC);
            }
        }
    }

    #[test]
    fn a_model_whose_sha256_is_not_of_its_form_never_names_a_file() {
        let dir = std::env::temp_dir().join(format!("spacegoat-worker-unit-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let models = dir.join("models");
        assert!(
            std::fs::DirBuilder::new()
                .recursive(true)
                .mode(0o700)
                .create(&models)
                .is_ok()
        );
        let outside = dir.join("x");
        assert!(std::fs::write(&outside, b"not a model").is_ok());
        let owner = std::fs::metadata(&dir).map(|m| m.uid()).unwrap_or_default();
        let models_dir = ModelsDir { path: models, owner };
        let escaping = Model {
            name: "m".to_owned(),
            sha256: "../x".to_owned(),
            bytes: 1,
            license: "mit".to_owned(),
            min_memory_bytes: 1,
            n_ctx: 1,
        };
        let refused = models_dir.verify_installed(&escaping, &mut || false);
        assert!(
            matches!(&refused, Err(e) if e.kind() == io::ErrorKind::InvalidInput),
            "{refused:?}"
        );
        assert!(outside.exists(), "a file outside models/ was touched");
        assert!(models_dir.file_of("../x").is_err());
        assert!(models_dir.file_of(&"A".repeat(64)).is_err());
        assert!(models_dir.file_of(&"a".repeat(64)).is_ok());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_stop_while_a_model_file_is_checked_ends_the_check_and_keeps_the_file() {
        let dir = std::env::temp_dir().join(format!("spacegoat-worker-unit-stop-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let models = dir.join("models");
        assert!(
            std::fs::DirBuilder::new()
                .recursive(true)
                .mode(0o700)
                .create(&models)
                .is_ok()
        );
        let owner = std::fs::metadata(&dir).map(|m| m.uid()).unwrap_or_default();
        let models_dir = ModelsDir { path: models, owner };
        let content = vec![5u8; 3 * CHUNK];
        let model = Model {
            name: "m".to_owned(),
            sha256: fsutil::hex(&Sha256::digest(&content)),
            bytes: content.len() as u64,
            license: "mit".to_owned(),
            min_memory_bytes: 1,
            n_ctx: 1,
        };
        let path = models_dir.file_of(&model.sha256).unwrap_or_default();
        assert!(std::fs::write(&path, &content).is_ok());
        // Asked between reads: the second read is never made, and the file is not taken for a mismatch.
        let mut asked = 0;
        let stopped = models_dir.verify_installed(&model, &mut || {
            asked += 1;
            asked > 1
        });
        assert!(
            matches!(&stopped, Err(e) if e.kind() == io::ErrorKind::Interrupted),
            "{stopped:?}"
        );
        assert!(path.exists(), "a check that was stopped deleted the file");
        assert_eq!(
            models_dir.verify_installed(&model, &mut || false).ok().flatten(),
            Some(path)
        );
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn expires_is_read_exactly_and_as_utc() {
        assert_eq!(parse_expires("1970-01-01T00:00:00.000Z"), Some(0));
        assert_eq!(parse_expires("2027-01-06T00:00:00.000Z"), Some(1_799_193_600_000));
        assert_eq!(parse_expires("2024-02-29T23:59:59.999Z"), Some(1_709_251_199_999));
        for refused in [
            "2023-02-29T00:00:00.000Z",
            "2027-13-01T00:00:00.000Z",
            "2027-01-06T24:00:00.000Z",
            "2027-01-06T00:00:60.000Z",
            "2027-01-06T00:00:00Z",
            "2027-01-06T00:00:00.000+00:00",
            "2027-01-06 00:00:00.000Z",
            "+027-01-06T00:00:00.000Z",
            "1969-12-31T23:59:59.999Z",
        ] {
            assert_eq!(parse_expires(refused), None, "{refused}");
        }
    }

    #[test]
    fn text_is_written_as_canonical_json_writes_it() {
        let mut out = String::new();
        push_text(&mut out, "ş\"\\/\u{8}\t\n\u{c}\r\u{1f}\u{7f}\u{2028}");
        assert_eq!(out, "\"ş\\\"\\\\/\\b\\t\\n\\f\\r\\u001f\u{7f}\u{2028}\"");
    }

    #[test]
    fn values_canonical_json_does_not_allow_are_unreadable() {
        let root = test_root();
        for answer in [
            r#"{"list":{"v":1.0},"sig":""}"#,
            r#"{"list":{"v":1,"v":1},"sig":""}"#,
            r#"{"list":{"v":9007199254740992},"sig":""}"#,
            r#"{"list":{"v":-1},"sig":""}"#,
            r#"{"list":{"":1},"sig":""}"#,
            r#"{"list":{"v":1}"sig":""}"#,
        ] {
            assert_eq!(
                read_answer(answer.as_bytes(), &root),
                Err(Refusal::Unreadable),
                "{answer}"
            );
        }
    }

    /// A list envelope with `list` as given and a signature of the right length (form is judged before it).
    fn envelope(list: &str) -> String {
        format!(r#"{{"list":{list},"sig":"{}"}}"#, "A".repeat(86))
    }

    const MODEL: &str = r#"{"bytes":1,"license":"mit","minMemoryBytes":1,"nCtx":1,"name":"m","sha256":"3304a8cdb394305c71bf7822efb85b6806df4b1095d19fc96190f60de8ab1d22"}"#;

    #[test]
    fn a_list_not_of_the_contract_s_form_is_refused_for_its_form() {
        let root = test_root();
        let good = |v: &str, seq: &str, expires: &str, model: &str| {
            format!(r#"{{"expires":"{expires}","models":[{model}],"seq":{seq},"v":{v}}}"#)
        };
        let expires = "2027-01-06T00:00:00.000Z";
        let upper = MODEL.replace("3304a8cd", "3304A8CD");
        let extra_in_model = MODEL.replace(r#""bytes":1"#, r#""bytes":1,"url":"x""#);
        let missing_in_model = MODEL.replace(r#""nCtx":1,"#, "");
        let zero_bytes = MODEL.replace(r#""bytes":1"#, r#""bytes":0"#);
        let text_bytes = MODEL.replace(r#""bytes":1"#, r#""bytes":"1""#);
        let cases = [
            envelope(&good("2", "3", expires, MODEL)),
            envelope(&good("1", "0", expires, MODEL)),
            envelope(&good("1", "3", "2027-01-06T00:00:00Z", MODEL)),
            envelope(&good("1", "3", expires, &upper)),
            envelope(&good("1", "3", expires, &extra_in_model)),
            envelope(&good("1", "3", expires, &missing_in_model)),
            envelope(&good("1", "3", expires, &zero_bytes)),
            envelope(&good("1", "3", expires, &text_bytes)),
            envelope(&good("1", "3", expires, MODEL).replace(r#","v":1"#, "")),
            envelope(&good("1", "3", expires, MODEL).replace(r#""v":1"#, r#""v":1,"x":1"#)),
            envelope(r#"{"expires":"2027-01-06T00:00:00.000Z","models":{},"seq":3,"v":1}"#),
            format!(
                r#"{{"list":{},"sig":"{}","keyId":"k"}}"#,
                good("1", "3", expires, MODEL),
                "A".repeat(86)
            ),
            format!(r#"{{"list":{},"sig":"AAAA"}}"#, good("1", "3", expires, MODEL)),
            format!(r#"{{"list":{}}}"#, good("1", "3", expires, MODEL)),
            "[]".to_owned(),
        ];
        for answer in cases {
            assert!(
                matches!(read_answer(answer.as_bytes(), &root), Err(Refusal::Form(_))),
                "{answer}: {:?}",
                read_answer(answer.as_bytes(), &root)
            );
        }
        // The same list, of its form, is judged by its signature.
        assert_eq!(
            read_answer(envelope(&good("1", "3", expires, MODEL)).as_bytes(), &root),
            Err(Refusal::Signature)
        );
    }

    #[test]
    fn a_model_name_is_a_catalog_alias_and_never_a_bare_digest() {
        let root = test_root();
        let list = |name: &str| {
            let model = MODEL.replace(r#""name":"m""#, &format!(r#""name":{}"#, serde_json::json!(name)));
            envelope(&format!(
                r#"{{"expires":"2027-01-06T00:00:00.000Z","models":[{model}],"seq":3,"v":1}}"#
            ))
        };
        let digest = "3304a8cdb394305c71bf7822efb85b6806df4b1095d19fc96190f60de8ab1d22";
        let longest = format!("a{}", "b".repeat(127));
        let short_digest = digest.get(..63).unwrap_or_default().to_owned();
        let long_digest = format!("{digest}0");
        let not_hex = format!("x{}", digest.get(1..).unwrap_or_default());
        // Of its form: judged by the signature next.
        for name in [
            "m",
            "example-model-8b-q4",
            "org/model:v1.2_q4",
            "Q",
            "7",
            longest.as_str(),
            short_digest.as_str(),
            long_digest.as_str(),
            not_hex.as_str(),
        ] {
            assert_eq!(
                read_answer(list(name).as_bytes(), &root),
                Err(Refusal::Signature),
                "{name:?}"
            );
        }
        let too_long = format!("a{}", "b".repeat(128));
        let upper_digest = digest.to_ascii_uppercase();
        for name in [
            "",
            digest,
            upper_digest.as_str(),
            too_long.as_str(),
            "-model",
            ".model",
            "/model",
            "model name",
            "model\n",
            "mod\u{e8}le",
            "model@1",
        ] {
            assert!(
                matches!(read_answer(list(name).as_bytes(), &root), Err(Refusal::Form(_))),
                "{name:?}: {:?}",
                read_answer(list(name).as_bytes(), &root)
            );
        }
    }

    #[test]
    fn a_release_client_takes_only_https_addresses() {
        let Ok(client) = ModelClient::new("https://panel.example", false, Limits::contract()) else {
            unreachable!("the client is made")
        };
        let answer = |url: &str| serde_json::json!({ "url": url }).to_string();
        assert!(
            client
                .address(answer("https://files.example/blob?X-Amz-Signature=1").as_bytes())
                .is_some()
        );
        for refused in [
            "http://127.0.0.1:9000/blob",
            "http://[::1]:9000/blob",
            "http://files.example/blob",
            "https://user@files.example/blob",
        ] {
            assert!(client.address(answer(refused).as_bytes()).is_none(), "{refused}");
        }
        assert!(client.address(br#"{"address":"https://files.example/blob"}"#).is_none());
        assert!(ModelClient::new("http://127.0.0.1:9000", false, Limits::contract()).is_err());
    }
}
