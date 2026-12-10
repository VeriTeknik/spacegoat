// SPDX-License-Identifier: AGPL-3.0-or-later
//! The worker's private key (`spec/worker.md` section 2).
//!
//! The key is what makes a worker that worker: whoever holds it can take a company's jobs as it. It is made on this
//! computer from 32 bytes of the system's random generator, only after the owner's consent is recorded, never leaves
//! it and is never shown, sent or logged. It lives in `worker.key` in the state directory, readable by its owner only.
//!
//! The file is a PKCS#8 PEM (RFC 8410: an Ed25519 private key, no public key part, no encryption), the form the hub
//! agent writes too, read strictly: exactly that structure, nothing before or after it.

use std::fmt;
use std::fs::OpenOptions;
use std::io::{self, Read, Write};
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};

use base64::Engine;
use base64::engine::general_purpose::{STANDARD, URL_SAFE_NO_PAD};
use ed25519_dalek::SigningKey;
use sha2::{Digest, Sha256};
use zeroize::Zeroizing;

use crate::fsutil::{create_temporary, fsync_directory, open_regular, temporary_prefix};

/// The key id every worker signs with. A label: the public key identifies the worker.
pub const KEY_ID: &str = "worker-key-1";

const PEM_BEGIN: &str = "-----BEGIN PRIVATE KEY-----\n";
const PEM_END: &str = "-----END PRIVATE KEY-----\n";

/// The DER of a PKCS#8 v1 Ed25519 private key up to the 32 private bytes.
const PKCS8_ED25519_PREFIX: [u8; 16] = [
    0x30, 0x2e, 0x02, 0x01, 0x00, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x70, 0x04, 0x22, 0x04, 0x20,
];

/// The key file is 119 bytes; anything much longer is not one, and is not read whole.
const MAX_KEY_FILE: u64 = 4096;

#[derive(Debug)]
pub enum KeyStoreError {
    /// There is no key file.
    NoKey(PathBuf),
    /// `create` found something under the key's name.
    AlreadyExists(PathBuf),
    /// The key file can be read or written by users other than its owner.
    Permissions(PathBuf),
    /// The key's name is a symbolic link, a directory or anything but a regular file.
    NotAFile(PathBuf),
    /// The file is not an Ed25519 key in the expected form. The reason is not given: it could quote the file.
    NotAKey(PathBuf),
    Io(PathBuf, io::Error),
}

impl fmt::Display for KeyStoreError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::NoKey(path) => write!(f, "no key at {}; run enroll first", path.display()),
            Self::AlreadyExists(path) => write!(f, "a key already exists at {}", path.display()),
            Self::Permissions(path) => write!(
                f,
                "the permissions of {} let others read the key; it must be 0600",
                path.display()
            ),
            Self::NotAFile(path) => write!(f, "{} is a link or not a regular file", path.display()),
            Self::NotAKey(path) => write!(f, "{} does not hold a readable Ed25519 key", path.display()),
            Self::Io(path, error) => write!(f, "{}: {error}", path.display()),
        }
    }
}

impl std::error::Error for KeyStoreError {
    fn source(&self) -> Option<&(dyn std::error::Error + 'static)> {
        match self {
            Self::Io(_, error) => Some(error),
            _ => None,
        }
    }
}

/// The key file at `path`, in a state directory the caller has checked (`statedir::check`).
#[derive(Debug)]
pub struct FileKeyStore {
    path: PathBuf,
}

impl FileKeyStore {
    pub fn new(path: impl Into<PathBuf>) -> Self {
        Self { path: path.into() }
    }

    pub fn path(&self) -> &Path {
        &self.path
    }

    /// Generate a key. Never replaces one: a worker's key is its identity, and overwriting it orphans the worker.
    pub fn create(&self) -> Result<(), KeyStoreError> {
        let directory = match self.path.parent() {
            Some(parent) if !parent.as_os_str().is_empty() => parent,
            _ => Path::new("."),
        };
        let io_at = |path: &Path| {
            let path = path.to_path_buf();
            move |error| KeyStoreError::Io(path, error)
        };
        let mut seed = Zeroizing::new([0u8; 32]);
        getrandom::fill(seed.as_mut_slice())
            .map_err(|error| KeyStoreError::Io(self.path.clone(), io::Error::other(error)))?;
        let pem = pem_of(&seed);
        drop(seed);

        // Written whole to a temporary file first, then installed under its name by a hard link, which fails if the
        // name exists (a symbolic link there included, which is never followed): a key is never replaced, and there
        // is no moment at which a half-written key sits under the real name.
        let name = self.path.file_name().map(|n| n.to_string_lossy().into_owned());
        let prefix = temporary_prefix(&name.unwrap_or_default());
        let (mut file, temporary) = create_temporary(directory, &prefix).map_err(io_at(directory))?;
        let installed = (|| {
            file.write_all(pem.as_bytes()).map_err(io_at(&temporary))?;
            file.sync_all().map_err(io_at(&temporary))?;
            match std::fs::hard_link(&temporary, &self.path) {
                Ok(()) => Ok(()),
                Err(error) if error.kind() == io::ErrorKind::AlreadyExists => {
                    Err(KeyStoreError::AlreadyExists(self.path.clone()))
                }
                Err(error) => Err(KeyStoreError::Io(self.path.clone(), error)),
            }
        })();
        drop(file);
        drop(pem);
        let removed = std::fs::remove_file(&temporary);
        installed?;
        removed.map_err(io_at(&temporary))?;
        fsync_directory(directory).map_err(io_at(directory))
    }

