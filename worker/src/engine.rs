// SPDX-License-Identifier: AGPL-3.0-or-later
//! What the worker can run now, and the thread that keeps it so: the model list, the model file and the model
//! process, as the relay connection (`relay`) and each job (`jobs`) ask for them.
//!
//! - **`Engine`** is shared. `offer` says what `ready` may report (or why nothing), `admit` whether a job may be
//!   taken. Both ask `models::Catalog::readiness` with the clock of that moment, so a list that has expired, or no
//!   longer selects the model loaded, makes the worker not ready at once, before the manager has unloaded anything.
//!   `admit` also reads the owner's marker (`control.json`), so `pause` and `drain` act on the next job without a
//!   restart, and asks the model process (`inference::Supervisor::admit`: ready, free memory at the floor or over).
//! - **`Manager`** runs on a thread of its own, since the model list's client, the download and the model process
//!   are blocking. It asks the panel for the model list when it starts and about once an hour after that (the
//!   contract names no cadence; an hour with at most a quarter added at random), sooner after a failure (10 s
//!   doubling to 5 min). When the model the list and the budget select is not the one loaded, it stops the model
//!   process, then fetches and checks the selected model's file (`models::ModelClient::ensure`, a full hash: once per
//!   load, never per job) and starts the model process for it. A load that fails is tried again after 10 s doubling to
//!   5 min. A model process whose supervisor gave up (its model file went missing or stopped matching its digest, its
//!   binary no longer matches the pin) is let go and loaded again on the same back-off, so the file is fetched again;
//!   one that went over its memory budget is not loaded again in this run. Nothing it logs comes from a request or an
//!   answer.

use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};
use std::time::{Duration, Instant, SystemTime};

use ed25519_dalek::SigningKey;

use crate::config::{self, Mode};
use crate::inference::{Endpoint, NotStartable, Status, Supervisor, with_jitter};
use crate::models::{Catalog, DownloadError, FetchError, Model, ModelClient, ModelsDir, OfferError, Settings};
use crate::relay::Log;
use crate::statedir::CONTROL_FILE;

/// The clock the model list is judged with: the system's, or a test's.
pub type Clock = Arc<dyn Fn() -> SystemTime + Send + Sync>;

/// The system's clock.
pub fn system_clock() -> Clock {
    Arc::new(SystemTime::now)
}

/// What `ready` reports.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ReadyInfo {
    /// The SHA-256 of the model file loaded.
    pub model: String,
    pub slots: u8,
    /// The context of each slot, in tokens.
    pub ctx: u64,
}

/// What the worker can take now.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Offer {
    Ready(ReadyInfo),
    /// Why not, in plain words.
    NotReady(String),
}

/// A job taken: where to send it, and the name `req.model` is given.
#[derive(Debug)]
pub struct Admitted {
    pub endpoint: Arc<Endpoint>,
    pub model_name: String,
}

struct Loaded {
    model: Model,
    supervisor: Arc<Supervisor>,
}

/// The model list, the model loaded and the owner's marker, shared by the relay connection, the jobs and the manager.
pub struct Engine {
    state_dir: PathBuf,
    settings: Settings,
    /// The catalog, or why there is none (no key to verify a list with).
    catalog: Result<Mutex<Catalog>, String>,
    loaded: Mutex<Option<Loaded>>,
    /// Why the selected model is not loaded, while it is not.
    problem: Mutex<Option<String>>,
    /// The models whose model process went over its memory budget in this run, by SHA-256, with why: never loaded
    /// again, whichever list selects them later.
    over_budget: Mutex<HashMap<String, String>>,
    /// A job is open on the model loaded: a list that expired or no longer names the model does not unload it until
    /// the job is closed (`spec/worker.md` section 5.7).
    job_open: AtomicBool,
    clock: Clock,
}

fn lock<T>(mutex: &Mutex<T>) -> MutexGuard<'_, T> {
    mutex.lock().unwrap_or_else(PoisonError::into_inner)
}

impl Engine {
    /// `catalog` is the opened catalog, or why no list can be taken.
    pub fn new(state_dir: &Path, settings: Settings, catalog: Result<Catalog, String>, clock: Clock) -> Self {
        Self {
            state_dir: state_dir.to_path_buf(),
            settings,
            catalog: catalog.map(Mutex::new),
            loaded: Mutex::new(None),
            problem: Mutex::new(None),
            over_budget: Mutex::new(HashMap::new()),
            job_open: AtomicBool::new(false),
            clock,
        }
    }

    pub fn settings(&self) -> &Settings {
        &self.settings
    }

