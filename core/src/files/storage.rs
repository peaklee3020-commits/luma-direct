//! The peer can only refer to a directory previously created in this transfer
//! and a single, portable name. Neither a source path nor a target path crosses
//! the network. Source identities are checked again when the user accepts.
pub(super) mod cache;
mod owned;
mod retention;
use anyhow::{ensure, Context, Result};
use ring::rand::{SecureRandom, SystemRandom};
use std::{
    collections::{HashMap, HashSet},
    fs::{self, File, Metadata, OpenOptions},
    path::{Path, PathBuf},
};
pub(super) const MAX_ENTRIES: usize = 4096;
pub(super) const MAX_BYTES: u64 = 8 * 1024 * 1024 * 1024;
pub(super) const MAX_NAMES: usize = 1024 * 1024;
const MAX_DEPTH: u32 = 32;
const MAX_PATH_BYTES: usize = 2048;
const FREE_RESERVE: u64 = 128 * 1024 * 1024;
pub(super) fn valid_leaf(name: &str) -> bool {
    if name.is_empty()
        || name.len() > 255
        || name.ends_with(['.', ' '])
        || name.chars().any(|c| {
            c.is_control()
                || matches!(c,'/'|'\\'|':'|'"'|'<'|'>'|'|'|'?'|'*'
           |'\u{202a}'..='\u{202e}'|'\u{2066}'..='\u{2069}'|'\u{200e}'|'\u{200f}')
        })
    {
        return false;
    }
    let stem = name
        .split('.')
        .next()
        .unwrap_or_default()
        .trim_end()
        .to_ascii_uppercase();
    if matches!(
        stem.as_str(),
        "CON" | "AUX" | "PRN" | "NUL" | "CONIN$" | "CONOUT$" | "CLOCK$"
    ) {
        return false;
    }
    !stem
        .strip_prefix("COM")
        .or_else(|| stem.strip_prefix("LPT"))
        .is_some_and(|n| {
            matches!(
                n,
                "0" | "1" | "2" | "3" | "4" | "5" | "6" | "7" | "8" | "9" | "¹" | "²" | "³"
            )
        })
}

#[cfg(windows)]
fn reparse(meta: &Metadata) -> bool {
    use std::os::windows::fs::MetadataExt;
    meta.file_attributes() & 0x400 != 0
}
#[cfg(unix)]
fn reparse(meta: &Metadata) -> bool {
    meta.is_symlink()
}
pub(super) fn local_path(path: &Path) -> bool {
    let local = path.is_absolute()
        && !path
            .components()
            .any(|c| matches!(c, std::path::Component::ParentDir));
    #[cfg(windows)]
    {
        use std::path::{Component, Prefix};
        local
            && matches!(path.components().next(),Some(Component::Prefix(p)) if matches!(p.kind(),Prefix::Disk(_)))
    }
    #[cfg(not(windows))]
    {
        local
    }
}
fn checked(path: &Path) -> Result<Metadata> {
    let m = fs::symlink_metadata(path)?;
    ensure!(
        !reparse(&m) && (m.is_file() || m.is_dir()),
        "不支持链接或特殊文件"
    );
    Ok(m)
}
fn directory(path: &Path) -> Result<()> {
    ensure!(checked(path)?.is_dir(), "目录不可用");
    Ok(())
}
fn private_dir(path: &Path) -> Result<()> {
    let b = &mut fs::DirBuilder::new();
    #[cfg(unix)]
    {
        use std::os::unix::fs::DirBuilderExt;
        b.mode(0o700);
    }
    b.create(path)?;
    Ok(())
}
fn ensure_dir(path: &Path) -> Result<()> {
    match fs::symlink_metadata(path) {
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => private_dir(path)?,
        other => {
            other?;
        }
    }
    directory(path)
}
#[cfg(unix)]
fn free_bytes(path: &Path) -> Result<u64> {
    use std::{ffi::CString, mem::MaybeUninit, os::unix::ffi::OsStrExt};
    let name = CString::new(path.as_os_str().as_bytes())?;
    let mut buf = MaybeUninit::<libc::statvfs>::uninit();
    // SAFETY: statvfs initializes this platform's full struct on success.
    let info = unsafe {
        if libc::statvfs(name.as_ptr(), buf.as_mut_ptr()) != 0 {
            return Err(std::io::Error::last_os_error().into());
        }
        buf.assume_init()
    };
    #[allow(clippy::unnecessary_cast)]
    Ok((info.f_bavail as u64).saturating_mul(info.f_frsize as u64))
}
#[cfg(windows)]
fn free_bytes(path: &Path) -> Result<u64> {
    use std::{os::windows::ffi::OsStrExt, ptr::null_mut};
    #[link(name = "kernel32")]
    extern "system" {
        fn GetDiskFreeSpaceExW(
            name: *const u16,
            free: *mut u64,
            total: *mut u64,
            actual: *mut u64,
        ) -> i32;
    }
    let wide: Vec<u16> = path.as_os_str().encode_wide().chain([0]).collect();
    let mut free = 0;
    // SAFETY: the UTF-16 name and the result slot remain valid for the call.
    let ok = unsafe { GetDiskFreeSpaceExW(wide.as_ptr(), &mut free, null_mut(), null_mut()) };
    ensure!(ok != 0, "无法查询可用空间");
    Ok(free)
}

