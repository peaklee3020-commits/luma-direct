//! Only stable, successful native clipboard publications are disposable.
//! Keep a receipt outside Files, never in a folder the user will paste.
//! Never delete a tree by name or trust paths from a receipt.
use super::{owned::Identity, *};
use ring::digest::{Context as Digest, SHA256};
use std::{
    collections::VecDeque,
    io::{Read, Write},
    sync::{LazyLock, Mutex},
    time::{Duration, Instant, SystemTime, UNIX_EPOCH},
};

type Key = [u8; 32];
const MARKER: &str = ".luma-clipboard-v1";
const MAGIC: &[u8] = b"LDCLIP01";
const GRACE: Duration = Duration::from_secs(30);
const LARGE: u64 = 64 * 1024 * 1024;
const RETRY: Duration = Duration::from_secs(270);

fn key(h: Digest) -> Key {
    h.finish().as_ref().try_into().unwrap()
}

// No file contents, clipboard text or names are stored in the receipt.
fn item_key(relative: &Path, id: &Identity, m: &Metadata) -> Result<Key> {
    let mut h = Digest::new(&SHA256);
    id.record(&mut h);
    if m.is_file() {
        h.update(&m.len().to_le_bytes());
        h.update(
            &m.modified()?
                .duration_since(UNIX_EPOCH)?
                .as_nanos()
                .to_le_bytes(),
        );
    }
    h.update(relative.to_str().context("收件名称无效")?.as_bytes());
    Ok(key(h))
}

fn scope(root: &Path, chain: &[Identity; 4]) -> Key {
    let mut h = Digest::new(&SHA256);
    for id in chain {
        id.record(&mut h);
    }
    h.update(root.as_os_str().as_encoded_bytes());
    key(h)
}

fn directory_ids(inbox: &Path, root: &Path) -> Result<[Identity; 4]> {
    let base = inbox.join("Luma Direct");
    ensure!(root.parent() == Some(base.as_path()), "收件根目录不匹配");
    Ok([
        Identity::directory(inbox)?,
        Identity::directory(&base)?,
        Identity::directory(root)?,
        Identity::directory(&root.join("Files"))?,
    ])
}

pub(in crate::files) struct Batch {
    root: PathBuf,
    chain: [Identity; 4],
    total: u64,
    items: Vec<Key>,
}

impl Batch {
    pub(super) fn new(stage: &Staging) -> Result<Self> {
        let base = stage.root.parent().context("接收目录无效")?;
        Ok(Self {
            root: stage.root.clone(),
            chain: [
                *stage.owner(base.parent().context("接收路径无效")?)?,
                *stage.owner(base)?,
                *stage.owner(&stage.root)?,
                *stage.owner(&stage.temp)?,
            ],
            total: stage.total,
            items: Vec::with_capacity(stage.count),
        })
    }
    pub(super) fn add(&mut self, relative: &Path, id: &Identity, m: &Metadata) -> Result<()> {
        self.items.push(item_key(relative, id, m)?);
        Ok(())
    }
    pub(in crate::files) fn arm(&self, inbox: &Path, stamp: u64) -> Result<()> {
        ensure!(
            stamp != 0 && self.chain == directory_ids(inbox, &self.root)?,
            "收件目录发生变化"
        );
        let mut note = Vec::with_capacity(56 + 32 * self.items.len());
        note.extend_from_slice(MAGIC);
        note.extend_from_slice(&stamp.to_le_bytes());
        note.extend_from_slice(&self.total.to_le_bytes());
        note.extend_from_slice(&scope(&self.root, &self.chain));
        for item in &self.items {
            note.extend_from_slice(item);
        }
        let mut file = OpenOptions::new()
            .write(true)
            .create_new(true)
            .open(self.root.join(MARKER))?;
        let checksum = ring::digest::digest(&SHA256, &note);
        note.extend_from_slice(checksum.as_ref());
        file.write_all(&note)?;
        drop(file);
        *WATCH.lock().unwrap() = Some((inbox.to_path_buf(), stamp));
        Ok(())
    }
}

struct Object {
    path: PathBuf,
    owner: Identity,
    parent: Identity,
    key: Option<Key>,
}

// Missing children can be successful moves. A new, edited or replaced child
// protects the whole batch. Nothing is removed until the walk has finished.
fn collect(
    files: &Path,
    folder: &Object,
    allowed: &mut HashSet<Key>,
    remove: &mut Vec<Object>,
) -> Result<()> {
    for child in fs::read_dir(&folder.path)? {
        let path = child?.path();
        let relative = path.strip_prefix(files)?;
        ensure!(
            relative.components().count() <= MAX_DEPTH as usize,
            "收件层级异常"
        );
        let (owner, m) = Identity::named(&path)?;
        let key = item_key(relative, &owner, &m)?;
        ensure!(allowed.remove(&key), "收件内容已变化");
        let entry = Object {
            path,
            owner,
            parent: folder.owner,
            key: Some(key),
        };
        if m.is_dir() {
            collect(files, &entry, allowed, remove)?;
        }
        remove.push(entry);
    }
    Ok(())
}