    /// The model the list held and the budget select now, judged with the clock of this moment, or why none.
    pub fn selected(&self) -> Result<Model, String> {
        let catalog = self.catalog.as_ref().map_err(Clone::clone)?;
        let catalog = lock(catalog);
        let readiness = catalog.readiness((self.clock)(), &self.settings);
        readiness.model().cloned().ok_or_else(|| readiness.to_string())
    }

    /// What `ready` may report now, or why nothing.
    pub fn offer(&self) -> Offer {
        let model = match self.selected() {
            Ok(model) => model,
            Err(why) => return Offer::NotReady(why),
        };
        let supervisor = match lock(&self.loaded).as_ref() {
            Some(loaded) if loaded.model == model => Arc::clone(&loaded.supervisor),
            _ => {
                return Offer::NotReady(
                    lock(&self.problem)
                        .clone()
                        .unwrap_or_else(|| format!("model {} ({}) is not loaded yet", model.sha256, model.name)),
                );
            }
        };
        match supervisor.status() {
            Status::Ready { model, slots, ctx } => Offer::Ready(ReadyInfo { model, slots, ctx }),
            Status::NotReady { reason } => Offer::NotReady(reason),
        }
    }

    /// The owner's marker, read now. A marker that cannot be read counts as a pause: no job is taken on a request
    /// that cannot be read.
    pub fn control(&self) -> Option<Mode> {
        config::read_control(&self.state_dir.join(CONTROL_FILE)).unwrap_or(Some(Mode::Pause))
    }

    /// Whether a job may be taken now, and where to send it.
    pub fn admit(&self) -> Result<Admitted, String> {
        match self.control() {
            Some(Mode::Pause) => return Err("the worker is paused".to_owned()),
            Some(Mode::Drain) => return Err("the worker is draining".to_owned()),
            None => {}
        }
        let model = self.selected()?;
        let supervisor = match lock(&self.loaded).as_ref() {
            Some(loaded) if loaded.model == model => Arc::clone(&loaded.supervisor),
            _ => return Err(format!("model {} is not loaded", model.sha256)),
        };
        let endpoint = supervisor.admit().map_err(|why| why.to_string())?;
        Ok(Admitted {
            endpoint,
            model_name: model.name,
        })
    }

    /// Set by the relay connection when it opens a job, cleared when the job is closed.
    pub fn set_job_open(&self, open: bool) {
        self.job_open.store(open, Ordering::SeqCst);
    }

    pub fn job_open(&self) -> bool {
        self.job_open.load(Ordering::SeqCst)
    }

    /// The id of the model process this run started, while it is not yet reaped: the held supervisor's child, kept
    /// readable through `unload` until the process is stopped. Never read from `llama.pid`, which an earlier run may
    /// have left naming a process that is no longer ours.
    pub fn model_pid(&self) -> Option<u32> {
        lock(&self.loaded)
            .as_ref()
            .and_then(|loaded| loaded.supervisor.child_pid())
    }

    /// Stop the model process, if one runs. The supervisor stays held, and its process's id readable, until the
    /// process is stopped; only then is it let go. A model whose process ended over its memory budget is remembered
    /// (`over_budget`), so that letting its supervisor go does not let it be loaded again.
    pub fn unload(&self) -> Option<Model> {
        let supervisor = lock(&self.loaded)
            .as_ref()
            .map(|loaded| Arc::clone(&loaded.supervisor))?;
        supervisor.stop();
        let model = lock(&self.loaded).take().map(|loaded| loaded.model)?;
        if let Some((why, true)) = supervisor.ended() {
            lock(&self.over_budget).insert(model.sha256.clone(), why);
        }
        Some(model)
    }

    /// Why `model` is not loaded again in this run, when its model process went over its memory budget.
    fn over_budget(&self, model: &Model) -> Option<String> {
        lock(&self.over_budget).get(&model.sha256).cloned()
    }
}

/// The manager's waits. `contract()` holds this worker's values (the contract sets none).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ManagerTiming {
    /// How often the model list is asked for: an hour, plus at most a quarter at random.
    pub refresh: Duration,
    /// After a failure (the list, the download, the start): 10 s doubling to 5 min.
    pub retry_base: Duration,
    pub retry_cap: Duration,
    /// How often the selection is looked at again: 1 s.
    pub tick: Duration,
}

impl ManagerTiming {
    pub const fn contract() -> Self {
        Self {
            refresh: Duration::from_secs(60 * 60),
            retry_base: Duration::from_secs(10),
            retry_cap: Duration::from_secs(5 * 60),
            tick: Duration::from_secs(1),
        }
    }

    fn retry(&self, failures: u32) -> Duration {
        let factor = 2u32.checked_pow(failures.min(31)).unwrap_or(u32::MAX);
        with_jitter(
            self.retry_base
                .checked_mul(factor)
                .unwrap_or(self.retry_cap)
                .min(self.retry_cap),
        )
    }
}