    /// Whether a key file is there at all (a regular file or not); `load` says whether it is usable.
    pub fn exists(&self) -> bool {
        std::fs::symlink_metadata(&self.path).is_ok()
    }

    pub fn load(&self) -> Result<SigningKey, KeyStoreError> {
        let mut file = match open_regular(&self.path, OpenOptions::new().read(true)) {
            Ok(file) => file,
            Err(error) if error.kind() == io::ErrorKind::NotFound => {
                return Err(KeyStoreError::NoKey(self.path.clone()));
            }
            Err(error) if error.kind() == io::ErrorKind::InvalidInput => {
                return Err(KeyStoreError::NotAFile(self.path.clone()));
            }
            Err(error) => return Err(KeyStoreError::Io(self.path.clone(), error)),
        };
        let mode = file
            .metadata()
            .map_err(|error| KeyStoreError::Io(self.path.clone(), error))?
            .permissions()
            .mode();
        if mode & 0o077 != 0 {
            return Err(KeyStoreError::Permissions(self.path.clone()));
        }
        // Room for the largest file read, so that reading never reallocates and leaves a copy behind.
        let mut text = Zeroizing::new(Vec::with_capacity(MAX_KEY_FILE as usize + 1));
        (&mut file)
            .take(MAX_KEY_FILE + 1)
            .read_to_end(&mut text)
            .map_err(|error| KeyStoreError::Io(self.path.clone(), error))?;
        key_of_pem(&text).ok_or_else(|| KeyStoreError::NotAKey(self.path.clone()))
    }
}

/// `ed25519:` and the 32 public key bytes in base64url without padding (51 characters).
pub fn public_key_text(key: &SigningKey) -> String {
    format!("ed25519:{}", URL_SAFE_NO_PAD.encode(key.verifying_key().as_bytes()))
}

/// The first 16 hexadecimal digits of SHA-256 over the 32 public key bytes, upper case, in groups of four
/// (`spec/device.md` section 1): what the person pairing the worker compares with the panel.
pub fn fingerprint(key: &SigningKey) -> String {
    let digest = Sha256::digest(key.verifying_key().as_bytes());
    let hex = crate::fsutil::hex(digest.get(..8).unwrap_or_default()).to_ascii_uppercase();
    let mut out = String::with_capacity(19);
    for (i, c) in hex.chars().enumerate() {
        if i > 0 && i % 4 == 0 {
            out.push(' ');
        }
        out.push(c);
    }
    out
}

fn pem_of(seed: &[u8; 32]) -> Zeroizing<String> {
    let mut der = Zeroizing::new([0u8; 48]);
    for (slot, byte) in der.iter_mut().zip(PKCS8_ED25519_PREFIX.iter().chain(seed.iter())) {
        *slot = *byte;
    }
    let mut body = Zeroizing::new(String::with_capacity(64));
    STANDARD.encode_string(der.as_slice(), &mut body);
    let mut pem = Zeroizing::new(String::with_capacity(PEM_BEGIN.len() + body.len() + 1 + PEM_END.len()));
    pem.push_str(PEM_BEGIN);
    pem.push_str(&body);
    pem.push('\n');
    pem.push_str(PEM_END);
    pem
}

fn key_of_pem(text: &[u8]) -> Option<SigningKey> {
    let body = text
        .strip_prefix(PEM_BEGIN.as_bytes())?
        .strip_suffix(PEM_END.as_bytes())?
        .strip_suffix(b"\n")?;
    let der = Zeroizing::new(STANDARD.decode(body).ok()?);
    let seed = Zeroizing::new(<[u8; 32]>::try_from(der.strip_prefix(PKCS8_ED25519_PREFIX.as_slice())?).ok()?);
    Some(SigningKey::from_bytes(&seed))
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The published test key `vector-key-1` (`spec/README.md`): seed 0x00..0x1f.
    fn vector_key() -> SigningKey {
        let mut seed = [0u8; 32];
        for (i, byte) in seed.iter_mut().enumerate() {
            *byte = u8::try_from(i).unwrap_or(0);
        }
        SigningKey::from_bytes(&seed)
    }

    #[test]
    fn a_key_reads_back_from_its_pem() {
        let key = vector_key();
        let pem = pem_of(&key.to_bytes());
        let read = key_of_pem(pem.as_bytes()).map(|k| k.to_bytes());
        assert_eq!(read, Some(key.to_bytes()));
        assert!(key_of_pem(format!("x{}", pem.as_str()).as_bytes()).is_none());
    }

    #[test]
    fn the_public_key_text_and_fingerprint_are_those_the_spec_publishes_for_the_test_key() {
        let key = vector_key();
        // spec/worker.md section 3 (the enrollment request) and spec/device.md section 1 (the fingerprint).
        assert_eq!(
            public_key_text(&key),
            "ed25519:A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg"
        );
        assert_eq!(fingerprint(&key), "5647 5AA7 5463 474C");
    }
}
