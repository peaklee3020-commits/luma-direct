//! One disk worker per negotiated transfer lane. Restrict the number of
//! in-flight records so that a slow disk cannot stall input or fill memory.
use super::storage::{valid_leaf, Entry, Manifest, Staging, MAX_BYTES, MAX_ENTRIES};
use super::*;
use crate::protocol::packet;
use anyhow::{bail, Context};
use bytes::{Buf, BufMut, BytesMut};
use ring::digest::{Context as Digest, SHA256};
use std::{
    fs::File,
    io::{Read, Write},
    sync::mpsc::RecvTimeoutError,
};
const WINDOW: usize = 12;

fn record(tag: u8, id: u32, len: usize) -> BytesMut {
    let mut b = packet(FILE_PACKET, 5 + len);
    b.put_u8(tag);
    b.put_u32(id);
    b
}
pub(super) fn extension(tag: u8, id: u32, ticket: Ticket) -> Bytes {
    let mut b = record(tag, 0, 4 + ticket.len());
    b.put_u32(id);
    b.put_slice(&ticket);
    b.freeze()
}
fn small_record(tag: u8, id: u32, ok: bool) -> Bytes {
    let mut b = record(tag, id, 1);
    b.put_u8(u8::from(ok));
    b.freeze()
}
struct Open {
    file: File,
    left: u64,
    digest: Digest,
}
impl Open {
    fn new(file: File, n: u64) -> Self {
        Self {
            file,
            left: n,
            digest: Digest::new(&SHA256),
        }
    }
}
struct PendingCut {
    id: u32,
    since: Instant,
    ticket: Ticket,
    tree: Manifest,
}
struct Sender {
    ticket: Option<Ticket>,
    tree: Manifest,
    next: usize,
    current: Option<Open>,
    started: bool,
    finishing: bool,
    confirmed: u32,
    pending: VecDeque<u64>,
}
impl Sender {
    fn new(tree: Manifest, ticket: Option<Ticket>) -> Self {
        Self {
            tree,
            ticket,
            next: 0,
            current: None,
            started: false,
            finishing: false,
            confirmed: 0,
            pending: VecDeque::new(),
        }
    }
    fn ack(&mut self, serial: u32) -> Result<u64> {
        ensure!(serial == self.confirmed + 1, "文件确认序号错误");
        self.confirmed = serial;
        self.pending.pop_front().context("未发送的文件记录")
    }
    fn fill(&mut self, l: &Lane, id: u32) -> Result<()> {
        while self.started && !self.finishing && self.pending.len() < WINDOW && l.work_allowed(id) {
            let mut size = 0;
            let item = if let Some(f) = self.current.as_mut() {
                if f.left == 0 {
                    let f = self.current.take().unwrap();
                    self.tree.verify(self.next - 1, &f.file)?;
                    let mut b = record(END_FILE, id, 32);
                    let sum = f.digest.finish();
                    b.put_slice(sum.as_ref());
                    if self.ticket.is_some() {
                        self.tree.record_hash(self.next - 1, sum.as_ref());
                    }
                    b
                } else {
                    let n = f.left.min(CHUNK as u64) as usize;
                    let mut b = record(DATA, id, n);
                    let start = b.len();
                    b.resize(start + n, 0);
                    f.file.read_exact(&mut b[start..])?;
                    f.digest.update(&b[start..]);
                    size = n as u64;
                    f.left -= size;
                    b
                }
            } else if self.next < self.tree.count() {
                let index = self.next;
                let e = self.tree.entry(index);
                self.current = self.tree.open(index)?.map(|file| Open::new(file, e.size));
                self.next += 1;
                let mut b = record(ENTRY, id, 13 + e.name.len());
                b.put_u32(e.parent);
                b.put_u8(u8::from(e.is_dir));
                b.put_u64(e.size);
                b.put_slice(e.name.as_bytes());
                b
            } else {
                if self.pending.is_empty() {
                    // The text/image stream can overtake a large transfer.
                    // A newer copy preserves the download, but supersedes
                    // this selection on both system clipboards.
                    let save_only = l.status.lock().unwrap().defer_clipboard;
                    l.enqueue(small_record(COMPLETE, id, save_only))?;
                    self.finishing = true;
                }
                return Ok(());
            };
            self.pending.push_back(size);
            l.enqueue(item.freeze())?;
        }
        Ok(())
    }
}