pub(super) fn token() -> Result<u32> {
    let mut b = [0; 4];
    SystemRandom::new()
        .fill(&mut b)
        .map_err(|_| anyhow::anyhow!("无法创建传输标识"))?;
    Ok(u32::from_le_bytes(b))
}
pub(super) struct Entry {
    pub parent: u32, // 0 for the transfer root, then one-based directory indices
    pub name: String,
    pub is_dir: bool,
    pub size: u64,
}
struct Source {
    path: PathBuf,
    label: Entry,
    fingerprint: Metadata,
    content: Option<[u8; 32]>,
    #[cfg(windows)]
    identity: Option<retention::Identity>,
}
impl Source {
    fn unchanged(&self, meta: &Metadata) -> Result<()> {
        let old = &self.fingerprint;
        ensure!(
            !reparse(meta)
                && meta.is_file() == old.is_file()
                && meta.len() == old.len()
                && meta.modified()? == old.modified()?,
            "源文件已变更"
        );
        #[cfg(unix)]
        {
            use std::os::unix::fs::MetadataExt;
            ensure!(
                old.ino() == meta.ino() && old.dev() == meta.dev(),
                "源文件被替换"
            );
        }
        Ok(())
    }
}
#[derive(Default)]
pub(super) struct Manifest {
    sources: Vec<Source>,
    pub total: u64,
    chars: usize,
    names: HashSet<(u32, String)>,
    overlapping: bool,
}
impl Manifest {
    pub fn scan(paths: Vec<PathBuf>, active: &impl Fn() -> bool) -> Result<Self> {
        ensure!(
            !paths.is_empty() && paths.len() <= MAX_ENTRIES,
            "文件数量无效"
        );
        let mut tree = Self::default();
        // Shell selections can name a folder as well as its descendants.
        // Compare whole path components, independent of enumeration order.
        // Different sources with equal leaf names remain distinct.
        let selected: HashSet<_> = paths.iter().map(PathBuf::as_path).collect();
        let mut seen = HashSet::new();
        for path in &paths {
            ensure!(local_path(path), "仅支持本地文件");
            if !seen.insert(path.as_path())
                || path.ancestors().skip(1).any(|p| selected.contains(p))
            {
                tree.overlapping = true;
                continue;
            }
            tree.visit(path.clone(), 0, 1, active)?;
        }
        Ok(tree)
    }
    pub fn count(&self) -> usize {
        self.sources.len()
    }
    pub fn entry(&self, index: usize) -> &Entry {
        &self.sources[index].label
    }
    fn visit(
        &mut self,
        path: PathBuf,
        parent: u32,
        depth: u32,
        active: &impl Fn() -> bool,
    ) -> Result<()> {
        ensure!(active(), "取消传输");
        ensure!(
            depth <= MAX_DEPTH && self.count() < MAX_ENTRIES,
            "文件过多或层级过深"
        );
        let name = path
            .file_name()
            .and_then(|s| s.to_str())
            .context("不支持该名称")?;
        ensure!(
            valid_leaf(name) && path.as_os_str().len() <= MAX_PATH_BYTES,
            "不支持该名称"
        );
        let mut label = name.to_owned();
        // Files selected from different folders may have the same name.
        let mut counter = 1;
        while !self.names.insert((parent, label.to_lowercase())) {
            counter += 1;
            label = match name.rsplit_once('.') {
                Some((prefix, ext)) if !prefix.is_empty() => format!("{prefix} ({counter}).{ext}"),
                _ => format!("{name} ({counter})"),
            };
            ensure!(valid_leaf(&label), "重名文件过长");
        }
        let meta = checked(&path)?;
        let dir = meta.is_dir();
        let n = if dir { 0 } else { meta.len() };
        ensure!(n <= MAX_BYTES - self.total, "超出文件传输上限");
        self.total += n;
        self.chars += label.len();
        ensure!(self.chars <= MAX_NAMES, "文件名总长度超限");
        self.sources.push(Source {
            path: path.clone(),
            fingerprint: meta,
            content: None,
            #[cfg(windows)]
            identity: None,
            label: Entry {
                parent,
                name: label,
                is_dir: dir,
                size: n,
            },
        });
        if dir {
            let id = self.count() as u32;
            // Do not collect an entire untrusted directory listing in memory.
            for child in fs::read_dir(path)? {
                self.visit(child?.path(), id, depth + 1, active)?;
            }
        }
        Ok(())
    }
    pub fn open(&self, index: usize) -> Result<Option<File>> {
        let src = &self.sources[index];
        let mut parent = src.label.parent;
        while parent != 0 {
            let d = &self.sources[parent as usize - 1];
            d.unchanged(&checked(&d.path)?)?;
            parent = d.label.parent;
        }
        src.unchanged(&checked(&src.path)?)?;
        if src.label.is_dir {
            return Ok(None);
        }
        let mut opts = OpenOptions::new();
        opts.read(true);
        #[cfg(unix)]
        {
            use std::os::unix::fs::OpenOptionsExt;
            opts.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
        }
        #[cfg(windows)]
        {
            use std::os::windows::fs::OpenOptionsExt;
            opts.custom_flags(0x00200000); // FILE_FLAG_OPEN_REPARSE_POINT
        }
        let f = opts.open(&src.path)?;
        src.unchanged(&f.metadata()?)?;
        Ok(Some(f))
    }
    pub fn verify(&self, index: usize, f: &File) -> Result<()> {
        self.sources[index].unchanged(&f.metadata()?)
    }
}

