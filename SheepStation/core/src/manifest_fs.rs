//! Filesystem access for the single manifest protocol. Anchored transactions use
//! at-syscalls relative to retained descriptors; diagnostic paths never reopen a
//! library by pathname. Each intermediate component refuses symlinks.
use std::ffi::{CStr, CString, OsString};
use std::fs::File;
use std::io;
use std::os::fd::{AsRawFd, FromRawFd};
use std::os::unix::ffi::{OsStrExt, OsStringExt};
use std::os::unix::fs::MetadataExt;
use std::path::{Component, Path, PathBuf};
use std::sync::Arc;

#[derive(Clone, Default)]
pub(super) struct Access {
    anchor: Option<Arc<File>>,
}
#[derive(Clone)]
pub(super) struct Metadata {
    device: u64,
    inode: u64,
    bytes: u64,
    links: u64,
    mode: u32,
    modified: i64,
    nanos: i64,
}
impl From<std::fs::Metadata> for Metadata {
    fn from(m: std::fs::Metadata) -> Self {
        Self {
            device: m.dev(),
            inode: m.ino(),
            bytes: m.len(),
            links: m.nlink(),
            mode: m.mode(),
            modified: m.mtime(),
            nanos: m.mtime_nsec(),
        }
    }
}
impl Metadata {
    pub(super) fn dev(&self) -> u64 {
        self.device
    }
    pub(super) fn ino(&self) -> u64 {
        self.inode
    }
    pub(super) fn len(&self) -> u64 {
        self.bytes
    }
    pub(super) fn nlink(&self) -> u64 {
        self.links
    }
    pub(super) fn mtime(&self) -> i64 {
        self.modified
    }
    pub(super) fn mtime_nsec(&self) -> i64 {
        self.nanos
    }
    pub(super) fn is_file(&self) -> bool {
        self.mode & libc::S_IFMT as u32 == libc::S_IFREG as u32
    }
    pub(super) fn is_dir(&self) -> bool {
        self.mode & libc::S_IFMT as u32 == libc::S_IFDIR as u32
    }
}
fn string(bytes: &[u8]) -> io::Result<CString> {
    CString::new(bytes)
        .map_err(|_| io::Error::new(io::ErrorKind::InvalidInput, "NUL in manifest name"))
}
fn owned(fd: i32) -> io::Result<File> {
    if fd < 0 {
        Err(io::Error::last_os_error())
    } else {
        Ok(unsafe { File::from_raw_fd(fd) })
    }
}
impl Access {
    pub(super) fn anchored(fd: i32) -> io::Result<Self> {
        let file = owned(unsafe { libc::fcntl(fd, libc::F_DUPFD_CLOEXEC, 0) })?;
        if !file.metadata()?.is_dir() {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "library anchor is not a directory",
            ));
        }
        Ok(Self {
            anchor: Some(Arc::new(file)),
        })
    }
    pub(super) fn is_anchored(&self) -> bool {
        self.anchor.is_some()
    }
    // `library` is a diagnostic label, never a filesystem path when anchored.
    pub(super) fn library_path(&self) -> PathBuf {
        PathBuf::from("library")
    }
    fn parent(&self, path: &Path) -> io::Result<(File, CString)> {
        let root = self
            .anchor
            .as_ref()
            .ok_or_else(|| io::Error::other("missing anchor"))?;
        let relative = path
            .strip_prefix("library")
            .map_err(|_| io::Error::other("path escapes library anchor"))?;
        let mut parts = Vec::new();
        for p in relative.components() {
            match p {
                Component::Normal(n) => parts.push(string(n.as_bytes())?),
                _ => return Err(io::Error::other("unsupported anchored component")),
            }
        }
        let name = parts.pop().unwrap_or(string(b".")?);
        let mut dir = owned(unsafe { libc::fcntl(root.as_raw_fd(), libc::F_DUPFD_CLOEXEC, 0) })?;
        for component in parts {
            dir = owned(unsafe {
                libc::openat(
                    dir.as_raw_fd(),
                    component.as_ptr(),
                    libc::O_RDONLY | libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC,
                )
            })?;
        }
        Ok((dir, name))
    }
    pub(super) fn open(&self, path: impl AsRef<Path>, flags: i32, mode: u32) -> io::Result<File> {
        let path = path.as_ref();
        let flags = flags | libc::O_CLOEXEC;
        if self.anchor.is_some() {
            let (dir, name) = self.parent(path)?;
            owned(unsafe {
                libc::openat(dir.as_raw_fd(), name.as_ptr(), flags, mode as libc::c_uint)
            })
        } else {
            let name = string(path.as_os_str().as_bytes())?;
            owned(unsafe { libc::open(name.as_ptr(), flags, mode as libc::c_uint) })
        }
    }
    pub(super) fn metadata(&self, path: impl AsRef<Path>) -> io::Result<Metadata> {
        let path = path.as_ref();
        let mut m = std::mem::MaybeUninit::<libc::stat>::uninit();
        let result = if self.anchor.is_some() {
            let (dir, name) = self.parent(path)?;
            unsafe {
                libc::fstatat(
                    dir.as_raw_fd(),
                    name.as_ptr(),
                    m.as_mut_ptr(),
                    libc::AT_SYMLINK_NOFOLLOW,
                )
            }
        } else {
            let name = string(path.as_os_str().as_bytes())?;
            unsafe { libc::lstat(name.as_ptr(), m.as_mut_ptr()) }
        };
        if result != 0 {
            return Err(io::Error::last_os_error());
        }
        let m = unsafe { m.assume_init() };
        #[cfg(target_os = "macos")]
        let (modified, nanos) = (m.st_mtime, m.st_mtime_nsec);
        #[cfg(not(target_os = "macos"))]
        let (modified, nanos) = (m.st_mtime, m.st_mtime_nsec);
        Ok(Metadata {
            device: m.st_dev as u64,
            inode: m.st_ino as u64,
            bytes: m.st_size as u64,
            links: m.st_nlink as u64,
            mode: m.st_mode as u32,
            modified: modified as i64,
            nanos: nanos as i64,
        })
    }
    pub(super) fn create_dir_all(&self, path: impl AsRef<Path>) -> io::Result<()> {
        let path = path.as_ref();
        if self.anchor.is_none() {
            return std::fs::create_dir_all(path);
        }
        if path != Path::new("library") {
            return Err(io::Error::other(
                "recursive anchored directory creation is unsupported",
            ));
        }
        if !self.metadata(path)?.is_dir() {
            return Err(io::Error::other("library anchor changed type"));
        }
        Ok(())
    }
    pub(super) fn create_dir(&self, path: impl AsRef<Path>) -> io::Result<()> {
        let path = path.as_ref();
        let rc = if self.anchor.is_some() {
            let (dir, name) = self.parent(path)?;
            unsafe { libc::mkdirat(dir.as_raw_fd(), name.as_ptr(), 0o700) }
        } else {
            let name = string(path.as_os_str().as_bytes())?;
            unsafe { libc::mkdir(name.as_ptr(), 0o700) }
        };
        if rc == 0 {
            Ok(())
        } else {
            Err(io::Error::last_os_error())
        }
    }
    pub(super) fn remove_file(&self, path: impl AsRef<Path>) -> io::Result<()> {
        let path = path.as_ref();
        let rc = if self.anchor.is_some() {
            let (dir, name) = self.parent(path)?;
            unsafe { libc::unlinkat(dir.as_raw_fd(), name.as_ptr(), 0) }
        } else {
            let name = string(path.as_os_str().as_bytes())?;
            unsafe { libc::unlink(name.as_ptr()) }
        };
        if rc == 0 {
            Ok(())
        } else {
            Err(io::Error::last_os_error())
        }
    }
    pub(super) fn rename(&self, from: &Path, to: &Path) -> io::Result<()> {
        let rc = if self.anchor.is_some() {
            let (a, an) = self.parent(from)?;
            let (b, bn) = self.parent(to)?;
            unsafe { libc::renameat(a.as_raw_fd(), an.as_ptr(), b.as_raw_fd(), bn.as_ptr()) }
        } else {
            let a = string(from.as_os_str().as_bytes())?;
            let b = string(to.as_os_str().as_bytes())?;
            unsafe { libc::rename(a.as_ptr(), b.as_ptr()) }
        };
        if rc == 0 {
            Ok(())
        } else {
            Err(io::Error::last_os_error())
        }
    }
    pub(super) fn read_dir(
        &self,
        path: &Path,
    ) -> io::Result<impl Iterator<Item = io::Result<OsString>>> {
        let file = self.open(
            path,
            libc::O_RDONLY | libc::O_DIRECTORY | libc::O_NOFOLLOW,
            0,
        )?;
        let copy = owned(unsafe { libc::fcntl(file.as_raw_fd(), libc::F_DUPFD_CLOEXEC, 0) })?;
        use std::os::fd::IntoRawFd;
        let fd = copy.into_raw_fd();
        let dir = unsafe { libc::fdopendir(fd) };
        if dir.is_null() {
            unsafe { libc::close(fd) };
            return Err(io::Error::last_os_error());
        }
        let mut names = Vec::new();
        loop {
            // readdir's null distinguishes EOF from an I/O error through errno.
            #[cfg(target_os = "macos")]
            unsafe {
                *libc::__error() = 0
            };
            #[cfg(not(target_os = "macos"))]
            unsafe {
                *libc::__errno_location() = 0
            };
            let entry = unsafe { libc::readdir(dir) };
            if entry.is_null() {
                let e = io::Error::last_os_error();
                unsafe { libc::closedir(dir) };
                if e.raw_os_error() != Some(0) {
                    return Err(e);
                }
                break;
            }
            let bytes = unsafe { CStr::from_ptr((*entry).d_name.as_ptr()) }.to_bytes();
            if bytes != b"." && bytes != b".." {
                names.push(Ok(OsString::from_vec(bytes.to_vec())));
            }
        }
        Ok(names.into_iter())
    }
}