#[derive(Clone, Copy)]
struct Check {
    stamp: u64,
    observed: SystemTime,
    later: bool,
}

fn reclaim(inbox: &Path, root: &Path, check: Check) -> Result<bool> {
    let chain = directory_ids(inbox, root)?;
    let note = root.join(MARKER);
    let (receipt, m) = Identity::named(&note)?;
    const LIMIT: usize = 88 + 32 * MAX_ENTRIES;
    ensure!(m.is_file() && m.len() <= LIMIT as u64, "接收记录无效");
    if m.modified()? > check.observed {
        return Ok(false);
    }
    let mut bytes = Vec::new();
    let mut options = OpenOptions::new();
    options.read(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options.custom_flags(libc::O_NOFOLLOW);
    }
    #[cfg(windows)]
    {
        use std::os::windows::fs::OpenOptionsExt;
        options.custom_flags(0x00200000);
    }
    options
        .open(&note)?
        .take(LIMIT as u64 + 1)
        .read_to_end(&mut bytes)?;
    ensure!(
        bytes.len() == m.len() as usize
            && bytes.len() >= 120
            && (bytes.len() - 88).is_multiple_of(32)
            && bytes.starts_with(MAGIC)
            && bytes[24..56] == scope(root, &chain),
        "收件凭据无效"
    );
    let (bytes, checksum) = bytes.split_at(bytes.len() - 32);
    ensure!(
        ring::digest::digest(&SHA256, bytes).as_ref() == checksum,
        "收件凭据不完整"
    );
    let stamp = u64::from_le_bytes(bytes[8..16].try_into()?);
    let total = u64::from_le_bytes(bytes[16..24].try_into()?);
    let files = Object {
        path: root.join("Files"),
        owner: chain[3],
        parent: chain[2],
        key: None,
    };
    if fs::read_dir(&files.path)?.next().is_some() {
        if stamp == 0 || stamp == check.stamp {
            WATCH
                .lock()
                .unwrap()
                .get_or_insert_with(|| (inbox.to_owned(), stamp));
            return Ok(false);
        }
        if total >= LARGE && !check.later {
            return Ok(true);
        }
    }
    let mut allowed: HashSet<Key> = bytes[56..].as_chunks::<32>().0.iter().copied().collect();
    let mut remove = Vec::new();
    collect(&files.path, &files, &mut allowed, &mut remove)?;
    ensure!(directory_ids(inbox, root)? == chain, "收件目录已变化");
    receipt.check(&note)?;
    for entry in remove.iter().chain([&files]) {
        let parent = entry.path.parent().context("收件路径无效")?;
        entry.parent.check(parent)?;
        if let Some(original) = entry.key {
            let m = entry.owner.check(&entry.path)?;
            ensure!(
                item_key(entry.path.strip_prefix(&files.path)?, &entry.owner, &m)? == original,
                "收件内容已更改"
            );
        }
        entry.owner.discard(&entry.path, &entry.parent)?;
    }
    receipt.discard(&note, &chain[2])?;
    chain[2].discard(root, &chain[1])?;
    Ok(false)
}

fn is_batch(name: &std::ffi::OsStr) -> bool {
    name.to_str()
        .and_then(|n| n.strip_prefix("Luma-"))
        .is_some_and(|id| id.len() == 24 && id.bytes().all(|c| c.is_ascii_hexdigit()))
}

fn sweep(inbox: &Path, check: Check) -> Result<bool> {
    let base = inbox.join("Luma Direct");
    directory(inbox)?;
    directory(&base)?;
    let mut retry = false;
    for candidate in fs::read_dir(&base)? {
        let candidate = candidate?;
        let name = candidate.file_name();
        if is_batch(&name) && candidate.file_type()?.is_dir() {
            retry |= reclaim(inbox, &candidate.path(), check).unwrap_or_else(|err| {
                err.downcast_ref::<std::io::Error>()
                    .is_some_and(|e| e.kind() != std::io::ErrorKind::NotFound)
            });
        }
    }
    Ok(retry)
}

// After a session ends, only observe the OS sequence number while one of
// our clipboard batches may still be current. No pasteboard data is read.
static WATCH: Mutex<Option<(PathBuf, u64)>> = Mutex::new(None);

