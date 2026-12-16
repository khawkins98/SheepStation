//! Direct-kernel Debian 13 QEMU + uc-egress process manager.

use crate::pkgd::{PkgdClient, PkgdHello};
use crate::protocol::{MuxFrame, UC3_MUX_HELLO, UC3_MUX_HDR_LEN, UC3_MUX_MAX_PAYLOAD};
use std::fs;
use std::io::Read;
use std::os::unix::io::{AsRawFd, FromRawFd, OwnedFd};
use std::os::unix::net::UnixStream;
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

#[derive(Clone, Debug)]
pub struct VmConfig {
    pub appliance_dir: PathBuf,
    pub build_dir: PathBuf,
    pub runtime_dir: PathBuf,
    pub audio: bool,
    pub online: bool,
    pub ram_mb: u32,
    pub cpus: u32,
}

pub struct RunningAppliance {
    pub qemu: Child,
    pub egress: Option<Child>,
    pub mux_stream: UnixStream,
    pub pkg_socket: PathBuf,
    pub print_socket: PathBuf,
    pub mux_hello: String,
    pub pkg_hello: PkgdHello,
    _sock_guard: TempSockDir,
}

struct TempSockDir {
    path: PathBuf,
}

impl Drop for TempSockDir {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.path);
    }
}

fn create_socket_dir() -> Result<TempSockDir, String> {
    let base = std::env::temp_dir();
    let pid = std::process::id();
    for attempt in 0..32u32 {
        let p = base.join(format!("ucsup-{pid}-{attempt}"));
        match fs::create_dir(&p) {
            Ok(()) => {
                #[cfg(unix)]
                {
                    use std::os::unix::fs::PermissionsExt;
                    let _ = fs::set_permissions(&p, fs::Permissions::from_mode(0o700));
                }
                return Ok(TempSockDir { path: p });
            }
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => continue,
            Err(e) => return Err(format!("create socket dir {}: {e}", p.display())),
        }
    }
    Err("could not allocate unique supervisor socket directory".into())
}

fn make_socketpair() -> Result<(OwnedFd, OwnedFd), String> {
    let mut fds = [-1i32; 2];
    let rc = unsafe { libc::socketpair(libc::AF_UNIX, libc::SOCK_STREAM, 0, fds.as_mut_ptr()) };
    if rc != 0 {
        return Err(format!("socketpair failed: {}", std::io::Error::last_os_error()));
    }
    for fd in fds {
        unsafe { libc::fcntl(fd, libc::F_SETFD, libc::FD_CLOEXEC) };
    }
    Ok(unsafe { (OwnedFd::from_raw_fd(fds[0]), OwnedFd::from_raw_fd(fds[1])) })
}

struct ChildBootGuard {
    egress: Option<Child>,
    qemu: Option<Child>,
}

impl Drop for ChildBootGuard {
    fn drop(&mut self) {
        if let Some(mut q) = self.qemu.take() {
            let _ = q.kill();
            let _ = q.wait();
        }
        if let Some(mut e) = self.egress.take() {
            let _ = e.kill();
            let _ = e.wait();
        }
    }
}

#[derive(serde::Deserialize)]
struct BootMeta {
    root_uuid: String,
}

fn read_mux_hello(stream: &mut UnixStream, deadline: Instant) -> Result<String, String> {
    stream.set_read_timeout(Some(Duration::from_millis(500))).ok();
    let mut hdr = [0u8; UC3_MUX_HDR_LEN];
    let mut off = 0usize;
    while off < hdr.len() {
        if Instant::now() >= deadline {
            return Err("timed out waiting for MUX_HELLO header".into());
        }
        match stream.read(&mut hdr[off..]) {
            Ok(0) => return Err("uc.mux EOF before MUX_HELLO".into()),
            Ok(n) => off += n,
            Err(e)
                if matches!(
                    e.kind(),
                    std::io::ErrorKind::WouldBlock | std::io::ErrorKind::TimedOut | std::io::ErrorKind::Interrupted
                ) =>
            {
                continue;
            }
            Err(e) => return Err(format!("read MUX_HELLO: {e}")),
        }
    }
    let ch = u16::from_be_bytes([hdr[0], hdr[1]]);
    let epoch = u32::from_be_bytes([hdr[2], hdr[3], hdr[4], hdr[5]]);
    let flags = u16::from_be_bytes([hdr[6], hdr[7]]);
    let len = u32::from_be_bytes([hdr[8], hdr[9], hdr[10], hdr[11]]) as usize;
    if len > UC3_MUX_MAX_PAYLOAD {
        return Err("MUX_HELLO payload exceeds limit".into());
    }
    let mut payload = vec![0u8; len];
    let mut poff = 0usize;
    while poff < len {
        match stream.read(&mut payload[poff..]) {
            Ok(0) => return Err("uc.mux EOF in MUX_HELLO payload".into()),
            Ok(n) => poff += n,
            Err(e)
                if matches!(
                    e.kind(),
                    std::io::ErrorKind::WouldBlock | std::io::ErrorKind::TimedOut | std::io::ErrorKind::Interrupted
                ) =>
            {
                continue;
            }
            Err(e) => return Err(format!("read MUX_HELLO payload: {e}")),
        }
    }
    let frame = MuxFrame {
        channel_id: ch,
        epoch,
        flags,
        payload,
    };
    if frame.channel_id != 0 || frame.epoch != 0 || (frame.flags & UC3_MUX_HELLO) == 0 {
        return Err(format!(
            "unexpected initial uc.mux frame ch={} epoch={} flags={:#x}",
            frame.channel_id, frame.epoch, frame.flags
        ));
    }
    Ok(String::from_utf8_lossy(&frame.payload).trim().to_string())
}

