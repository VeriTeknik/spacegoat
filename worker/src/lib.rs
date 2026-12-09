// SPDX-License-Identifier: AGPL-3.0-or-later
//! The SpaceGoat worker: a program on a company's own computer that runs a language model for that company
//! (`spec/worker.md`). This version holds the command line, the state directory, the owner's consent, the key and
//! pairing with the panel, the signed model list with the model files, and the model process with its memory budget;
//! the relay connection follows.

pub mod budget;
pub mod cli;
pub mod config;
pub mod consent;
pub mod enroll;
pub mod fsutil;
pub mod inference;
pub mod keystore;
pub mod models;
pub mod signing;
pub mod statedir;
