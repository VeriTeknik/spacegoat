// SPDX-License-Identifier: AGPL-3.0-or-later
//! The consent of the computer's owner: before the worker makes its key, it shows what it will see,
//! keep and share, whom it works for and its limits, and makes no key until that text is accepted. The version of the
//! text accepted, and when, is kept in `consent.json` as `{"version": ..., "acceptedAt": ...}`.
//!
//! A new version of the text is a new consent: `run` refuses a state directory whose consent is of another version,
//! and `enroll` asks again. The text is in English only; a Turkish form is to come with a localised command line.

use std::fmt;
use std::fs::OpenOptions;
use std::io::{self, Read};
use std::path::Path;
use std::time::{SystemTime, UNIX_EPOCH};

use crate::fsutil::{open_regular, write_own_file};

/// The version of `TEXT`. Change it with every change of the text, however small.
pub const VERSION: &str = "2026-12-09.2";

/// What the owner agrees to. `{version}`, `{base_url}` and `{relay}` are filled in by `text`.
pub const TEXT: &str = "\
SpaceGoat worker: what you agree to (consent text {version})

This program runs a language model on this computer for the company that pairs it.

What it sees: the conversations with Morpheus that the company sends it to answer.
Each prompt and each answer passes through this computer as plain text.

What it keeps: prompts and answers stay in memory only; it writes them neither to disk nor
to a log. It logs at most a job's id, its duration, its token counts and its status.

What it shares: its public key and its status, and the answers it produces, sent to the
relay at {relay}. It never sends, shows or logs its private key.

Whom it works for: the company that pairs it in the panel at {base_url}. A member of that
company confirms the pairing there, after comparing this computer's fingerprint.

Where it connects: to three places only, and only outward. The panel at {base_url}, to be
paired and for its model list; the relay at {relay}, for jobs; and the file host whose
address the panel gives for a model file, to download that file. The file host is sent
nothing but the request for the file.

Its limits: no other computer can connect to it. The model runs in a child process that
listens only on this computer. It downloads only models from a signed list this build
trusts (VeriTeknik's, in an official build), checks each file against its SHA-256 digest,
loads none that needs more memory than its budget, and by default runs one job at a time.

Stopping: `pause` stops it taking new jobs, `drain` lets running jobs finish and then stops
it, and `leave` deletes its key, its id, its models, its model list and this consent from
this computer. `leave` keeps config.json (the addresses and settings its owner gave),
bin/llama-server (the model program its owner installed) and the lock file; deleting the
state directory removes those too.
The company can revoke it in the panel at any time.
";

/// `TEXT` with its version and the two addresses filled in.
pub fn text(base_url: &str, relay: &str) -> String {
    TEXT.replace("{version}", VERSION)
        .replace("{base_url}", base_url)
        .replace("{relay}", relay)
}

/// A recorded consent: the version of the text accepted and when.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Consent {
    pub version: String,
    pub accepted_at: String,
}

impl Consent {
    /// Whether this is consent to the text this program shows.
    pub fn is_current(&self) -> bool {
        self.version == VERSION
    }
}

#[derive(Debug)]
pub struct ConsentError(io::Error);

impl fmt::Display for ConsentError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}: {}", crate::statedir::CONSENT_FILE, self.0)
    }
}

impl std::error::Error for ConsentError {}

/// The largest `consent.json` read.
const MAX_FILE: u64 = 4096;

/// The consent recorded in `path`; `None` when there is none.
pub fn read(path: &Path) -> Result<Option<Consent>, ConsentError> {
    let file = match open_regular(path, OpenOptions::new().read(true)) {
        Ok(file) => file,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(error) => return Err(ConsentError(error)),
    };
    // One byte past the limit is read, so a longer record is refused rather than read as its first part.
    let mut text = Vec::new();
    file.take(MAX_FILE + 1).read_to_end(&mut text).map_err(ConsentError)?;
    let unreadable = || ConsentError(io::Error::new(io::ErrorKind::InvalidData, "not a consent record"));
    if text.len() as u64 > MAX_FILE {
        return Err(unreadable());
    }
    let value: serde_json::Value = serde_json::from_slice(&text).map_err(|_| unreadable())?;
    let object = value.as_object().ok_or_else(unreadable)?;
    let field = |name: &str| object.get(name).and_then(|v| v.as_str()).map(str::to_owned);
    match (field("version"), field("acceptedAt"), object.len()) {
        (Some(version), Some(accepted_at), 2) => Ok(Some(Consent { version, accepted_at })),
        _ => Err(unreadable()),
    }
}

/// Record consent to the current text, now, in `path` (privately, atomically). Returns what was recorded.
pub fn record(path: &Path) -> Result<Consent, ConsentError> {
    let accepted_at = utc_now_text();
    let body = serde_json::json!({ "version": VERSION, "acceptedAt": accepted_at });
    write_own_file(path, format!("{body}\n").as_bytes()).map_err(ConsentError)?;
    Ok(Consent {
        version: VERSION.to_owned(),
        accepted_at,
    })
}