pub fn build_qemu_cmd_args(
    cfg: &VmConfig,
    root_uuid: &str,
    mux_sock: &Path,
    pkg_sock: &Path,
    print_sock: Option<&Path>,
    net_fd: Option<i32>,
) -> Vec<String> {
    let accel = if cfg!(target_os = "macos") { "hvf" } else { "tcg" };
    let cpu = if cfg!(target_os = "macos") { "host" } else { "max" };
    let disk = cfg.appliance_dir.join("appliance.qcow2");
    let kernel = cfg.appliance_dir.join("vmlinuz");
    let initrd = cfg.appliance_dir.join("initrd.img");
    let mut args = vec![
        "-machine".into(),
        "virt".into(),
        "-accel".into(),
        accel.into(),
        "-cpu".into(),
        cpu.into(),
        "-smp".into(),
        cfg.cpus.to_string(),
        "-m".into(),
        cfg.ram_mb.to_string(),
        "-kernel".into(),
        kernel.display().to_string(),
        "-initrd".into(),
        initrd.display().to_string(),
        "-append".into(),
        format!("root=UUID={root_uuid} rw console=ttyAMA0 rootwait quiet discard=unmap"),
        "-drive".into(),
        format!(
            "file={},if=none,id=root0,format=qcow2,discard=unmap,detect-zeroes=unmap",
            disk.display()
        ),
        "-device".into(),
        "virtio-scsi-pci,id=scsi0".into(),
        "-device".into(),
        "scsi-hd,drive=root0,scsi-id=0,lun=0".into(),
        "-device".into(),
        "virtio-serial-pci,id=vser0".into(),
        "-chardev".into(),
        format!("socket,id=mux0,path={},server=on,wait=off", mux_sock.display()),
        "-device".into(),
        "virtserialport,chardev=mux0,name=uc.mux".into(),
        "-chardev".into(),
        format!("socket,id=pkg0,path={},server=on,wait=off", pkg_sock.display()),
        "-device".into(),
        "virtserialport,chardev=pkg0,name=uc.pkg".into(),
    ];
    if let Some(psock) = print_sock {
        args.extend([
            "-chardev".into(),
            format!("socket,id=prt0,path={},server=on,wait=off", psock.display()),
            "-device".into(),
            "virtserialport,chardev=prt0,name=uc.print".into(),
        ]);
    }
    if let Some(fd) = net_fd {
        args.extend([
            "-netdev".into(),
            format!("stream,id=net0,addr.type=fd,addr.str={fd}"),
            "-device".into(),
            "virtio-net-pci,netdev=net0".into(),
        ]);
    }
    if cfg.audio && cfg!(target_os = "macos") {
        args.extend(["-audiodev".into(), "coreaudio,id=snd0,in.voices=0".into()]);
    } else {
        args.extend(["-audiodev".into(), "none,id=snd0".into()]);
    }
    args.extend([
        "-device".into(),
        "virtio-sound-pci,audiodev=snd0,streams=1".into(),
        "-display".into(),
        "none".into(),
        "-serial".into(),
        "stdio".into(),
    ]);
    args
}

