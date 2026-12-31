//! Move only a selection that this machine put on its own clipboard as Cut.
//! The peer can attest a successful native paste. It can never choose a path.
//! Keep recoverable originals, including metadata, by same-volume renames.
use super::*;
use ring::digest::{Context as Digest, SHA256};
use std::io::Read;

#[cfg(windows)]
#[derive(Clone, Copy, PartialEq)]
#[repr(C)]
pub(super) struct Identity {
    volume: u64,
    index: [u8; 16],
}
#[cfg(windows)]
impl Identity {
    pub(super) fn record(&self, h: &mut Digest) {
        h.update(&self.volume.to_le_bytes());
        h.update(&self.index);
    }
}
#[cfg(windows)]
fn identity(path: &Path) -> Result<Identity> {
    use std::os::windows::fs::OpenOptionsExt;
    // READ_ATTRIBUTES, BACKUP_SEMANTICS (for directories), OPEN_REPARSE_POINT.
    let f = OpenOptions::new()
        .access_mode(0x80)
        .custom_flags(0x02200000)
        .open(path)?;
    identity_of(&f)
}
#[cfg(windows)]
pub(super) fn identity_of(f: &File) -> Result<Identity> {
    use std::os::windows::io::AsRawHandle;
    ensure!(!reparse(&f.metadata()?), "不支持重解析点");
    #[link(name = "kernel32")]
    extern "system" {
        fn GetFileInformationByHandleEx(
            file: *mut std::ffi::c_void,
            info: u32,
            data: *mut Identity,
            len: u32,
        ) -> i32;
    }
    let mut result = Identity {
        volume: 0,
        index: [0; 16],
    };
    // SAFETY: f owns the live handle. FileIdInfo is a 64-bit volume serial
    // followed by a FILE_ID_128. The OS writes at most the supplied size.
    let ok = unsafe {
        GetFileInformationByHandleEx(
            f.as_raw_handle(),
            18,
            &mut result,
            std::mem::size_of::<Identity>() as u32,
        )
    };
    ensure!(ok != 0 && result.index != [0; 16], "无法核对文件身份");
    Ok(result)
}

#[cfg(windows)]
pub(super) fn rename_exclusive(src: &Path, dst: &Path) -> Result<()> {
    use std::os::windows::ffi::OsStrExt;
    #[link(name = "kernel32")]
    extern "system" {
        fn MoveFileExW(src: *const u16, dst: *const u16, flags: u32) -> i32;
    }
    let wide = |path: &Path| {
        path.as_os_str()
            .encode_wide()
            .chain([0])
            .collect::<Vec<_>>()
    };
    let src = wide(src);
    let dst = wide(dst);
    // SAFETY: valid, NUL-terminated paths. No REPLACE_EXISTING and no
    // COPY_ALLOWED. A volume boundary must leave the source untouched.
    if unsafe { MoveFileExW(src.as_ptr(), dst.as_ptr(), 0) } == 0 {
        return Err(std::io::Error::last_os_error().into());
    }
    Ok(())
}
#[cfg(target_os = "macos")]
pub(super) fn rename_exclusive(src: &Path, dst: &Path) -> Result<()> {
    use std::{ffi::CString, os::unix::ffi::OsStrExt};
    let from = CString::new(src.as_os_str().as_bytes())?;
    let to = CString::new(dst.as_os_str().as_bytes())?;
    // SAFETY: the two strings remain live throughout this exclusive rename.
    if unsafe { libc::renamex_np(from.as_ptr(), to.as_ptr(), libc::RENAME_EXCL) } != 0 {
        return Err(std::io::Error::last_os_error().into());
    }
    Ok(())
}
#[cfg(not(any(target_os = "macos", windows)))]
fn rename_exclusive(_src: &Path, _dst: &Path) -> Result<()> {
    anyhow::bail!("此平台仅支持复制")
}
impl Source {
    fn verify_here(&self, path: &Path) -> Result<()> {
        self.unchanged(&checked(path)?)?;
        #[cfg(windows)]
        ensure!(self.identity == Some(identity(path)?), "文件身份有变");
        Ok(())
    }
}

