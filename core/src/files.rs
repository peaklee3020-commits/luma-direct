//! Clipboard file offers. Only a display name and totals are announced.
//! Both peers must enable file synchronization. Native copy and cut gestures
//! initiate a push. Legacy explicit offers still need a push or pull.
//! Packet and disk queues are bounded and belong to one transport generation.
mod storage;
pub(crate) use storage::cache::{
    idle as cache_idle, resume as cache_resume, watching as cache_watching,
};
#[cfg(test)]
mod tests;
mod worker;
use crate::{
    exchange::{CopyItem, CHUNK},
    protocol::{Input, FILES, FILE_PACKET, PREFIX},
    session::Session,
};
use anyhow::{ensure, Result};
use bytes::Bytes;
use std::{
    collections::VecDeque,
    path::PathBuf,
    sync::{
        atomic::{
            AtomicBool, AtomicU32,
            Ordering::{Acquire, Relaxed, Release},
        },
        mpsc::{self, SyncSender},
        Arc, Mutex,
    },
    time::{Duration, Instant},
};
use tokio::sync::Notify;

pub const MAX_WIRE: usize = 5 + CHUNK;
pub const LOCAL_PATHS: u8 = 4; // Local-only clipboard result. Never accepted by Assembly.
const IDLE: u32 = 0;
const PREPARING: u32 = 1;
const OFFERED: u32 = 2;
const AVAILABLE: u32 = 3;
const SENDING: u32 = 4;
const RECEIVING: u32 = 5;
const SENT: u32 = 6;
const RECEIVED: u32 = 7;
const CANCELED: u32 = 8;
const FAILED: u32 = 9;
const CUT_READY: u32 = 10;
const MOVED: u32 = 11;
const KEPT: u32 = 12;
const SAVED: u32 = 13;
const SUPERSEDED: u32 = 14;
pub const LOCAL_CUT: u8 = 5; // Only a completed local delivery can carry this kind.
#[derive(Default, Clone, Copy, PartialEq, Eq)]
enum Intent {
    #[default]
    Offer,
    Copy,
    Cut,
}
type Ticket = [u8; 16];
const MOVE_TTL: Duration = Duration::from_secs(300);
const OFFER: u8 = 1;
const REQUEST: u8 = 2;
const PUSH: u8 = 3;
const ENTRY: u8 = 4;
const DATA: u8 = 5;
const END_FILE: u8 = 6;
const COMPLETE: u8 = 7;
const WRITTEN: u8 = 8;
const CANCEL: u8 = 9;
const ACK: u8 = 10;
// Optional extensions always have a zero outer ID. Older peers already
// discard records with this ID, receiving a normal, non-destructive copy.
const CUT_INTENT: u8 = 11;
const MOVED_TO_DESTINATION: u8 = 12;