struct Receiver {
    first: String,
    entries: usize,
    total: u64,
    count: usize,
    serial: u32,
    done: u64,
    // Drop the open handle before the staging folder, including on Windows.
    current: Option<Open>,
    stage: Option<Staging>,
    published: Option<Box<storage::cache::Batch>>,
    delivered: bool,
    ticket: Option<Ticket>,
}
impl Receiver {
    fn from_offer(mut body: Bytes) -> Result<Self> {
        ensure!((13..=12 + 255).contains(&body.len()), "文件邀约长度无效");
        let entries = body.get_u32() as usize;
        let total = body.get_u64();
        let first = std::str::from_utf8(&body)?.to_owned();
        ensure!(
            (1..=MAX_ENTRIES).contains(&entries) && total <= MAX_BYTES && valid_leaf(&first),
            "文件邀约无效"
        );
        Ok(Self {
            first,
            entries,
            total,
            count: 0,
            serial: 0,
            done: 0,
            current: None,
            stage: None,
            published: None,
            delivered: false,
            ticket: None,
        })
    }
    fn begin(&mut self, l: &Lane, id: u32) -> Result<()> {
        if self.stage.is_some() || self.delivered {
            return Ok(());
        }
        let root = l
            .folders
            .lock()
            .unwrap()
            .inbox
            .clone()
            .context("未选择接收目录")?;
        self.stage = Some(Staging::new(&root, self.entries, self.total)?);
        status(l, id, RECEIVING);
        l.enqueue(record(REQUEST, id, 0).freeze())
    }
    fn accept(&mut self, l: &Lane, id: u32, tag: u8, mut body: Bytes) -> Result<()> {
        let stage = self.stage.as_mut().context("尚未同意接收文件")?;
        match tag {
            ENTRY => {
                ensure!(
                    self.current.is_none() && (14..=13 + 255).contains(&body.len()),
                    "文件信息顺序错误"
                );
                let parent = body.get_u32();
                let dir = body.get_u8();
                let size = body.get_u64();
                let name = std::str::from_utf8(&body)?.to_owned();
                ensure!(
                    dir <= 1 && (self.count != 0 || name == self.first),
                    "文件名与邀约不同"
                );
                self.current = stage
                    .create(Entry {
                        parent,
                        is_dir: dir == 1,
                        size,
                        name,
                    })?
                    .map(|file| Open::new(file, size));
                self.count += 1;
            }
            DATA => {
                let f = self.current.as_mut().context("文件未开启")?;
                ensure!(
                    body.len() == f.left.min(CHUNK as u64) as usize && !body.is_empty(),
                    "文件数据长度无效"
                );
                f.file.write_all(&body)?;
                f.digest.update(&body);
                f.left -= body.len() as u64;
                self.done += body.len() as u64;
                progress(l, id, body.len() as u64);
            }
            END_FILE => {
                let f = self.current.take().context("文件未开启")?;
                ensure!(
                    f.left == 0 && body.as_ref() == f.digest.finish().as_ref(),
                    "文件校验失败"
                );
                f.file.sync_data()?;
            }
            _ => bail!("文件记录类型错误"),
        }
        self.serial += 1;
        let mut ack = record(ACK, id, 4);
        ack.put_u32(self.serial);
        l.enqueue(ack.freeze())
    }
    fn finish(&mut self, l: &Lane, id: u32, save_only: bool) -> Result<()> {
        ensure!(
            self.stage.is_some()
                && self.current.is_none()
                && self.done == self.total
                && self.count == self.entries
                && l.work_allowed(id),
            "传输未完成"
        );
        // From here through the native clipboard receipt Cancel cannot
        // retract an atomic directory rename. Publish that boundary first.
        {
            let mut v = l.status.lock().unwrap();
            ensure!(v.id == id && l.alive.load(Acquire), "传输已取消");
            v.committing = true;
            v.defer_clipboard |= save_only;
        }
        let (paths, batch) = self.stage.take().unwrap().publish()?;
        self.published = Some(Box::new(batch));
        self.delivered = true;
        if save_only {
            ensure!(l.post(Job::Written(id, true, 0)), "无法确认接收");
            return Ok(());
        }
        let mut data = Vec::new();
        for path in &paths {
            data.extend_from_slice(path.to_str().context("接收路径不可用")?.as_bytes());
            data.push(0);
        }
        let mut v = l.status.lock().unwrap();
        if v.id == id {
            if v.defer_clipboard {
                l.post(Job::Written(id, false, 0));
            } else {
                v.delivery = Some(CopyItem {
                    kind: if self.ticket.is_some() {
                        LOCAL_CUT
                    } else {
                        LOCAL_PATHS
                    },
                    data: data.into(),
                    serial: id,
                });
            }
        }
        Ok(())
    }
}

