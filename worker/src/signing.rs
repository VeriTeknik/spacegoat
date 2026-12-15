// SPDX-License-Identifier: AGPL-3.0-or-later
//! The request signature (`spec/protocol.md` section 5), as a worker signs its requests (`spec/worker.md` sections 3,
//! 4.1 and 7):
//!
//! ```text
//! "vt-machine/v1\n" + principal + "\n" + METHOD + " " + path + "\n" + timestamp + "\n" + sha256hex(bodyBytes)
//! ```
//!
//! The signature binds a request to one worker, one endpoint, one moment and the exact body bytes sent.

use base64::Engine;
use base64::engine::general_purpose::URL_SAFE_NO_PAD;
use ed25519_dalek::{Signer, SigningKey};
use sha2::{Digest, Sha256};

const REQUEST_PREFIX: &str = "vt-machine/v1\n";

/// The four headers of a signed request, besides the key id (always `keystore::KEY_ID`).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Signed {
    pub timestamp: String,
    /// The 64 signature bytes in base64url without padding.
    pub signature: String,
}

/// Exactly ten ASCII digits: what the service accepts as a timestamp.
pub fn is_timestamp(text: &str) -> bool {
    text.len() == 10 && text.bytes().all(|b| b.is_ascii_digit())
}

/// The current time as a request timestamp, or `None` when this computer's clock is before 2001-09-09 (fewer than
/// ten digits) or after 2286 (more): a clock the service refuses anyway, so nothing is sent.
pub fn timestamp_now() -> Option<String> {
    let seconds = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .ok()?
        .as_secs();
    let text = seconds.to_string();
    is_timestamp(&text).then_some(text)
}

/// The bytes that are signed.
pub fn request_message(principal: &str, method: &str, path: &str, timestamp: &str, body: &[u8]) -> Vec<u8> {
    let digest = crate::fsutil::hex(&Sha256::digest(body));
    format!("{REQUEST_PREFIX}{principal}\n{method} {path}\n{timestamp}\n{digest}").into_bytes()
}

/// Sign a request; `None` when `timestamp` is not ten digits.
pub fn sign_request(
    key: &SigningKey,
    principal: &str,
    method: &str,
    path: &str,
    timestamp: &str,
    body: &[u8],
) -> Option<Signed> {
    if !is_timestamp(timestamp) {
        return None;
    }
    let message = request_message(principal, method, path, timestamp, body);
    Some(Signed {
        timestamp: timestamp.to_owned(),
        signature: URL_SAFE_NO_PAD.encode(key.sign(&message).to_bytes()),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_timestamp_is_exactly_ten_digits() {
        assert!(is_timestamp("1792749600"));
        assert!(!is_timestamp("999999999"));
        assert!(!is_timestamp("17927496000"));
        assert!(!is_timestamp("17927496a0"));
        assert!(!is_timestamp("+792749600"));
        assert!(timestamp_now().is_some_and(|now| is_timestamp(&now)));
    }

    #[test]
    fn a_timestamp_that_is_not_ten_digits_is_not_signed() {
        let key = SigningKey::from_bytes(&[7; 32]);
        assert_eq!(
            sign_request(&key, "worker-enroll", "POST", "/x", "999999999", b""),
            None
        );
    }
}
