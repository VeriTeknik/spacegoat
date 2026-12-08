// SPDX-License-Identifier: AGPL-3.0-or-later
//! The SpaceGoat worker: a program on a company's own computer that runs a language model for that company
//! (`spec/worker.md`). This version holds the command line, the state directory, the owner's consent, the key and
//! pairing with the panel, and the signed model list with the model files; the model process and the relay connection
//! follow.

pub mod cli;
pub mod config;
pub mod consent;
pub mod enroll;
pub mod fsutil;
pub mod keystore;
pub mod models;
pub mod signing;
pub mod statedir;