struct Created {
    path: PathBuf,
    dir: bool,
    depth: u32,
    size: u64,
}
pub(super) struct Staging {
    root: PathBuf,
    temp: PathBuf,
    owned: HashMap<PathBuf, owned::Identity>,
    entries: Vec<Created>,
    top: Vec<String>,
    total: u64,
    count: usize,
    chars: usize,
    declared: u64,
    committed: bool,
}
impl Staging {
    pub fn new(downloads: &Path, count: usize, total: u64) -> Result<Self> {
        ensure!(
            (1..=MAX_ENTRIES).contains(&count) && total <= MAX_BYTES && local_path(downloads),
            "接收参数无效"
        );
        ensure_dir(downloads)?;
        let mut owned = HashMap::new();
        owned.insert(downloads.to_owned(), owned::Identity::directory(downloads)?);
        let base = downloads.join("Luma Direct");
        ensure_dir(&base)?;
        owned.insert(base.clone(), owned::Identity::directory(&base)?);
        ensure!(
            free_bytes(&base)? >= total + FREE_RESERVE,
            "磁盘可用空间不足"
        );
        let root = base.join(format!(
            "Luma-{:08x}{:08x}{:08x}",
            token()?,
            token()?,
            token()?
        ));
        private_dir(&root)?;
        owned.insert(root.clone(), owned::Identity::directory(&root)?);
        let temp = root.join(".incoming");
        let mut stage = Self {
            root,
            temp,
            owned,
            entries: Vec::new(),
            top: vec![],
            total,
            count,
            chars: 0,
            declared: 0,
            committed: false,
        };
        private_dir(&stage.temp)?;
        stage
            .owned
            .insert(stage.temp.clone(), owned::Identity::directory(&stage.temp)?);
        Ok(stage)
    }
    fn owner(&self, path: &Path) -> Result<&owned::Identity> {
        self.owned.get(path).context("未知的接收项目")
    }
    fn check_parents(&self, parent: &Path) -> Result<()> {
        let downloads = self.root.ancestors().nth(2).context("接收路径无效")?;
        let mut path = downloads.to_path_buf();
        self.owner(&path)?.check(&path)?;
        for part in parent.strip_prefix(downloads)? {
            path.push(part);
            self.owner(&path)?.check(&path)?;
        }
        Ok(())
    }
    pub fn create(&mut self, e: Entry) -> Result<Option<File>> {
        ensure!(
            self.entries.len() < self.count
                && valid_leaf(&e.name)
                && !(e.is_dir && e.size != 0)
                && e.size <= self.total - self.declared,
            "接收文件信息无效"
        );
        self.chars += e.name.len();
        ensure!(self.chars <= MAX_NAMES, "文件名总长度超限");
        let (parent, depth) = if e.parent == 0 {
            (&self.temp, 1)
        } else {
            let p = self
                .entries
                .get(e.parent as usize - 1)
                .filter(|c| c.dir)
                .context("目标父目录无效")?;
            (&p.path, p.depth + 1)
        };
        ensure!(
            depth <= MAX_DEPTH && parent.as_os_str().len() + 1 + e.name.len() <= MAX_PATH_BYTES,
            "目录层级或路径长度超限"
        );
        self.check_parents(parent)?;
        let path = parent.join(&e.name);
        let opened = if e.is_dir {
            private_dir(&path)?;
            None
        } else {
            let mut b = OpenOptions::new();
            b.create_new(true).write(true);
            #[cfg(unix)]
            {
                use std::os::unix::fs::OpenOptionsExt;
                b.mode(0o600).custom_flags(libc::O_NOFOLLOW);
            }
            #[cfg(windows)]
            {
                use std::os::windows::fs::OpenOptionsExt;
                b.access_mode(0x40000080); // GENERIC_WRITE | FILE_READ_ATTRIBUTES
            }
            Some(b.open(&path)?)
        };
        let owner = match &opened {
            Some(f) => owned::Identity::created(&path, f)?,
            None => owned::Identity::directory(&path)?,
        };
        self.check_parents(parent)?;
        self.owned.insert(path.clone(), owner);
        self.entries.push(Created {
            path,
            dir: e.is_dir,
            depth,
            size: e.size,
        });
        if e.parent == 0 {
            self.top.push(e.name);
        }
        self.declared += e.size;
        Ok(opened)
    }
    fn verify_tree(&self, at: &Path, mut batch: Option<&mut cache::Batch>) -> Result<()> {
        self.check_parents(&self.root)?;
        self.owner(&self.temp)?.check(at)?;
        // Count names as well as checking every recorded identity. An extra
        // child of a copied directory would otherwise reach the clipboard.
        let mut remaining = self.entries.len();
        let mut count = |dir: &Path| -> Result<()> {
            for item in fs::read_dir(dir)? {
                item?;
                remaining = remaining.checked_sub(1).context("接收目录新增项目")?;
            }
            Ok(())
        };
        count(at)?;
        for e in &self.entries {
            let path = at.join(e.path.strip_prefix(&self.temp)?);
            let identity = self.owner(&e.path)?;
            let m = identity.check(&path)?;
            if let Some(record) = &mut batch {
                record.add(path.strip_prefix(at)?, identity, &m)?;
            }
            if e.dir {
                count(&path)?;
            } else {
                ensure!(m.len() == e.size, "接收文件长度已变化");
            }
        }
        ensure!(remaining == 0, "接收项目缺失");
        Ok(())
    }
    #[cfg(test)]
    fn commit(self) -> Result<Vec<PathBuf>> {
        self.publish().map(|(paths, _)| paths)
    }
    pub fn publish(mut self) -> Result<(Vec<PathBuf>, cache::Batch)> {
        ensure!(
            self.declared == self.total && self.entries.len() == self.count && !self.top.is_empty(),
            "传输未完成"
        );
        self.verify_tree(&self.temp, None)?;
        let dest = self.root.join("Files");
        ensure!(
            fs::symlink_metadata(&dest).is_err_and(|e| e.kind() == std::io::ErrorKind::NotFound),
            "目标目录已存在"
        );
        #[cfg(any(target_os = "macos", windows))]
        retention::rename_exclusive(&self.temp, &dest)?;
        #[cfg(not(any(target_os = "macos", windows)))]
        fs::rename(&self.temp, &dest)?;
        self.committed = true;
        let mut batch = cache::Batch::new(&self)?;
        self.verify_tree(&dest, Some(&mut batch))?;
        Ok((self.top.iter().map(|s| dest.join(s)).collect(), batch))
    }
    fn discard(&self, path: &Path) -> Result<()> {
        let parent = path.parent().context("接收目录无效")?;
        self.check_parents(parent)?;
        self.owner(path)?.discard(path, self.owner(parent)?)
    }
}
impl Drop for Staging {
    fn drop(&mut self) {
        if self.committed || self.check_parents(&self.root).is_err() {
            return;
        }
        // Never recursively remove a path that another application could
        // have populated while the download was in progress.
        for e in self.entries.iter().rev() {
            let _ = self.discard(&e.path);
        }
        let _ = self.discard(&self.temp);
        let _ = self.discard(&self.root);
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn filenames_must_be_single_portable_components() {
        for name in [
            "..",
            ".",
            "",
            "../a",
            "A/B",
            "a\\b",
            "file:secret",
            "\\\\server\\x",
            "/dev/null",
            "C:\\temp",
            "CON",
            "Aux.txt",
            "NUL.",
            "PRN.txt",
            "CoM9.csv",
            "lpt1",
            "com¹",
            "A\nb",
            "one ",
            "a\0b",
            "A.",
            "a<2",
            "foo?bar",
            "a|b",
            "report\u{202e}gnp.exe",
            "CONIN$",
            "CONOUT$",
        ] {
            assert!(!valid_leaf(name), "unexpectedly accepted {name:?}");
        }
        assert!(!valid_leaf(&"a".repeat(256)));
        for name in [
            "文档 1",
            "file 2.txt",
            "zero",
            "abc.def.xyz",
            ".env",
            "x😀",
            "comfort",
            "a & b",
            "a+b",
            "Résumé.pdf",
        ] {
            assert!(valid_leaf(name), "rejected {name:?}");
        }
    }
}

#[cfg(test)]
mod io_tests {
    use super::*;
    struct Temp(PathBuf);
    impl Temp {
        fn new() -> Self {
            let p = std::env::temp_dir().join(format!("ld-files-fixture-{:08x}", token().unwrap()));
            private_dir(&p).unwrap();
            Self(p)
        }
    }
    impl Drop for Temp {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }
    fn label(name: &str, dir: bool, parent: u32) -> Entry {
        Entry {
            name: name.into(),
            parent,
            is_dir: dir,
            size: 0,
        }
    }