impl RunningAppliance {
    pub fn boot(cfg: &VmConfig) -> Result<Self, String> {
        let meta_bytes = fs::read(cfg.appliance_dir.join("metadata.json"))
            .map_err(|e| format!("read metadata.json: {e}"))?;
        let meta: BootMeta =
            serde_json::from_slice(&meta_bytes).map_err(|e| format!("parse metadata.json: {e}"))?;
        for f in ["appliance.qcow2", "vmlinuz", "initrd.img"] {
            let p = cfg.appliance_dir.join(f);
            if !p.is_file() {
                return Err(format!("missing Debian appliance file {}", p.display()));
            }
        }
        let sock_guard = create_socket_dir()?;
        let mux_sock = sock_guard.path.join("uc.mux");
        let pkg_sock = sock_guard.path.join("uc.pkg");
        let print_sock = sock_guard.path.join("uc.print");

        let mut guard = ChildBootGuard {
            egress: None,
            qemu: None,
        };
        let mut net_fds: Option<(OwnedFd, OwnedFd)> = None;
        if cfg.online {
            let egress_bin = cfg.build_dir.join("uc-egress");
            if !egress_bin.is_file() {
                return Err(format!("missing {}", egress_bin.display()));
            }
            let (eg_fd, qm_fd) = make_socketpair()?;
            let eg_raw = eg_fd.as_raw_fd();
            let mut cmd = Command::new(&egress_bin);
            cmd.args(["--fd", &eg_raw.to_string()])
                .stdin(Stdio::null())
                .stdout(Stdio::null())
                .stderr(Stdio::inherit());
            unsafe {
                cmd.pre_exec(move || {
                    libc::fcntl(eg_raw, libc::F_SETFD, 0);
                    Ok(())
                });
            }
            let child = cmd.spawn().map_err(|e| format!("spawn uc-egress: {e}"))?;
            guard.egress = Some(child);
            net_fds = Some((eg_fd, qm_fd));
        }

        let qm_raw_opt = net_fds.as_ref().map(|(_, q)| q.as_raw_fd());
        let qemu_args =
            build_qemu_cmd_args(cfg, &meta.root_uuid, &mux_sock, &pkg_sock, Some(&print_sock), qm_raw_opt);
        let console_log = cfg.runtime_dir.join("debian-console.log");
        fs::create_dir_all(&cfg.runtime_dir)
            .map_err(|e| format!("mkdir {}: {e}", cfg.runtime_dir.display()))?;
        let log_file = fs::File::create(&console_log)
            .map_err(|e| format!("create {}: {e}", console_log.display()))?;
        let mut qcmd = Command::new("qemu-system-aarch64");
        qcmd.args(&qemu_args)
            .stdin(Stdio::piped())
            .stdout(Stdio::from(log_file))
            .stderr(Stdio::null());
        if let Some(qraw) = qm_raw_opt {
            unsafe {
                qcmd.pre_exec(move || {
                    libc::fcntl(qraw, libc::F_SETFD, 0);
                    Ok(())
                });
            }
        }
        guard.qemu = Some(qcmd.spawn().map_err(|e| format!("spawn qemu: {e}"))?);
        drop(net_fds);

        let deadline = Instant::now() + Duration::from_secs(60);
        let mut mux_stream = loop {
            if let Some(q) = guard.qemu.as_mut() {
                if let Ok(Some(st)) = q.try_wait() {
                    return Err(format!("QEMU exited early with {st}"));
                }
            }
            if mux_sock.exists() {
                if let Ok(s) = UnixStream::connect(&mux_sock) {
                    break s;
                }
            }
            if Instant::now() >= deadline {
                return Err("timed out connecting to uc.mux socket".into());
            }
            std::thread::sleep(Duration::from_millis(50));
        };
        let mux_hello = read_mux_hello(&mut mux_stream, deadline)?;
        let _ = mux_stream.set_nonblocking(true);

        let mut pkg_client = PkgdClient::new(&pkg_sock, Duration::from_secs(5));
        let pkg_hello = loop {
            if pkg_sock.exists() {
                if let Ok(h) = pkg_client.hello() {
                    break h;
                }
            }
            if Instant::now() >= deadline {
                return Err("timed out waiting for uc-pkgd hello".into());
            }
            std::thread::sleep(Duration::from_millis(200));
        };

        Ok(Self {
            qemu: guard.qemu.take().expect("qemu spawned"),
            egress: guard.egress.take(),
            mux_stream,
            pkg_socket: pkg_sock,
            print_socket: print_sock,
            mux_hello,
            pkg_hello,
            _sock_guard: sock_guard,
        })
    }

    pub fn shutdown(&mut self) {
        use std::io::Write;
        if let Some(mut stdin) = self.qemu.stdin.take() {
            let _ = stdin.write_all(b"\nroot\nunclassic\npoweroff\n");
            let _ = stdin.flush();
        }
        let deadline = Instant::now() + Duration::from_secs(12);
        while Instant::now() < deadline {
            if let Ok(Some(_)) = self.qemu.try_wait() {
                break;
            }
            std::thread::sleep(Duration::from_millis(100));
        }
        if let Ok(None) = self.qemu.try_wait() {
            let _ = self.qemu.kill();
            let _ = self.qemu.wait();
        }
        if let Some(mut eg) = self.egress.take() {
            unsafe {
                libc::kill(eg.id() as libc::pid_t, libc::SIGTERM);
            }
            let d = Instant::now() + Duration::from_secs(3);
            while Instant::now() < d {
                if let Ok(Some(_)) = eg.try_wait() {
                    return;
                }
                std::thread::sleep(Duration::from_millis(50));
            }
            let _ = eg.kill();
            let _ = eg.wait();
        }
    }
}

impl Drop for RunningAppliance {
    fn drop(&mut self) {
        self.shutdown();
    }
}
