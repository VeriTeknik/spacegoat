// SPDX-License-Identifier: AGPL-3.0-or-later
//! The worker's state directory: what is in it, whether it is one the worker may keep its key in, and the lock that
//! lets one worker at a time use it. The rules are the hub agent's ("What the agent keeps", `hub/README.md`), copied
//! here, not shared.
//!
//! A state directory is acceptable when it exists, is a directory, no other user can enter it (mode `0700` or
//! narrower), and it belongs to the user this process runs as. With `Access::Write` it must also be writable. Every
//! command makes this one check and says what is wrong in the same words; it never changes the permissions of a
//! directory that already exists (it may not be this program's to change). `enroll` creates a missing one, `0700`.
//!
//! The user this process runs as is learned from a file it creates for a moment IN the state directory (std cannot
//! ask for the effective uid): the owner of a new file is that user. When the directory cannot be written,
//! `Access::Read` (`status`) compares the directory's owner with the owner of the key file in it instead.
//!
//! A name of the worker's own (`OWN_FILES`) that holds a symbolic link or a directory is refused by every command that
//! meets it, by name: a person must look at it and remove it by hand.

use std::fmt;
use std::fs::{File, OpenOptions, TryLockError};
use std::io;
use std::os::unix::fs::{DirBuilderExt, MetadataExt, PermissionsExt};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use crate::fsutil::{create_temporary, fsync_directory, is_temporary_of, non_file_kind, open_regular, private_file};

/// The private key (PKCS#8 PEM, `keystore`).
pub const KEY_FILE: &str = "worker.key";
/// The `workerId` the hub service gave at pairing (one line); written by pairing, deleted by `leave`.
pub const ID_FILE: &str = "worker.id";
/// The owner's consent: `{"version", "acceptedAt"}` (`consent`).
pub const CONSENT_FILE: &str = "consent.json";
/// The panel and relay addresses `enroll` was given (`config`).
pub const CONFIG_FILE: &str = "config.json";
/// What `pause` and `drain` ask of the running worker (`config::Control`).
pub const CONTROL_FILE: &str = "control.json";
/// Held, with an exclusive lock, by the one process using the state directory.
pub const LOCK_FILE: &str = "worker.lock";
/// The downloaded models, each named by its SHA-256 (`models`); `leave` deletes it.
pub const MODELS_DIR: &str = "models";
/// The highest `seq` of a model list the worker has taken, one decimal line (`models`): a restart never lets an older
/// list in. `leave` deletes it.
pub const LIST_SEQ_FILE: &str = "model-list.seq";
/// The signed model list the worker holds, as the hub service sent it (`models`); verified again whenever read.
pub const LIST_FILE: &str = "model-list.json";
/// Why the last model list offered was not taken, in plain words, for `status` (`models`).
pub const LIST_REFUSAL_FILE: &str = "model-list.refusal";

/// The id of the model process the running worker started (`inference`), one decimal line: written when it starts,
/// removed when it is reaped and by `leave`. Found while no worker runs, it names a process a killed worker left.
pub const MODEL_PID_FILE: &str = "llama.pid";
/// The pairing code `enroll` shows, one line, kept until the panel confirms (`enroll`): an `enroll` run again shows
/// the same code while the panel still holds it. Deleted on pairing and by `leave`.
pub const PAIRING_CODE_FILE: &str = "pairing.code";

/// The regular files the worker keeps, in the order they are checked.
pub const OWN_FILES: [&str; 11] = [
    KEY_FILE,
    ID_FILE,
    CONSENT_FILE,
    CONFIG_FILE,
    CONTROL_FILE,
    LOCK_FILE,
    LIST_SEQ_FILE,
    LIST_FILE,
    LIST_REFUSAL_FILE,
    MODEL_PID_FILE,
    PAIRING_CODE_FILE,
];

/// The name whose temporary form the owner probe file has.
pub const PROBE_NAME: &str = "owner-check";

/// A lock that is held is tried again for this long before it counts as another worker's: a `status` that looks at it
/// for a moment must not make a starting worker give up.
const LOCK_GRACE: Duration = Duration::from_millis(500);
const LOCK_RETRY: Duration = Duration::from_millis(10);

/// What the caller will do in the directory.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Access {
    /// Write in it: it must be writable.
    Write,
    /// Only read (`status`): a directory this user cannot write is accepted when its owner owns the key in it.
    Read,
}

