//! A staging name alone never authorizes publication or cleanup. Record each
//! object's identity, including the containing directories, when it is created.
use super::*;

#[derive(Clone, Copy, PartialEq)]
pub(super) struct Identity {
    dir: bool,
    #[cfg(unix)]
    id: (u64, u64, Option<std::time::SystemTime>),
    #[cfg(windows)]
    id: retention::Identity,
}

impl Identity {
    #[cfg(unix)]
    fn from_metadata(m: &Metadata) -> Self {
        use std::os::unix::fs::MetadataExt;
        Self {
            dir: m.is_dir(),
            id: (m.dev(), m.ino(), m.created().ok()),
        }
    }
    fn from_file(file: &File) -> Result<Self> {
        #[cfg(unix)]
        return Ok(Self::from_metadata(&file.metadata()?));
        #[cfg(windows)]
        Ok(Self {
            dir: file.metadata()?.is_dir(),
            id: retention::identity_of(file)?,
        })
    }
    pub(super) fn named(path: &Path) -> Result<(Self, Metadata)> {
        #[cfg(unix)]
        {
            let m = checked(path)?;
            Ok((Self::from_metadata(&m), m))
        }
        #[cfg(windows)]
        {
            use std::os::windows::fs::OpenOptionsExt;
            let f = OpenOptions::new()
                .access_mode(0x80) // FILE_READ_ATTRIBUTES
                .custom_flags(0x02200000) // BACKUP_SEMANTICS | OPEN_REPARSE_POINT
                .open(path)?;
            Ok((Self::from_file(&f)?, f.metadata()?))
        }
    }
    pub(super) fn directory(path: &Path) -> Result<Self> {
        let (id, _) = Self::named(path)?;
        ensure!(id.dir, "接收目录已变化");
        Ok(id)
    }
    pub(super) fn created(path: &Path, file: &File) -> Result<Self> {
        // The caller still holds the exact handle returned by CREATE_NEW.
        let id = Self::from_file(file)?;
        id.check(path)?;
        Ok(id)
    }
    pub(super) fn check(&self, path: &Path) -> Result<Metadata> {
        let (current, m) = Self::named(path)?;
        ensure!(*self == current, "接收项目已被替换");
        Ok(m)
    }
    pub(super) fn record(&self, h: &mut ring::digest::Context) {
        h.update(&[self.dir as u8]);
        #[cfg(unix)]
        {
            h.update(&self.id.0.to_le_bytes());
            h.update(&self.id.1.to_le_bytes());
            let birth = self
                .id
                .2
                .and_then(|v| v.duration_since(std::time::UNIX_EPOCH).ok());
            h.update(&birth.map_or(0, |v| v.as_nanos()).to_le_bytes());
        }
        #[cfg(windows)]
        self.id.record(h);
    }

    #[cfg(windows)]
    pub(super) fn discard(&self, path: &Path, _parent: &Self) -> Result<()> {
        use std::os::windows::{fs::OpenOptionsExt, io::AsRawHandle};
        #[link(name = "kernel32")]
        extern "system" {
            fn SetFileInformationByHandle(
                handle: *mut std::ffi::c_void,
                class: u32,
                data: *const u8,
                length: u32,
            ) -> i32;
        }
        // Deny concurrent renames and dispose only through the checked handle.
        let file = OpenOptions::new()
            .access_mode(0x10080) // DELETE | FILE_READ_ATTRIBUTES
            .custom_flags(0x02200000)
            .share_mode(3)
            .open(path)?;
        ensure!(Self::from_file(&file)? == *self, "清理项目已被替换");
        // SAFETY: FileDispositionInfo takes a single BOOLEAN. The file and
        // the input byte remain live until the synchronous operation returns.
        if unsafe { SetFileInformationByHandle(file.as_raw_handle(), 4, &1, 1) } == 0 {
            return Err(std::io::Error::last_os_error().into());
        }
        Ok(())
    }

    #[cfg(target_os = "macos")]
    pub(super) fn discard(&self, path: &Path, parent: &Self) -> Result<()> {
        use std::{
            ffi::CString,
            os::unix::{
                ffi::OsStrExt,
                fs::OpenOptionsExt,
                io::{AsRawFd, FromRawFd},
            },
        };
        let dir = OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW)
            .open(path.parent().context("接收目录无效")?)?;
        ensure!(Self::from_file(&dir)? == *parent, "清理目录已被替换");
        self.check(path)?;
        if self.dir && fs::read_dir(path)?.next().is_some() {
            return Ok(());
        }
        // macOS has no unlink-by-handle. Move the leaf under a fresh private
        // name in its pinned parent and recheck it before unlinking. A racing
        // replacement is put back without ever overwriting a new occupant.
        let fd = dir.as_raw_fd();
        let name = CString::new(path.file_name().context("接收项目无效")?.as_bytes())?;
        let tmp = CString::new(format!(
            ".cancel-{:08x}{:08x}{:08x}",
            token()?,
            token()?,
            token()?
        ))?;
        let rename = |src: &CString, dst: &CString| {
            // SAFETY: both names are single NUL-terminated components relative to dir.
            unsafe { libc::renameatx_np(fd, src.as_ptr(), fd, dst.as_ptr(), libc::RENAME_EXCL) }
        };
        if rename(&name, &tmp) != 0 {
            return Err(std::io::Error::last_os_error().into());
        }
        let remove = || -> Result<()> {
            let flags = libc::O_EVTONLY | libc::O_CLOEXEC | libc::O_NOFOLLOW;
            // SAFETY: tmp and dir remain live. Only take ownership of a valid new descriptor.
            let handle = unsafe { libc::openat(fd, tmp.as_ptr(), flags) };
            if handle < 0 {
                return Err(std::io::Error::last_os_error().into());
            }
            let item = unsafe { File::from_raw_fd(handle) };
            ensure!(Self::from_file(&item)? == *self, "清理项目已被替换");
            let flags = if self.dir { libc::AT_REMOVEDIR } else { 0 };
            // SAFETY: the verified item is under tmp, within the pinned directory.
            if unsafe { libc::unlinkat(fd, tmp.as_ptr(), flags) } != 0 {
                return Err(std::io::Error::last_os_error().into());
            }
            Ok(())
        };
        let result = remove();
        if result.is_err() {
            rename(&tmp, &name);
        }
        result
    }

    #[cfg(not(any(target_os = "macos", windows)))]
    pub(super) fn discard(&self, path: &Path, _parent: &Self) -> Result<()> {
        self.check(path)?;
        if self.dir {
            fs::remove_dir(path)?;
        } else {
            fs::remove_file(path)?;
        }
        Ok(())
    }
}