impl Default for ManagerTiming {
    fn default() -> Self {
        Self::contract()
    }
}

/// Starts the model process for a model (`inference::Supervisor::start` with the worker's pin, budget and timing).
pub type Starter = Box<dyn Fn(Model) -> Result<Supervisor, NotStartable> + Send>;

/// The thread that keeps the model list and the model process current.
pub struct Manager {
    pub engine: Arc<Engine>,
    /// `None` when no list can be verified (no key): the panel is then not asked.
    pub client: Option<ModelClient>,
    pub key: SigningKey,
    pub worker_id: String,
    pub models: ModelsDir,
    pub starter: Starter,
    pub timing: ManagerTiming,
    pub log: Log,
    /// Set when the worker stops; the manager then unloads the model and returns.
    pub stop: Arc<AtomicBool>,
}

/// What one step of the manager ended with.
enum Step {
    Go,
    Stopped,
}

impl Manager {
    pub fn run(self) {
        let mut next_fetch = Instant::now();
        let mut fetch_failures: u32 = 0;
        let mut next_load = Instant::now();
        let mut load_failures: u32 = 0;
        let mut said: Option<String> = None;
        while !self.stop.load(Ordering::Relaxed) {
            if let Some(client) = &self.client
                && Instant::now() >= next_fetch
            {
                match self.fetch(client) {
                    Ok(()) => {
                        fetch_failures = 0;
                        next_fetch = Instant::now() + with_jitter(self.timing.refresh);
                    }
                    Err(None) => break,
                    Err(Some(why)) => {
                        let wait = self.timing.retry(fetch_failures);
                        fetch_failures = fetch_failures.saturating_add(1);
                        self.log.line(format!(
                            "models: {why}; asking for the model list again in {:.1} s",
                            wait.as_secs_f64()
                        ));
                        next_fetch = Instant::now() + wait;
                    }
                }
            }
            if let Step::Stopped = self.reconcile(&mut next_load, &mut load_failures, &mut said) {
                break;
            }
            self.sleep(self.timing.tick);
        }
        if let Some(model) = self.engine.unload() {
            self.log.line(format!("models: model {} unloaded", model.sha256));
        }
    }

    fn sleep(&self, wait: Duration) {
        let until = Instant::now() + wait;
        while !self.stop.load(Ordering::Relaxed) {
            let now = Instant::now();
            if now >= until {
                return;
            }
            std::thread::sleep((until - now).min(Duration::from_millis(50)));
        }
    }

    /// Ask for the list and offer it to the catalog. `Err(None)` when stopped.
    fn fetch(&self, client: &ModelClient) -> Result<(), Option<String>> {
        let answer = match client.fetch_list(&self.key, &self.worker_id, &self.stop) {
            Ok(answer) => answer,
            Err(FetchError::Stopped) => return Err(None),
            Err(error) => return Err(Some(error.to_string())),
        };
        let Ok(catalog) = &self.engine.catalog else {
            return Ok(());
        };
        let mut catalog = lock(catalog);
        match catalog.offer(&answer, (self.engine.clock)()) {
            Ok(list) => {
                self.log.line(format!(
                    "models: model list {} taken, expiring {}",
                    list.seq(),
                    list.expires()
                ));
                Ok(())
            }
            // A list not taken changes nothing: the one held is kept (`status.listRefused` says why).
            Err(OfferError::Refused(why)) => {
                self.log
                    .line(format!("models: the model list offered was not taken: {why}"));
                Ok(())
            }
            Err(error @ OfferError::NotRecorded(_)) => Err(Some(error.to_string())),
        }
    }