pub(crate) fn resume(inbox: PathBuf) {
    if !local_path(&inbox) {
        return;
    }
    let _ = std::thread::Builder::new()
        .name("luma-cache-check".into())
        .spawn(move || {
            let base = inbox.join("Luma Direct");
            if directory(&inbox).is_err() || directory(&base).is_err() {
                return;
            }
            let Ok(entries) = fs::read_dir(base) else {
                return;
            };
            for entry in entries.flatten() {
                if is_batch(&entry.file_name())
                    && directory(&entry.path()).is_ok()
                    && checked(&entry.path().join(MARKER)).is_ok()
                {
                    WATCH.lock().unwrap().get_or_insert((inbox, 0));
                    break;
                }
            }
        });
}

pub(crate) fn watching() -> bool {
    WATCH.lock().unwrap().is_some()
}

pub(crate) fn idle(stamp: u64) {
    if stamp == 0 {
        return;
    }
    let old = WATCH
        .lock()
        .unwrap()
        .take_if(|(_, current)| *current != stamp);
    if let Some((root, _)) = old {
        observe(&root, stamp);
    }
}

// Preserve the first deadline and coalesce the trailing changes. A new copy
// must not reset the longer grace period for large, already expired batches.
#[derive(Default)]
struct Schedule {
    regular: VecDeque<(Instant, Check)>,
    delayed: VecDeque<(Instant, Check)>,
}
impl Schedule {
    fn push(&mut self, now: Instant, check: Check) {
        let (queue, wait, limit) = if check.later {
            // Keep one delayed observation per grace interval, plus the
            // newest one. Even a continuous stream of copies stays bounded.
            (
                &mut self.delayed,
                RETRY,
                2 + RETRY.as_millis() / GRACE.as_millis(),
            )
        } else {
            (&mut self.regular, GRACE, 2)
        };
        if queue.len() as u128 >= limit {
            queue.pop_back();
        }
        queue.push_back((now + wait, check));
    }
    fn next(&self) -> Option<(Instant, Check)> {
        self.regular
            .front()
            .into_iter()
            .chain(self.delayed.front())
            .min_by_key(|job| job.0)
            .copied()
    }
    fn complete(&mut self, check: Check, retry: bool) {
        if check.later {
            self.delayed.pop_front();
        } else {
            self.regular.pop_front();
            if retry {
                self.push(
                    Instant::now(),
                    Check {
                        later: true,
                        ..check
                    },
                );
            }
        }
    }
}

// One sleeping worker per local root. No disk I/O on clipboard callbacks.
static PENDING: LazyLock<Mutex<HashMap<PathBuf, Schedule>>> =
    LazyLock::new(|| Mutex::new(HashMap::new()));

pub(in crate::files) fn observe(inbox: &Path, stamp: u64) {
    if stamp == 0 {
        return;
    }
    let mut jobs = PENDING.lock().unwrap();
    let root = inbox.to_owned();
    let check = Check {
        stamp,
        observed: SystemTime::now(),
        later: false,
    };
    let schedule = jobs.entry(root.clone()).or_default();
    let start = schedule.next().is_none();
    schedule.push(Instant::now(), check);
    if start
        && std::thread::Builder::new()
            .name("luma-cache".into())
            .spawn({
                let root = root.clone();
                move || run(root)
            })
            .is_err()
    {
        jobs.remove(&root);
    }
}

fn run(root: PathBuf) {
    loop {
        let (due, check) = PENDING.lock().unwrap()[&root].next().unwrap();
        if let Some(wait) = due.checked_duration_since(Instant::now()) {
            std::thread::sleep(wait.min(GRACE));
            continue;
        }
        let retry = sweep(&root, check).unwrap_or(false);
        let mut jobs = PENDING.lock().unwrap();
        let schedule = jobs.get_mut(&root).unwrap();
        schedule.complete(check, retry);
        if schedule.next().is_none() {
            jobs.remove(&root);
            return;
        }
    }
}

#[test]
fn frequent_copies_preserve_both_cleanup_deadlines_and_bound_the_queue() {
    let mut schedule = Schedule::default();
    let start = Instant::now();
    for stamp in 1..=4096 {
        for later in [false, true] {
            let check = Check {
                stamp,
                observed: UNIX_EPOCH,
                later,
            };
            schedule.push(start + Duration::from_millis(stamp), check);
        }
    }
    assert_eq!(schedule.regular.len(), 2);
    assert!(schedule.delayed.len() <= 12);
    for queue in [&schedule.regular, &schedule.delayed] {
        assert_eq!(queue.front().unwrap().1.stamp, 1);
        assert_eq!(queue.back().unwrap().1.stamp, 4096);
    }
    for expected in [1, 4096, 1] {
        let (_, check) = schedule.next().unwrap();
        assert_eq!(check.stamp, expected);
        schedule.complete(check, false);
    }
}

#[cfg(test)]
pub(in crate::files) fn check_now(inbox: &Path, stamp: u64, later: bool) -> bool {
    sweep(
        inbox,
        Check {
            stamp,
            observed: SystemTime::now() + Duration::from_secs(1),
            later,
        },
    )
    .unwrap()
}
