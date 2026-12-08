// SPDX-License-Identifier: AGPL-3.0-or-later
//! The SpaceGoat worker: a program on a company's own computer that runs a language model for that company
//! (`spec/worker.md`). This version holds the command line, the state directory, the owner's consent and the key;
//! pairing, the model list, the model process and the relay connection follow.

pub mod cli;
pub mod config;
pub mod consent;
pub mod fsutil;
pub mod keystore;
pub mod statedir;