    fn publish_folder(inbox: &Path, revision: u64) -> PathBuf {
        use std::io::Write;
        let mut stage = Staging::new(inbox, 3, 6).unwrap();
        stage.create(label("报告", true, 0)).unwrap();
        stage.create(label("空目录", true, 1)).unwrap();
        let mut data = label("原件.txt", false, 1);
        data.size = 6;
        stage
            .create(data)
            .unwrap()
            .unwrap()
            .write_all(b"before")
            .unwrap();
        let (paths, receipt) = stage.publish().unwrap();
        if revision != 0 {
            receipt.arm(inbox, revision).unwrap();
        }
        paths[0].clone()
    }

    #[test]
    fn clipboard_cleanup_requires_an_expired_receipt_and_keeps_backups_and_destinations() {
        let temp = Temp::new();
        let stale = publish_folder(&temp.0, 11);
        let saved = publish_folder(&temp.0, 0);
        let archive = temp.0.join("Luma Direct").join("剪切备份");
        private_dir(&archive).unwrap();
        let target = temp.0.join("粘贴目标");
        fs::copy(stale.join("原件.txt"), &target).unwrap();
        assert!(!cache::check_now(&temp.0, 11, true));
        assert!(stale.exists());
        let active = publish_folder(&temp.0, 12);
        assert!(!cache::check_now(&temp.0, 12, false));
        assert!(!stale.ancestors().nth(2).unwrap().exists());
        assert_eq!(fs::read(&target).unwrap(), b"before");
        assert!(active.join("原件.txt").exists() && archive.exists() && saved.exists());
        let moved = temp.0.join("移动目标");
        fs::rename(&active, &moved).unwrap();
        cache::check_now(&temp.0, 12, false);
        assert!(!active.ancestors().nth(2).unwrap().exists());
        assert_eq!(fs::read(moved.join("原件.txt")).unwrap(), b"before");
    }