impl Manifest {
    pub(in crate::files) fn prepare_move(&mut self, active: &impl Fn() -> bool) -> Result<()> {
        ensure!(!self.overlapping, "不移动重叠选择");
        let mut roots = Vec::new();
        for src in &mut self.sources {
            ensure!(active(), "剪切已取消");
            if src.label.parent == 0 {
                let canonical = fs::canonicalize(&src.path)?;
                ensure!(
                    canonical.parent().is_some()
                        && !roots.iter().any(
                            |p: &PathBuf| p.starts_with(&canonical) || canonical.starts_with(p)
                        ),
                    "不能剪切重叠目录"
                );
                roots.push(canonical);
            }
            #[cfg(windows)]
            {
                src.identity = Some(identity(&src.path)?);
            }
            src.verify_here(&src.path)?;
        }
        Ok(())
    }
    pub(in crate::files) fn record_hash(&mut self, i: usize, hash: &[u8]) {
        self.sources[i].content = hash.try_into().ok();
    }
    fn verify_selection(&self, active: &impl Fn() -> bool) -> Result<()> {
        let mut children = vec![0; self.sources.len() + 1];
        for item in &self.sources {
            children[item.label.parent as usize] += 1;
        }
        let mut buffer = vec![0u8; 128 * 1024];
        for (i, src) in self.sources.iter().enumerate() {
            ensure!(active(), "剪切已取消");
            src.verify_here(&src.path)?;
            if let Some(mut file) = self.open(i)? {
                let mut sum = Digest::new(&SHA256);
                loop {
                    ensure!(active(), "剪切已取消");
                    let n = file.read(&mut buffer)?;
                    if n == 0 {
                        break;
                    }
                    sum.update(&buffer[..n]);
                }
                self.verify(i, &file)?;
                ensure!(
                    sum.finish().as_ref() == src.content.context("缺少传输摘要")?,
                    "源文件内容已变化"
                );
            } else {
                // Check membership too, even when a directory timestamp is
                // coarse or was deliberately preserved by another application.
                let mut count = 0;
                for entry in fs::read_dir(&src.path)? {
                    entry?;
                    count += 1;
                    ensure!(count <= children[i + 1], "目录新增项目");
                }
                ensure!(count == children[i + 1], "目录内容已变化");
            }
        }
        for item in &self.sources {
            item.verify_here(&item.path)?;
        }
        Ok(())
    }
    pub(in crate::files) fn retain_move(
        &self,
        downloads: &Path,
        active: &impl Fn() -> bool,
    ) -> Result<()> {
        self.verify_selection(active)?;
        ensure!(active() && local_path(downloads), "没有可用的本地恢复目录");
        let base = downloads.join("Luma Direct");
        let recovery = base.join("剪切备份");
        let roots: Vec<_> = self
            .sources
            .iter()
            .filter(|s| s.label.parent == 0)
            .collect();
        // Do not move a folder into itself, or re-home our recovery archive.
        ensure!(
            !roots.is_empty()
                && roots
                    .iter()
                    .all(|s| !downloads.starts_with(&s.path) && !s.path.starts_with(&recovery)),
            "不支持此位置"
        );
        ensure_dir(downloads)?;
        ensure_dir(&base)?;
        ensure_dir(&recovery)?;
        let canonical = fs::canonicalize(&recovery)?;
        for s in &roots {
            let p = fs::canonicalize(&s.path)?;
            ensure!(
                !canonical.starts_with(&p) && !p.starts_with(&canonical),
                "目录交叠"
            );
            #[cfg(unix)]
            {
                use std::os::unix::fs::MetadataExt;
                ensure!(
                    s.fingerprint.dev() == checked(&recovery)?.dev(),
                    "跨磁盘时保留原件"
                );
            }
        }
        let saved = recovery.join(format!(
            "Move-{:08x}{:08x}{:08x}",
            token()?,
            token()?,
            token()?
        ));
        private_dir(&saved)?;
        let mut renamed = Vec::new();
        let result = (|| -> Result<()> {
            for item in &roots {
                ensure!(active(), "剪切已取消");
                directory(downloads)?;
                directory(&base)?;
                directory(&recovery)?;
                directory(&saved)?;
                let dest = saved.join(&item.label.name);
                item.verify_here(&item.path)?;
                rename_exclusive(&item.path, &dest)?;
                renamed.push((*item, dest));
                item.verify_here(&renamed.last().unwrap().1)?;
            }
            ensure!(active(), "剪切已取消");
            Ok(())
        })();
        if result.is_err() {
            // Never overwrite a replacement. Roll back previously renamed
            // siblings when possible. The recovery folder is never erased.
            for (item, dst) in renamed.iter().rev() {
                if item.verify_here(dst).is_ok() {
                    let _ = rename_exclusive(dst, &item.path);
                }
            }
        }
        result
    }
}