#[repr(C)]
#[derive(Copy, Clone)]
pub struct FileInfo {
    pub state: u32,
    pub entries: u32,
    pub total_bytes: u64,
    pub done_bytes: u64,
    pub name: [u8; 256],
}
impl Default for FileInfo {
    fn default() -> Self {
        Self {
            state: IDLE,
            entries: 0,
            total_bytes: 0,
            done_bytes: 0,
            name: [0; 256],
        }
    }
}
impl FileInfo {
    fn new(state: u32, entries: usize, total: u64, name: &str) -> Self {
        let mut info = Self {
            state,
            entries: entries as u32,
            total_bytes: total,
            ..Self::default()
        };
        info.name[..name.len()].copy_from_slice(name.as_bytes());
        info
    }
}
enum Job {
    Offer(u32, Vec<PathBuf>),
    Send(u32),
    Accept(u32),
    Cancel(u32),
    Incoming(Bytes),
    Written(u32, bool, u64),
    Stop,
}
#[derive(Default)]
struct View {
    info: FileInfo,
    id: u32,
    delivery: Option<CopyItem>,
    paste: Option<Instant>,
    defer_clipboard: bool,
    committing: bool,
    intent: Intent,
    receipt: Option<(Ticket, Instant)>,
}
struct Network {
    queue: VecDeque<Bytes>,
    next_send: Instant,
}
#[derive(Default)]
struct Folders {
    inbox: Option<PathBuf>,
    downloads: Option<PathBuf>,
    revision: u64,
}
impl Folders {
    fn clipboard_root(&self) -> Option<&std::path::Path> {
        self.inbox
            .as_deref()
            .filter(|p| Some(*p) != self.downloads.as_deref())
    }
}
struct Lane {
    alive: AtomicBool,
    host: bool,
    tx: SyncSender<Job>,
    status: Mutex<View>,
    wire: Mutex<Network>,
    wake: Notify,
    paste: Notify,
    folders: Arc<Mutex<Folders>>,
}
impl Lane {
    fn post(&self, job: Job) -> bool {
        self.alive.load(Acquire) && self.tx.try_send(job).is_ok()
    }
    fn work_allowed(&self, id: u32) -> bool {
        self.alive.load(Acquire) && self.status.lock().unwrap().id == id
    }
    fn enqueue(&self, packet: Bytes) -> Result<()> {
        let mut wire = self.wire.lock().unwrap();
        ensure!(wire.queue.len() < 64, "传输队列已满");
        wire.queue.push_back(packet);
        self.wake.notify_one();
        Ok(())
    }
    fn stop(&self) {
        self.alive.store(false, Release);
        let _ = self.tx.try_send(Job::Stop);
        self.wake.notify_waiters();
        self.paste.notify_waiters();
    }
    async fn next(&self, kbps: u32, rtt: u32) -> Bytes {
        loop {
            let sleep = {
                let mut w = self.wire.lock().unwrap();
                if let Some(packet) = w.queue.front() {
                    let len = packet.len();
                    if len > PREFIX + 5 && packet[PREFIX] == DATA {
                        let now = Instant::now();
                        let delay = w.next_send.saturating_duration_since(now);
                        if !delay.is_zero() {
                            Some(delay)
                        } else {
                            // File data yields to control, audio and video. Pace only
                            // bulk payloads, not individual ACKs or UI actions.
                            let rate = (kbps as u64 * 125).clamp(256_000, 20_000_000);
                            let rate = if rtt > 120 {
                                rate / 4
                            } else if rtt > 45 {
                                rate / 2
                            } else {
                                rate
                            };
                            w.next_send =
                                now + Duration::from_micros(len as u64 * 1_000_000 / rate);
                            return w.queue.pop_front().unwrap();
                        }
                    } else {
                        return w.queue.pop_front().unwrap();
                    }
                } else {
                    None
                }
            };
            match sleep {
                Some(wait) => tokio::time::sleep(wait).await,
                None => self.wake.notified().await,
            }
        }
    }
}
#[derive(Default)]
pub(crate) struct Files {
    lane: Mutex<Option<Arc<Lane>>>,
    folders: Arc<Mutex<Folders>>,
}
pub struct Guard<'a>(&'a Files);
impl Drop for Guard<'_> {
    fn drop(&mut self) {
        if let Some(l) = self.0.lane.lock().unwrap().take() {
            l.stop();
        }
    }
}