    #[test]
    fn clipboard_cleanup_defers_large_transfers_and_rejects_incomplete_markers() {
        use std::io::Write;
        let temp = Temp::new();
        let bytes = 64 * 1024 * 1024;
        let mut stage = Staging::new(&temp.0, 1, bytes).unwrap();
        let mut file = label("large", false, 0);
        file.size = bytes;
        stage.create(file).unwrap().unwrap().set_len(bytes).unwrap();
        let (paths, receipt) = stage.publish().unwrap();
        receipt.arm(&temp.0, 1).unwrap();
        let other = publish_folder(&temp.0, 2);
        let note = other.ancestors().nth(2).unwrap().join(".luma-clipboard-v1");
        // Corrupt the stable revision. A batch with a broken receipt must stay.
        let mut data = fs::read(&note).unwrap();
        data[8] ^= 1;
        File::create(note).unwrap().write_all(&data).unwrap();
        assert!(cache::check_now(&temp.0, 3, false));
        assert!(paths[0].exists());
        assert!(!cache::check_now(&temp.0, 3, true));
        assert!(!paths[0].exists());
        assert!(other.exists());
    }

    #[test]
    fn clipboard_cleanup_ignores_edits_replacements_additions_and_foreign_receipts() {
        let temp = Temp::new();
        let changed = publish_folder(&temp.0, 1);
        let added = publish_folder(&temp.0, 2);
        let replaced = publish_folder(&temp.0, 3);
        let foreign = publish_folder(&temp.0, 0);
        fs::write(changed.join("原件.txt"), b"editing").unwrap();
        fs::write(added.join("extra"), b"user").unwrap();
        let file = replaced.join("原件.txt");
        fs::rename(&file, temp.0.join("original")).unwrap();
        fs::write(&file, b"newest").unwrap();
        let from = changed.ancestors().nth(2).unwrap();
        let to = foreign.ancestors().nth(2).unwrap();
        fs::copy(
            from.join(".luma-clipboard-v1"),
            to.join(".luma-clipboard-v1"),
        )
        .unwrap();
        cache::check_now(&temp.0, 10, true);
        assert_eq!(fs::read(changed.join("原件.txt")).unwrap(), b"editing");
        assert_eq!(fs::read(file).unwrap(), b"newest");
        assert_eq!(fs::read(added.join("extra")).unwrap(), b"user");
        assert!(added.join("原件.txt").exists() && foreign.join("原件.txt").exists());
    }