fn status(l: &Lane, id: u32, state: u32) {
    let mut v = l.status.lock().unwrap();
    if v.id == id {
        // A completed download can outlive the selection that started
        // it. Never advertise that download as the current clipboard.
        v.info.state = match state {
            SENT if v.defer_clipboard => SUPERSEDED,
            RECEIVED if v.defer_clipboard => SAVED,
            _ => state,
        };
        if !matches!(v.info.state, SENDING | SENT | CUT_READY) {
            v.paste = None;
        }
        if state != RECEIVING {
            v.delivery = None;
        }
    }
}
fn progress(l: &Lane, id: u32, bytes: u64) {
    let mut v = l.status.lock().unwrap();
    if v.id == id {
        v.info.done_bytes += bytes;
    }
}
enum Task {
    Idle,
    Send(Sender),
    Receive(Receiver),
}
struct Worker {
    l: Arc<Lane>,
    id: u32,
    task: Task,
    pending: Option<PendingCut>,
}
impl Worker {
    fn clear(&mut self, state: u32, tell: bool) {
        if self.id == 0 {
            return;
        }
        let id = std::mem::take(&mut self.id);
        self.task = Task::Idle;
        status(&self.l, id, state);
        if matches!(state, CANCELED | FAILED) {
            self.l
                .wire
                .lock()
                .unwrap()
                .queue
                .retain(|b| b[PREFIX + 1..PREFIX + 5] != id.to_be_bytes());
            if tell {
                let _ = self.l.enqueue(small_record(CANCEL, id, state == FAILED));
            }
        }
    }
    fn offer(&mut self, id: u32, paths: Vec<PathBuf>) -> Result<()> {
        if !self.l.work_allowed(id) {
            return Ok(());
        }
        self.clear(CANCELED, true);
        self.id = id;
        self.pending = None;
        let mut tree = Manifest::scan(paths, &|| self.l.work_allowed(id))?;
        let intent = self.l.status.lock().unwrap().intent;
        let ticket =
            if intent == Intent::Cut && tree.prepare_move(&|| self.l.work_allowed(id)).is_ok() {
                let mut t = Ticket::default();
                for chunk in t.chunks_mut(4) {
                    chunk.copy_from_slice(&storage::token()?.to_ne_bytes());
                }
                Some(t)
            } else {
                None
            };
        if !self.l.work_allowed(id) {
            return Ok(());
        }
        let name = &tree.entry(0).name;
        let mut b = record(OFFER, id, 12 + name.len());
        b.put_u32(tree.count() as u32);
        b.put_u64(tree.total);
        b.put_slice(name.as_bytes());
        {
            let mut v = self.l.status.lock().unwrap();
            if v.id != id {
                return Ok(());
            }
            v.info = FileInfo::new(
                if intent == Intent::Offer {
                    OFFERED
                } else {
                    SENDING
                },
                tree.count(),
                tree.total,
                name,
            );
        }
        self.task = Task::Send(Sender::new(tree, ticket));
        self.l.enqueue(b.freeze())?;
        if let Some(t) = ticket {
            self.l.enqueue(extension(CUT_INTENT, id, t))?;
        }
        if intent != Intent::Offer {
            self.l.enqueue(record(PUSH, id, 0).freeze())?;
        }
        Ok(())
    }
    fn optional(&mut self, tag: u8, mut packet: Bytes) {
        if packet.len() != 4 + std::mem::size_of::<Ticket>() {
            return;
        }
        let id = packet.get_u32();
        let mut ticket = Ticket::default();
        packet.copy_to_slice(&mut ticket);
        if tag == CUT_INTENT && self.id == id && self.l.work_allowed(id) {
            if let Task::Receive(r) = &mut self.task {
                if !r.delivered && r.stage.is_none() && r.ticket.is_none() {
                    r.ticket = Some(ticket);
                }
            }
            return;
        }
        if tag != MOVED_TO_DESTINATION
            || !self
                .pending
                .as_ref()
                .is_some_and(|p| p.id == id && p.ticket == ticket)
        {
            return;
        }
        // Only a still-current local Cut can be finalized. The peer never
        // supplies a source name, a destination path or a removal request.
        let pending = self.pending.take().unwrap();
        let root = self.l.folders.lock().unwrap().downloads.clone();
        let current = || {
            let v = self.l.status.lock().unwrap();
            self.l.alive.load(Acquire)
                && v.id == id
                && v.info.state == CUT_READY
                && v.intent == Intent::Cut
                && !v.defer_clipboard
                && pending.since.elapsed() <= MOVE_TTL
        };
        let saved = root
            .as_ref()
            .is_some_and(|root| current() && pending.tree.retain_move(root, &current).is_ok());
        status(&self.l, id, if saved { MOVED } else { KEPT });
    }
    fn incoming(&mut self, mut packet: Bytes) -> Result<()> {
        let tag = packet.get_u8();
        let id = packet.get_u32();
        if id == 0 {
            self.optional(tag, packet);
            return Ok(());
        }
        if tag == OFFER {
            ensure!(
                id != 0 && (id >> 31 != 0) != self.l.host,
                "文件邀约方向错误"
            );
            let Ok(next) = Receiver::from_offer(packet) else {
                return self.l.enqueue(small_record(CANCEL, id, true));
            };
            // A simultaneous local copy takes precedence. Never displace
            // an ongoing download or an already announced local selection.
            if !matches!(self.task, Task::Idle) {
                return self.l.enqueue(small_record(CANCEL, id, false));
            }
            let mut view = self.l.status.lock().unwrap();
            if view.info.state == PREPARING {
                return self.l.enqueue(small_record(CANCEL, id, false));
            }
            *view = View {
                id,
                info: FileInfo::new(AVAILABLE, next.entries, next.total, &next.first),
                ..View::default()
            };
            self.id = id;
            self.pending = None;
            self.task = Task::Receive(next);
            return Ok(());
        }
        if id == 0 || id != self.id || !self.l.work_allowed(id) {
            return Ok(());
        }
        match (&mut self.task, tag) {
            (_, CANCEL) if packet.len() == 1 => {
                self.clear(if packet[0] == 0 { CANCELED } else { FAILED }, false)
            }
            (Task::Receive(r), PUSH) if packet.is_empty() => r.begin(&self.l, id)?,
            (Task::Receive(r), ENTRY | DATA | END_FILE) => r.accept(&self.l, id, tag, packet)?,
            (Task::Receive(r), COMPLETE) if packet.len() == 1 && packet[0] <= 1 => {
                r.finish(&self.l, id, packet[0] != 0)?
            }
            (Task::Send(s), REQUEST) if packet.is_empty() && !s.started => {
                s.started = true;
                status(&self.l, id, SENDING);
            }
            (Task::Send(s), ACK) if packet.len() == 4 && s.started => {
                let amount = s.ack(packet.get_u32())?;
                progress(&self.l, id, amount);
            }
            (Task::Send(s), WRITTEN) if packet.len() == 1 && s.finishing => {
                if packet[0] == 1 {
                    if let Some(ticket) = s
                        .ticket
                        .filter(|_| !self.l.status.lock().unwrap().defer_clipboard)
                    {
                        self.pending = Some(PendingCut {
                            id,
                            ticket,
                            tree: std::mem::take(&mut s.tree),
                            since: Instant::now(),
                        });
                        self.clear(CUT_READY, false);
                    } else {
                        self.clear(SENT, false);
                    }
                    self.l.paste.notify_one();
                } else {
                    self.clear(FAILED, false);
                }
            }
            _ => bail!("文件记录顺序错误"),
        }
        Ok(())
    }
    fn job(&mut self, job: Job) -> Result<()> {
        match job {
            Job::Offer(id, paths) => self.offer(id, paths)?,
            Job::Accept(id) if id == self.id => {
                if let Task::Receive(r) = &mut self.task {
                    r.begin(&self.l, id)?;
                }
            }
            Job::Send(id) if id == self.id => {
                if matches!(&self.task,Task::Send(s) if !s.started) {
                    self.l.enqueue(record(PUSH, id, 0).freeze())?;
                }
            }
            Job::Incoming(b) => self.incoming(b)?,
            Job::Cancel(id) if id == self.id => self.clear(CANCELED, true),
            Job::Written(id, ok, stamp) if id == self.id => {
                if let Task::Receive(r) = &self.task {
                    if !r.delivered {
                        return Ok(());
                    }
                    if ok && stamp != 0 {
                        let inbox = self
                            .l
                            .folders
                            .lock()
                            .unwrap()
                            .clipboard_root()
                            .map(PathBuf::from);
                        if let (Some(batch), Some(inbox)) = (&r.published, inbox) {
                            // A failed marker write may leave a recoverable file.
                            // It cannot revoke a successful native pasteboard write.
                            let _ = batch.arm(&inbox, stamp);
                        }
                    }
                    if let Some(ticket) = r.ticket.filter(|_| ok) {
                        let mut v = self.l.status.lock().unwrap();
                        if v.id == id && !v.defer_clipboard {
                            v.receipt = Some((ticket, Instant::now()));
                        }
                    }
                    self.l.enqueue(small_record(WRITTEN, id, ok))?;
                    self.clear(if ok { RECEIVED } else { SAVED }, false);
                }
            }
            _ => {}
        }
        if let Task::Send(tx) = &mut self.task {
            tx.fill(&self.l, self.id)?;
        }
        Ok(())
    }
}
pub(super) fn run(lane: Arc<Lane>, rx: mpsc::Receiver<Job>) {
    let mut worker = Worker {
        l: lane,
        id: 0,
        task: Task::Idle,
        pending: None,
    };
    while worker.l.alive.load(Acquire) {
        if worker
            .pending
            .as_ref()
            .is_some_and(|p| p.since.elapsed() >= MOVE_TTL || !worker.l.work_allowed(p.id))
        {
            if let Some(expired) = worker.pending.take() {
                status(&worker.l, expired.id, KEPT);
            }
        }
        let deadline = match &worker.task {
            Task::Idle if worker.pending.is_some() => {
                MOVE_TTL.saturating_sub(worker.pending.as_ref().unwrap().since.elapsed())
            }
            Task::Idle => Duration::from_secs(3600),
            Task::Send(s) if !s.started => Duration::from_secs(300),
            Task::Receive(r) if r.stage.is_none() && !r.delivered => Duration::from_secs(300),
            _ => Duration::from_secs(45),
        };
        match rx.recv_timeout(deadline) {
            Ok(Job::Stop) | Err(RecvTimeoutError::Disconnected) => break,
            Err(RecvTimeoutError::Timeout) => worker.clear(CANCELED, true),
            Ok(job) => {
                if worker.job(job).is_err() {
                    worker.clear(FAILED, true);
                }
            }
        }
    }
}