impl Files {
    // Called with the keyboard locked. No file callback waits on that lock.
    pub fn consume_paste(&self) -> bool {
        self.active().is_some_and(|l| {
            let mut v = l.status.lock().unwrap();
            matches!(v.info.state, SENT | CUT_READY)
                && v.paste
                    .take()
                    .is_some_and(|t| t.elapsed() < Duration::from_secs(8))
        })
    }
    pub fn offer_paths(&self, bytes: &[u8]) -> bool {
        self.paths(bytes, Intent::Offer)
    }
    pub fn native_paths(&self, bytes: &[u8], cut: bool) -> bool {
        self.paths(bytes, if cut { Intent::Cut } else { Intent::Copy })
    }
    fn paths(&self, bytes: &[u8], intent: Intent) -> bool {
        let Ok(list) = std::str::from_utf8(bytes) else {
            return false;
        };
        if !list.ends_with('\0') || list.len() > storage::MAX_NAMES {
            return false;
        }
        let mut paths = Vec::new();
        for name in list.split_terminator('\0') {
            let path = PathBuf::from(name);
            if paths.len() >= storage::MAX_ENTRIES || !storage::local_path(&path) {
                return false;
            }
            paths.push(path);
        }
        self.select(paths, intent)
    }
    fn active(&self) -> Option<Arc<Lane>> {
        self.lane.lock().unwrap().clone()
    }
    pub fn activate(&self, enabled: bool, host: bool) -> Result<Guard<'_>> {
        let guard = Guard(self);
        if enabled {
            let (tx, rx) = mpsc::sync_channel(64);
            let lane = Arc::new(Lane {
                alive: true.into(),
                host,
                tx,
                status: Mutex::new(View::default()),
                wire: Mutex::new(Network {
                    queue: VecDeque::new(),
                    next_send: Instant::now(),
                }),
                wake: Notify::new(),
                paste: Notify::new(),
                folders: self.folders.clone(),
            });
            let disk = lane.clone();
            std::thread::Builder::new()
                .name("luma-files".into())
                .spawn(move || worker::run(disk, rx))?;
            *self.lane.lock().unwrap() = Some(lane);
        }
        Ok(guard)
    }
    pub fn root(&self, path: PathBuf) -> bool {
        self.roots(Some(path.clone()), Some(path))
    }
    pub fn roots(&self, inbox: Option<PathBuf>, downloads: Option<PathBuf>) -> bool {
        let inbox = inbox.filter(|p| storage::local_path(p));
        let downloads = downloads.filter(|p| storage::local_path(p));
        let usable = inbox.is_some() || downloads.is_some();
        *self.folders.lock().unwrap() = Folders {
            inbox,
            downloads,
            revision: 0,
        };
        usable
    }
    pub fn observe_cache(&self, stamp: u64) {
        let mut folders = self.folders.lock().unwrap();
        if stamp == 0 || folders.revision == stamp {
            return;
        }
        folders.revision = stamp;
        if let Some(inbox) = folders.clipboard_root() {
            storage::cache::observe(inbox, stamp);
        }
    }
    pub fn observe(&self, input: Input) {
        // Key releases belonging to the original Ctrl/Cmd+V do not change
        // its target. A mouse click, wheel, focus reset or other key does.
        if matches!(input.kind, 1 | 2) || (input.kind == 5 && input.y == 0) {
            return;
        }
        if let Some(l) = self.active() {
            l.status.lock().unwrap().paste = None;
        }
    }
    pub fn info(&self) -> FileInfo {
        self.active()
            .map(|l| l.status.lock().unwrap().info)
            .unwrap_or_default()
    }
    #[cfg(test)]
    pub fn prepare(&self, paths: Vec<PathBuf>) -> bool {
        self.select(paths, Intent::Offer)
    }
    fn select(&self, paths: Vec<PathBuf>, intent: Intent) -> bool {
        let Some(l) = self.active() else {
            return false;
        };
        if paths.is_empty() || paths.len() > storage::MAX_ENTRIES {
            return false;
        }
        let mut v = l.status.lock().unwrap();
        if matches!(v.info.state, SENDING | RECEIVING) {
            // A new native copy supersedes automated transfers. Queue one
            // replacement on the same disk worker. Its offer() retires the
            // previous task in order, even if a clipboard receipt is in
            // flight. A late receipt cannot replace the new View's ID.
            if intent == Intent::Offer
                || !v.defer_clipboard
                || (v.info.state == SENDING && v.intent == Intent::Offer)
            {
                return false;
            }
        }
        static NEXT: AtomicU32 = AtomicU32::new(1);
        let id = (NEXT.fetch_add(1, Relaxed) & 0x7fff_ffff).max(1) | ((l.host as u32) << 31);
        if !l.post(Job::Offer(id, paths)) {
            return false;
        }
        *v = View {
            info: FileInfo {
                state: PREPARING,
                ..FileInfo::default()
            },
            id,
            intent,
            ..View::default()
        };
        true
    }
    pub fn changed(&self) {
        self.clear_selection(false);
    }
    pub(crate) fn supersede_outgoing(&self) {
        self.clear_selection(true);
    }
    fn clear_selection(&self, outgoing_only: bool) {
        if let Some(l) = self.active() {
            let mut v = l.status.lock().unwrap();
            v.paste = None;
            if outgoing_only
                && !matches!(
                    v.info.state,
                    PREPARING
                        | OFFERED
                        | SENDING
                        | CUT_READY
                        | SENT
                        | KEPT
                        | SUPERSEDED
                        | MOVED
                        | FAILED
                        | CANCELED
                )
            {
                return;
            }
            if matches!(v.info.state, SENDING | RECEIVING) {
                v.defer_clipboard = true;
                if let Some(item) = v.delivery.take() {
                    l.post(Job::Written(item.serial, false, 0));
                }
            } else {
                if (PREPARING..=AVAILABLE).contains(&v.info.state) {
                    l.post(Job::Cancel(v.id));
                }
                *v = View::default();
            }
        }
    }
    pub fn accept(&self) -> bool {
        self.active().is_some_and(|l| {
            let v = l.status.lock().unwrap();
            v.info.state == AVAILABLE && l.post(Job::Accept(v.id))
        })
    }
    pub fn cancel(&self) -> bool {
        self.active().is_some_and(|l| {
            let mut v = l.status.lock().unwrap();
            if v.committing
                || !(PREPARING..=RECEIVING).contains(&v.info.state)
                || !l.post(Job::Cancel(v.id))
            {
                return false;
            }
            v.info.state = CANCELED;
            v.id = 0;
            v.paste = None;
            v.delivery = None;
            true
        })
    }
    fn push(&self, auto: bool) -> bool {
        let Some(l) = self.active() else {
            return false;
        };
        let mut v = l.status.lock().unwrap();
        // Never replay the previous clipboard when a native selection failed.
        if auto
            && v.intent != Intent::Offer
            && matches!(v.info.state, FAILED | CANCELED)
            && !v.defer_clipboard
        {
            return true;
        }
        if v.defer_clipboard || !matches!(v.info.state, PREPARING | OFFERED | SENDING) {
            return false;
        }
        if v.intent == Intent::Offer && v.info.state != SENDING && !l.post(Job::Send(v.id)) {
            return false;
        }
        if auto {
            v.paste = Some(Instant::now());
        }
        true
    }
    pub(crate) fn selection_written(&self) -> bool {
        self.active().is_some_and(|l| {
            let v = l.status.lock().unwrap();
            v.intent != Intent::Offer
                && !v.defer_clipboard
                && matches!(v.info.state, SENT | CUT_READY)
        })
    }
    pub(crate) fn cut_selected(&self) -> bool {
        self.active().is_some_and(|l| {
            let v = l.status.lock().unwrap();
            v.intent == Intent::Cut
                && !v.defer_clipboard
                && matches!(v.info.state, PREPARING | SENDING | SENT | CUT_READY)
        })
    }
    pub fn send(&self) -> bool {
        self.push(false)
    }
    // Triggered only by an OS-level move witness on the receiving machine.
    // A write into its clipboard or our download folder is insufficient.
    pub fn moved(&self, id: u32) -> bool {
        self.active().is_some_and(|l| {
            let mut v = l.status.lock().unwrap();
            if v.id != id || v.info.state != RECEIVED {
                return false;
            }
            let Some((ticket, start)) = v.receipt else {
                return false;
            };
            if start.elapsed() > MOVE_TTL
                || l.enqueue(worker::extension(MOVED_TO_DESTINATION, id, ticket))
                    .is_err()
            {
                return false;
            }
            v.receipt = None;
            let folders = l.folders.lock().unwrap();
            if let Some(inbox) = folders.clipboard_root() {
                storage::cache::observe(inbox, folders.revision);
            }
            true
        })
    }
    pub fn delivery(&self) -> Option<CopyItem> {
        self.active()?.status.lock().unwrap().delivery.take()
    }
    #[cfg(test)]
    pub fn written(&self, serial: u32, ok: bool) {
        self.written_at(serial, ok, 0);
    }
    pub fn written_at(&self, serial: u32, ok: bool, stamp: u64) {
        if let Some(l) = self.active() {
            l.post(Job::Written(serial, ok, stamp));
        }
    }
    pub fn receive(&self, b: Bytes) -> Result<()> {
        ensure!(
            (5..=MAX_WIRE).contains(&b.len())
                && self.active().is_some_and(|l| l.post(Job::Incoming(b))),
            "未授权或超出文件传输窗口"
        );
        Ok(())
    }
    pub async fn next(&self, kbps: u32, rtt: u32) -> Bytes {
        if let Some(l) = self.active() {
            l.next(kbps, rtt).await
        } else {
            std::future::pending().await
        }
    }
}
impl Session {
    pub(crate) fn intercept_paste(&self) -> bool {
        !self.host
            && self.feature(crate::protocol::CLIP)
            && ((self.feature(FILES) && self.files.push(true)) || self.clipboard.defer_paste())
    }
    pub(crate) async fn paste_after_transfer(&self) -> Result<()> {
        let Some(l) = self.files.active() else {
            return std::future::pending().await;
        };
        loop {
            l.paste.notified().await;
            self.send_paste();
        }
    }
}