/// Whether a person's answer to the question is a yes: `y` or `yes`, in any case, and nothing else.
pub fn is_yes(answer: &str) -> bool {
    let answer = answer.trim();
    answer.eq_ignore_ascii_case("y") || answer.eq_ignore_ascii_case("yes")
}

/// The time now, UTC, millisecond precision, a literal Z: `2026-12-09T10:00:00.000Z`.
pub fn utc_now_text() -> String {
    let millis = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|elapsed| i64::try_from(elapsed.as_millis()).unwrap_or(0))
        .unwrap_or(0);
    utc_text(millis)
}

/// `utc_now_text` for a moment given in milliseconds since the epoch.
pub fn utc_text(unix_millis: i64) -> String {
    const MS_PER_DAY: i64 = 86_400_000;
    let days = unix_millis.div_euclid(MS_PER_DAY);
    let of_day = unix_millis.rem_euclid(MS_PER_DAY);
    let (year, month, day) = civil_from_days(days);
    let (hour, minute) = (of_day / 3_600_000, of_day / 60_000 % 60);
    let (second, milli) = (of_day / 1_000 % 60, of_day % 1_000);
    format!("{year:04}-{month:02}-{day:02}T{hour:02}:{minute:02}:{second:02}.{milli:03}Z")
}

/// The proleptic Gregorian date of a day number (days since 1970-01-01), after Howard Hinnant's algorithm (the hub
/// agent's `clock.rs` has the same).
fn civil_from_days(days: i64) -> (i64, i64, i64) {
    let days = days + 719_468;
    let era = days.div_euclid(146_097);
    let day_of_era = days - era * 146_097;
    let year_of_era = (day_of_era - day_of_era / 1_460 + day_of_era / 36_524 - day_of_era / 146_096) / 365;
    let day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    let month_from_march = (5 * day_of_year + 2) / 153;
    let day = day_of_year - (153 * month_from_march + 2) / 5 + 1;
    let month = if month_from_march < 10 {
        month_from_march + 3
    } else {
        month_from_march - 9
    };
    (year_of_era + era * 400 + i64::from(month <= 2), month, day)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_record_over_the_limit_is_refused_not_read_as_its_first_part() {
        let dir = std::env::temp_dir().join(format!("spacegoat-worker-consent-limit-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        assert!(std::fs::create_dir_all(&dir).is_ok());
        let path = dir.join("consent.json");
        let good = format!(r#"{{"version":"{VERSION}","acceptedAt":"2026-12-09T00:00:00.000Z"}}"#);
        let mut text = good.clone();
        text.push_str(&" ".repeat(4096 - good.len()));
        text.push_str("not json");
        assert!(std::fs::write(&path, &text).is_ok());
        assert!(read(&path).is_err());
        assert!(std::fs::write(&path, &text[..4096]).is_ok());
        assert!(matches!(read(&path), Ok(Some(_))));
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn times_are_written_in_utc_with_milliseconds() {
        assert_eq!(utc_text(0), "1970-01-01T00:00:00.000Z");
        assert_eq!(utc_text(1_796_000_000_123), "2026-11-30T00:53:20.123Z");
        assert_eq!(utc_text(951_782_400_000), "2000-02-29T00:00:00.000Z");
    }

    #[test]
    fn only_y_or_yes_is_a_yes() {
        for yes in ["y", "Y", "yes", " YES\n"] {
            assert!(is_yes(yes), "{yes:?}");
        }
        for no in ["", "n", "no", "yes please", "ye", "y y"] {
            assert!(!is_yes(no), "{no:?}");
        }
    }

    #[test]
    fn the_text_names_every_place_it_connects_to_and_what_leave_keeps() {
        let text = text("https://panel.example", "wss://relay.example");
        assert!(text.contains("three places only"), "{text}");
        assert!(text.contains("file host"), "{text}");
        for kept in ["config.json", "bin/llama-server", "the lock file"] {
            assert!(text.contains(kept), "{kept}: {text}");
        }
        assert!(text.contains("its model list"), "{text}");
    }

    #[test]
    fn a_consent_to_an_earlier_text_is_not_current() {
        for earlier in ["w1-2026-12-09", ""] {
            let consent = Consent {
                version: earlier.to_owned(),
                accepted_at: "2026-12-09T10:00:00.000Z".to_owned(),
            };
            assert!(!consent.is_current(), "{earlier}");
        }
        assert_ne!(VERSION, "w1-2026-12-09");
    }

    #[test]
    fn the_text_names_its_version_and_both_addresses_and_has_no_em_dash() {
        let text = text("https://panel.example", "wss://relay.example");
        assert!(text.contains(VERSION));
        assert!(text.contains("https://panel.example") && text.contains("wss://relay.example"));
        assert!(!text.contains('{'));
        assert!(!text.contains('\u{2014}'));
    }
}