    #[cfg(unix)]
    #[test]
    fn clipboard_cleanup_never_follows_a_substituted_directory() {
        let temp = Temp::new();
        let item = publish_folder(&temp.0, 8);
        let moved = temp.0.join("moved");
        fs::rename(&item, &moved).unwrap();
        std::os::unix::fs::symlink(&moved, &item).unwrap();
        cache::check_now(&temp.0, 9, true);
        assert_eq!(fs::read(moved.join("原件.txt")).unwrap(), b"before");
        assert!(item.is_symlink());
    }
    #[test]
    fn canceled_receive_erases_only_its_own_entries_and_preserves_previous_transfers() {
        let root = Temp::new();
        let mut good = Staging::new(&root.0, 2, 0).unwrap();
        good.create(label("文件夹", true, 0)).unwrap();
        good.create(label("空文件", false, 1)).unwrap();
        let paths = good.commit().unwrap();
        assert_eq!(paths.len(), 1);
        assert!(paths[0].join("空文件").is_file());
        let mut next = Staging::new(&root.0, 3, 0).unwrap();
        let temp = next.root.clone();
        assert!(next.create(label("C:\\example", false, 0)).is_err());
        assert!(next.create(label("escape", false, 1)).is_err());
        next.create(label("文件夹", true, 0)).unwrap();
        next.create(label("空文件", false, 1)).unwrap();
        assert!(next.create(label("空文件", false, 1)).is_err());
        assert!(next.create(label("inner", false, 2)).is_err());
        assert!(next.commit().is_err());
        assert!(!temp.exists());
        assert!(paths[0].join("空文件").is_file());
    }
    #[test]
    fn replaced_same_kind_items_are_neither_published_nor_erased() {
        for commit in [false, true] {
            for dir in [false, true] {
                let root = Temp::new();
                let mut stage = Staging::new(&root.0, 2, 0).unwrap();
                stage.create(label("item", dir, 0)).unwrap();
                stage.create(label("ours", false, 0)).unwrap();
                let item = stage.temp.join("item");
                let ours = stage.temp.join("ours");
                fs::rename(&item, root.0.join("previous")).unwrap();
                if dir {
                    private_dir(&item).unwrap();
                } else {
                    fs::write(&item, b"").unwrap();
                }
                if commit {
                    assert!(stage.commit().is_err());
                } else {
                    drop(stage);
                }
                assert!(item.exists());
                assert!(!ours.exists());
            }
        }
    }
    #[test]
    fn overlapping_clipboard_items_are_copied_once_but_never_moved() {
        let root = Temp::new();
        let folder = root.0.join("report");
        private_dir(&folder).unwrap();
        let child = folder.join("one.txt");
        let adjacent = root.0.join("report.2");
        fs::write(&child, b"one").unwrap();
        fs::write(&adjacent, b"two").unwrap();
        for selection in [
            vec![&folder, &child, &adjacent],
            vec![&child, &folder, &adjacent],
            vec![&folder, &folder, &adjacent],
        ] {
            let mut tree =
                Manifest::scan(selection.into_iter().cloned().collect(), &|| true).unwrap();
            assert_eq!(tree.count(), 3);
            assert_eq!(tree.total, 6);
            assert_eq!(tree.entry(0).name, "report");
            assert_eq!(tree.entry(1).parent, 1);
            assert_eq!(tree.entry(2).name, "report.2");
            assert!(tree.prepare_move(&|| true).is_err());
        }
    }