    /// Load the selected model when it is not the one loaded; unload what no longer is.
    fn reconcile(&self, next_load: &mut Instant, failures: &mut u32, said: &mut Option<String>) -> Step {
        // A supervisor that ended for a cause a new one may get past (a model file missing or corrupt, which `ensure`
        // fetches again; a binary put right) is let go, and loading starts again after the back-off. One that ended
        // over the memory budget stays: that model is not loaded again in this run. Not while a job is open on it.
        if lock(&self.engine.loaded)
            .as_ref()
            .is_some_and(|loaded| matches!(loaded.supervisor.status(), Status::Ready { .. }))
        {
            *failures = 0;
        }
        let ended = lock(&self.engine.loaded)
            .as_ref()
            .and_then(|loaded| loaded.supervisor.ended().map(|end| (loaded.model.sha256.clone(), end)));
        if let Some((sha256, (why, false))) = ended
            && !self.engine.job_open()
        {
            self.engine.unload();
            let wait = self.timing.retry(*failures);
            *failures = failures.saturating_add(1);
            *next_load = Instant::now() + wait;
            if said.as_deref() != Some(why.as_str()) {
                self.log.line(format!(
                    "models: the model process of model {sha256} ended: {why}; loading it again in {:.1} s",
                    wait.as_secs_f64()
                ));
                *said = Some(why.clone());
            }
            *lock(&self.engine.problem) = Some(why);
            return Step::Go;
        }
        let selected = self.engine.selected();
        let loaded = lock(&self.engine.loaded).as_ref().map(|loaded| loaded.model.clone());
        // A job open on the model runs to its end; the model is unloaded once it is closed. New work is refused
        // meanwhile, since `offer` and `admit` ask the list themselves. The memory budget is not this: the model
        // process stops itself at once over its budget.
        if loaded.is_some() && loaded.as_ref() != selected.as_ref().ok() && self.engine.job_open() {
            return Step::Go;
        }
        if loaded.is_some() && loaded.as_ref() != selected.as_ref().ok() {
            if let Some(model) = self.engine.unload() {
                self.log.line(format!(
                    "models: model {} unloaded: {}",
                    model.sha256,
                    match &selected {
                        Ok(other) => format!("the list now selects model {}", other.sha256),
                        Err(why) => why.clone(),
                    }
                ));
            }
            *next_load = Instant::now();
            *failures = 0;
        }
        let model = match selected {
            Ok(model) if lock(&self.engine.loaded).is_none() => model,
            Ok(_) => return Step::Go,
            Err(why) => {
                if said.as_deref() != Some(why.as_str()) {
                    self.log.line(format!("models: not ready: {why}"));
                    *said = Some(why);
                }
                return Step::Go;
            }
        };
        if let Some(why) = self.engine.over_budget(&model) {
            if said.as_deref() != Some(why.as_str()) {
                self.log
                    .line(format!("models: model {} not loaded: {why}", model.sha256));
                *said = Some(why.clone());
            }
            *lock(&self.engine.problem) = Some(why);
            return Step::Go;
        }
        if Instant::now() < *next_load {
            return Step::Go;
        }
        let failed = |problem: String, failures: &mut u32, next_load: &mut Instant, said: &mut Option<String>| {
            let wait = self.timing.retry(*failures);
            *failures = failures.saturating_add(1);
            *next_load = Instant::now() + wait;
            if said.as_deref() != Some(problem.as_str()) {
                self.log.line(format!(
                    "models: model {} not loaded: {problem}; trying again in {:.1} s",
                    model.sha256,
                    wait.as_secs_f64()
                ));
                *said = Some(problem.clone());
            }
            *lock(&self.engine.problem) = Some(problem);
        };
        let list = match &self.engine.catalog {
            Ok(catalog) => lock(catalog).held().cloned(),
            Err(_) => None,
        };
        let (Some(list), Some(client)) = (list, &self.client) else {
            failed("no model list is held".to_owned(), failures, next_load, said);
            return Step::Go;
        };
        *lock(&self.engine.problem) = Some(format!("model {} is being checked or downloaded", model.sha256));
        let ensured = client.ensure(
            &self.key,
            &self.worker_id,
            &list,
            &model,
            &self.models,
            self.engine.settings.disk_quota,
            &self.stop,
        );
        match ensured {
            Ok(_) => {}
            // Both ways a download stops when asked to.
            Err(DownloadError::Stopped | DownloadError::Fetch(FetchError::Stopped)) => return Step::Stopped,
            Err(error) => {
                failed(error.to_string(), failures, next_load, said);
                return Step::Go;
            }
        }
        match (self.starter)(model.clone()) {
            Ok(supervisor) => {
                self.log.line(format!(
                    "models: model {} ({}) is being loaded",
                    model.sha256, model.name
                ));
                *lock(&self.engine.problem) = None;
                *lock(&self.engine.loaded) = Some(Loaded {
                    model,
                    supervisor: Arc::new(supervisor),
                });
                // The back-off starts over only once the model process has been ready (below), not when a start
                // merely returned: a supervisor that ends right after every start would otherwise be loaded again,
                // and its model file hashed again, every `retry_base` for ever.
                *said = None;
            }
            Err(why) => failed(why.to_string(), failures, next_load, said),
        }
        Step::Go
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_stale_llama_pid_never_names_the_model_process() {
        let dir = std::env::temp_dir().join(format!("spacegoat-worker-engine-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        assert!(std::fs::create_dir_all(&dir).is_ok());
        let engine = Engine::new(&dir, Settings::default(), Err("no list".to_owned()), system_clock());
        assert!(crate::fsutil::write_own_file(&dir.join(crate::statedir::MODEL_PID_FILE), b"4242\n").is_ok());
        assert_eq!(engine.model_pid(), None);
        let _ = std::fs::remove_dir_all(&dir);
    }
}