#[derive(Debug)]
pub enum StateDirError {
    Missing(PathBuf),
    NotADirectory(PathBuf),
    OpenToOthers(PathBuf),
    OfAnotherUser(PathBuf),
    NotWritable(PathBuf),
    /// A name of the worker's own holds a symbolic link, a directory or something else than it should.
    NotOurs(PathBuf, &'static str, &'static str),
    /// Another process holds the lock.
    AlreadyRunning(PathBuf),
    /// Looking at it failed for another reason.
    Io(PathBuf, io::Error),
}

impl StateDirError {
    pub fn path(&self) -> &Path {
        match self {
            Self::Missing(path)
            | Self::NotADirectory(path)
            | Self::OpenToOthers(path)
            | Self::OfAnotherUser(path)
            | Self::NotWritable(path)
            | Self::NotOurs(path, _, _)
            | Self::AlreadyRunning(path)
            | Self::Io(path, _) => path,
        }
    }
}

impl fmt::Display for StateDirError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "state directory {}: ", self.path().display())?;
        match self {
            Self::Missing(_) => f.write_str("missing; run enroll first"),
            Self::NotADirectory(_) => f.write_str("not a directory"),
            Self::OpenToOthers(_) => f.write_str("open to other users; use one only the worker's user can enter"),
            Self::OfAnotherUser(_) => f.write_str("belongs to another user"),
            Self::NotWritable(_) => f.write_str("cannot be written by this user"),
            Self::NotOurs(_, name, kind) => write!(f, "{name} is {kind}; look at it and remove it by hand"),
            Self::AlreadyRunning(_) => f.write_str("another worker is already running in it"),
            Self::Io(_, error) => write!(f, "cannot be checked: {error}"),
        }
    }
}

impl std::error::Error for StateDirError {
    fn source(&self) -> Option<&(dyn std::error::Error + 'static)> {
        match self {
            Self::Io(_, error) => Some(error),
            _ => None,
        }
    }
}

/// Whether an attempt to create a file in a directory failed because this user may not write there.
fn cannot_write(error: &io::Error) -> bool {
    matches!(
        error.kind(),
        io::ErrorKind::PermissionDenied | io::ErrorKind::ReadOnlyFilesystem
    )
}

/// Whether this user can write in a state directory `check` accepted.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Writable {
    Yes,
    /// Only with `Access::Read`.
    No,
}

/// Check `directory` (see the module), and that no name of the worker's own in it is a link or a directory.
/// `expected_owner` stands for the user this process runs as (tests). The directory is never changed.
pub fn check(directory: &Path, access: Access, expected_owner: Option<u32>) -> Result<Writable, StateDirError> {
    let at = || directory.to_path_buf();
    let found = match std::fs::metadata(directory) {
        Ok(found) => found,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Err(StateDirError::Missing(at())),
        Err(error) => return Err(StateDirError::Io(at(), error)),
    };
    if !found.is_dir() {
        return Err(StateDirError::NotADirectory(at()));
    }
    if found.permissions().mode() & 0o077 != 0 {
        return Err(StateDirError::OpenToOthers(at()));
    }
    let key = directory.join(KEY_FILE);
    let (me, writable) = match probe_owner(directory) {
        Ok(uid) => (expected_owner.unwrap_or(uid), Writable::Yes),
        Err(error) if cannot_write(&error) => match access {
            Access::Write => return Err(StateDirError::NotWritable(at())),
            Access::Read => match (expected_owner, std::fs::symlink_metadata(&key)) {
                (Some(uid), _) => (uid, Writable::No),
                (None, Ok(key)) => (key.uid(), Writable::No),
                // Nothing to compare with, and nothing private to protect: the directory holds no key.
                (None, Err(_)) => (found.uid(), Writable::No),
            },
        },
        Err(error) => return Err(StateDirError::Io(at(), error)),
    };
    if found.uid() != me {
        // Whoever owns the directory can swap what is in it.
        return Err(StateDirError::OfAnotherUser(at()));
    }
    for name in OWN_FILES {
        match non_file_kind(&directory.join(name)) {
            Ok(None) => {}
            Ok(Some(kind)) => return Err(StateDirError::NotOurs(at(), name, kind)),
            Err(error) => return Err(StateDirError::Io(at(), error)),
        }
    }
    Ok(writable)
}

/// The owner of a file created for a moment in `directory` and removed again.
fn probe_owner(directory: &Path) -> io::Result<u32> {
    let (file, path) = create_temporary(directory, &crate::fsutil::temporary_prefix(PROBE_NAME))?;
    let uid = file.metadata().map(|meta| meta.uid());
    drop(file);
    match std::fs::remove_file(&path) {
        Ok(()) => {}
        Err(error) if error.kind() == io::ErrorKind::NotFound => {}
        Err(error) => return Err(error),
    }
    uid
}