    #[test]
    fn staging_accepts_completed_writes_and_discards_owned_partial_data() {
        use std::io::Write;
        let root = Temp::new();
        let payload = "文件内容".as_bytes();
        for complete in [false, true] {
            let mut stage = Staging::new(&root.0, 2, payload.len() as u64).unwrap();
            let workspace = stage.root.clone();
            stage.create(label("folder", true, 0)).unwrap();
            let mut entry = label("data", false, 1);
            entry.size = payload.len() as u64;
            let mut file = stage.create(entry).unwrap().unwrap();
            file.write_all(if complete { payload } else { &payload[..1] })
                .unwrap();
            file.sync_data().unwrap();
            drop(file);
            if complete {
                let paths = stage.commit().unwrap();
                assert_eq!(fs::read(paths[0].join("data")).unwrap(), payload);
            } else {
                drop(stage);
                assert!(!workspace.exists());
            }
        }
    }
    #[test]
    fn exchanged_parents_stop_new_writes_and_protect_unrelated_entries() {
        for level in 0..4 {
            let root = Temp::new();
            let mut stage = Staging::new(&root.0, 3, 0).unwrap();
            stage.create(label("folder", true, 0)).unwrap();
            stage.create(label("item", false, 1)).unwrap();
            let folder = stage.temp.join("folder");
            let parent = folder.ancestors().nth(level).unwrap();
            fs::rename(parent, root.0.join("previous")).unwrap();
            fs::create_dir_all(&folder).unwrap();
            fs::write(folder.join("item"), b"unrelated").unwrap();
            assert!(stage.create(label("another", false, 1)).is_err());
            drop(stage);
            assert!(!folder.join("another").exists());
            assert_eq!(fs::read(folder.join("item")).unwrap(), b"unrelated");
        }
    }
    #[test]
    fn unexpected_nested_data_and_preexisting_destination_are_not_published() {
        for preexisting in [false, true] {
            let root = Temp::new();
            let mut stage = Staging::new(&root.0, 1, 0).unwrap();
            stage.create(label("folder", true, 0)).unwrap();
            let foreign = if preexisting {
                let dest = stage.root.join("Files");
                private_dir(&dest).unwrap();
                dest
            } else {
                let extra = stage.temp.join("folder").join("unrelated");
                fs::write(&extra, b"unrelated").unwrap();
                extra
            };
            assert!(stage.commit().is_err());
            assert!(foreign.exists());
        }
    }
    #[test]
    fn collection_names_are_distinct_and_source_must_not_change() {
        let root = Temp::new();
        let a = root.0.join("a");
        let b = root.0.join("b");
        private_dir(&a).unwrap();
        private_dir(&b).unwrap();
        let x = a.join("image.png");
        let y = b.join("image.png");
        fs::write(&x, b"aaa").unwrap();
        fs::write(&y, b"bbb").unwrap();
        let manifest = Manifest::scan(vec![x.clone(), y.clone()], &|| true).unwrap();
        assert_eq!(manifest.entry(0).name, "image.png");
        assert_eq!(manifest.entry(1).name, "image (2).png");
        assert_eq!(manifest.count(), 2);
        assert_eq!(manifest.total, 6);
        let file = manifest.open(0).unwrap().unwrap();
        manifest.verify(0, &file).unwrap();
        fs::write(&y, b"new file, new bytes").unwrap();
        assert!(manifest.open(1).is_err());
        assert!(Manifest::scan(vec![root.0.clone()], &|| false).is_err());
        assert!(Staging::new(&root.0, MAX_ENTRIES + 1, 0).is_err());
        assert!(Staging::new(&root.0, 2, MAX_BYTES + 1).is_err());
    }
    #[cfg(unix)]
    #[test]
    fn a_replaced_inbox_cannot_redirect_writes_or_cleanup() {
        use std::os::unix::fs::symlink;
        let downloads = Temp::new();
        let other = Temp::new();
        let mut r = Staging::new(&downloads.0, 2, 0).unwrap();
        r.create(label("kept", false, 0)).unwrap();
        let base = r.root.parent().unwrap();
        let foreign = other.0.join(r.temp.strip_prefix(base).unwrap());
        fs::create_dir_all(&foreign).unwrap();
        fs::write(foreign.join("kept"), b"private").unwrap();
        fs::rename(base, downloads.0.join("previous")).unwrap();
        symlink(&other.0, base).unwrap();
        assert!(r.create(label("outside", false, 0)).is_err());
        drop(r);
        assert!(!foreign.join("outside").exists());
        assert_eq!(fs::read(foreign.join("kept")).unwrap(), b"private");
    }
    #[cfg(unix)]
    #[test]
    fn no_symlinks_even_when_source_or_destination_is_replaced() {
        use std::os::unix::fs::symlink;
        let root = Temp::new();
        let a = root.0.join("a");
        let b = root.0.join("b");
        fs::write(&a, b"content").unwrap();
        fs::write(&b, b"private").unwrap();
        let manifest = Manifest::scan(vec![a.clone()], &|| true).unwrap();
        fs::remove_file(&a).unwrap();
        symlink(&b, &a).unwrap();
        assert!(manifest.open(0).is_err());
        assert!(Manifest::scan(vec![root.0.clone()], &|| true).is_err());
        let mut r = Staging::new(&root.0, 2, 0).unwrap();
        r.create(label("drop", true, 0)).unwrap();
        let path = r.temp.join("drop");
        fs::remove_dir(&path).unwrap();
        symlink(&root.0, &path).unwrap();
        assert!(r.create(label("outside", false, 1)).is_err());
        assert!(!root.0.join("outside").exists());
        drop(r);
        assert_eq!(fs::read(&b).unwrap(), b"private");
    }
}