/// Create `directory` 0700 when it is missing, and each missing directory above it, each synced into its parent. An
/// existing directory is left as it is: `check` says what is wrong with it.
pub fn create_if_missing(directory: &Path) -> io::Result<()> {
    let mut missing = Vec::new();
    let mut cursor = Some(directory);
    while let Some(path) = cursor {
        if path.as_os_str().is_empty() || std::fs::symlink_metadata(path).is_ok() {
            break;
        }
        missing.push(path);
        cursor = path.parent();
    }
    for path in missing.iter().rev() {
        match std::fs::DirBuilder::new().mode(0o700).create(path) {
            Ok(()) => {}
            // Created meanwhile by someone else: not this call's to change; `check` still judges it.
            Err(error) if error.kind() == io::ErrorKind::AlreadyExists => continue,
            Err(error) => return Err(error),
        }
        if *path == directory {
            // The umask may have taken bits away from 0700; this directory is this call's, so set it exactly.
            std::fs::set_permissions(path, std::fs::Permissions::from_mode(0o700))?;
        }
        let parent = match path.parent() {
            Some(parent) if !parent.as_os_str().is_empty() => parent,
            _ => Path::new("."),
        };
        fsync_directory(parent)?;
    }
    Ok(())
}

/// Take the state directory's lock, held until the returned file is dropped (the kernel drops it when the process
/// ends, however it ends). A lock another process holds past `LOCK_GRACE` is `AlreadyRunning`.
pub fn lock(directory: &Path) -> Result<File, StateDirError> {
    let path = directory.join(LOCK_FILE);
    let io_error = |error| StateDirError::Io(directory.to_path_buf(), error);
    private_file(&path).map_err(io_error)?;
    let file = open_regular(&path, OpenOptions::new().write(true)).map_err(io_error)?;
    let started = Instant::now();
    loop {
        match file.try_lock() {
            Ok(()) => return Ok(file),
            Err(TryLockError::WouldBlock) if started.elapsed() < LOCK_GRACE => std::thread::sleep(LOCK_RETRY),
            Err(TryLockError::WouldBlock) => return Err(StateDirError::AlreadyRunning(directory.to_path_buf())),
            Err(TryLockError::Error(error)) => return Err(io_error(error)),
        }
    }
}

/// Whether another process holds the lock now. Creates nothing: without a lock file nobody holds it. The lock is
/// taken for a moment when it is free; a worker starting meanwhile waits for it (`LOCK_GRACE`).
pub fn is_locked(directory: &Path) -> Result<bool, StateDirError> {
    let path = directory.join(LOCK_FILE);
    let file = match open_regular(&path, OpenOptions::new().read(true)) {
        Ok(file) => file,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(false),
        Err(error) => return Err(StateDirError::Io(directory.to_path_buf(), error)),
    };
    match file.try_lock_shared() {
        Ok(()) => Ok(false),
        Err(TryLockError::WouldBlock) => Ok(true),
        Err(TryLockError::Error(error)) => Err(StateDirError::Io(directory.to_path_buf(), error)),
    }
}

/// Remove what a process that died mid-write left behind: files (and symbolic links, the link itself) whose names
/// are of this program's temporary form. A directory of such a name, and every other name, is left alone. Called with
/// the lock held, so only the temporaries of files written under the lock are swept: `control.json` (written by
/// `pause` and `drain` without the lock) and the owner probe (made by every command) may be a live write of another
/// process, and are left alone.
pub fn remove_leftover_temporaries(directory: &Path) -> io::Result<()> {
    let mut removed = false;
    for entry in std::fs::read_dir(directory)? {
        let entry = entry?;
        let name = entry.file_name();
        let Some(name) = name.to_str() else { continue };
        let ours = OWN_FILES
            .iter()
            .filter(|own| **own != CONTROL_FILE)
            .any(|own| is_temporary_of(own, name));
        if !ours || entry.file_type()?.is_dir() {
            continue;
        }
        match std::fs::remove_file(entry.path()) {
            Ok(()) => removed = true,
            Err(error) if error.kind() == io::ErrorKind::NotFound => {}
            Err(error) => return Err(error),
        }
    }
    if removed {
        fsync_directory(directory)?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_read_only_file_system_is_a_directory_this_user_cannot_write_like_a_permission() {
        assert!(cannot_write(&io::Error::from(io::ErrorKind::PermissionDenied)));
        assert!(cannot_write(&io::Error::from(io::ErrorKind::ReadOnlyFilesystem)));
        assert!(!cannot_write(&io::Error::from(io::ErrorKind::NotFound)));
    }
}
