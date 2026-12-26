//! Direct-kernel Debian 13 QEMU / opt-in libkrun + uc-egress process manager.

use crate::pkgd::{PkgdClient, PkgdHello};
use crate::protocol::{MuxFrame, UC3_MUX_HELLO, UC3_MUX_HDR_LEN, UC3_MUX_MAX_PAYLOAD};
use std::fs;
use std::io::{ErrorKind, Read, Write};
use std::os::unix::io::{AsRawFd, FromRawFd, OwnedFd};
use std::os::unix::net::{UnixListener, UnixStream};
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum VmBackend {
    Qemu,
    Krun,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GpuMode {
    Off,
    Venus,
}

#[derive(Clone, Debug)]
pub struct VmConfig {
    pub appliance_dir: PathBuf,
    pub build_dir: PathBuf,
    pub runtime_dir: PathBuf,
    pub audio: bool,
    pub online: bool,
    pub ram_mb: u32,
    pub cpus: u32,
    pub backend: VmBackend,
    pub gpu: GpuMode,
    pub vk_icd: VkIcd,
    pub gpu_shm_mb: u32,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum VkIcd {
    Auto,
    KosmicKrisp,
    MoltenVk,
}

const KOSMIC_ICD_FILENAME: &str = "kosmickrisp_mesa_icd.aarch64.json";
const MOLTEN_ICD_FILENAME: &str = "MoltenVK_icd.json";

/// Resolve the host Vulkan ICD JSON, preferring relocatable staged files under
/// `<build_dir>/krun/share/vulkan/icd.d/` before falling back to Homebrew/system paths.
pub fn vk_icd_path(build_dir: &Path, icd: VkIcd) -> Option<PathBuf> {
    let staged_dir = build_dir.join("krun/share/vulkan/icd.d");
    let staged_kosmic = staged_dir.join(KOSMIC_ICD_FILENAME);
    let staged_molten = staged_dir.join(MOLTEN_ICD_FILENAME);
    match icd {
        VkIcd::Auto => [staged_kosmic, staged_molten]
            .into_iter()
            .find(|p| p.is_file()),
        VkIcd::KosmicKrisp => [
            staged_kosmic,
            PathBuf::from("/opt/homebrew/share/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json"),
            PathBuf::from("/usr/local/share/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json"),
        ]
        .into_iter()
        .find(|p| p.is_file()),
        VkIcd::MoltenVk => [
            staged_molten,
            PathBuf::from("/opt/homebrew/opt/molten-vk/etc/vulkan/icd.d/MoltenVK_icd.json"),
            PathBuf::from("/opt/homebrew/share/vulkan/icd.d/MoltenVK_icd.json"),
        ]
        .into_iter()
        .find(|p| p.is_file()),
    }
}

pub struct RunningAppliance {
    pub qemu: Child,
    pub egress: Option<Child>,
    pub mux_stream: UnixStream,
    pub pkg_socket: PathBuf,
    pub print_socket: PathBuf,
    pub mux_hello: String,
    pub pkg_hello: PkgdHello,
    backend: VmBackend,
    relay_stop: Arc<AtomicBool>,
    relay_handles: Vec<JoinHandle<()>>,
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

fn qemu_binary(build_dir: &Path) -> PathBuf {
    let bundle = build_dir.join("qemu");
    if bundle.exists() {
        // A broken packaged tree must not silently launch an unrelated VM.
        bundle.join("bin/qemu-system-aarch64")
    } else {
        PathBuf::from("qemu-system-aarch64")
    }
}

// This process owns the unreaped child, so no PID can be recycled between
// checking liveness and signalling it. Only the supervisor holds the pipe's
// write end. Its death (including SIGKILL) requests the same orderly shutdown.
pub fn watch_qemu(mut command: Command) -> std::io::Result<i32> {
    let mut child = command.stdin(Stdio::piped()).spawn()?;
    let mut pipe = libc::pollfd {
        fd: libc::STDIN_FILENO,
        events: libc::POLLIN,
        revents: 0,
    };
    loop {
        if let Ok(Some(status)) = child.try_wait() {
            return Ok(status.code().unwrap_or(1));
        }
        let ready = unsafe { libc::poll(&mut pipe, 1, 200) };
        if ready > 0
            || (ready < 0 && std::io::Error::last_os_error().kind() != ErrorKind::Interrupted)
        {
            break;
        }
    }
    let mut stdin_hold = child.stdin.take();
    // Prefer graceful SIGTERM first so QEMU flushes block devices and
    // exits cleanly without relying on serial login credentials.
    if matches!(child.try_wait(), Ok(None)) {
        unsafe {
            libc::kill(child.id() as libc::pid_t, libc::SIGTERM);
        }
        let term_deadline = Instant::now() + Duration::from_secs(5);
        while Instant::now() < term_deadline {
            if let Ok(Some(_)) = child.try_wait() {
                break;
            }
            std::thread::sleep(Duration::from_millis(100));
        }
    }
    if matches!(child.try_wait(), Ok(None)) {
        if let Some(stdin) = stdin_hold.as_mut() {
            let _ = stdin.write_all(b"\nroot\nunclassic\npoweroff\n");
            let _ = stdin.flush();
        }
        let serial_deadline = Instant::now() + Duration::from_secs(7);
        while Instant::now() < serial_deadline {
            if let Ok(Some(_)) = child.try_wait() {
                break;
            }
            std::thread::sleep(Duration::from_millis(100));
        }
    }

    if child.try_wait()?.is_none() {
        let _ = child.kill();
    }
    child.wait()?;
    Ok(0)
}

struct ChildBootGuard {
    watchdog: bool,
    egress: Option<Child>,
    qemu: Option<Child>,
}

impl Drop for ChildBootGuard {
    fn drop(&mut self) {
        if let Some(mut q) = self.qemu.take() {
            if self.watchdog {
                drop(q.stdin.take());
            } else {
                let _ = q.kill();
            }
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
        if Instant::now() >= deadline {
            return Err("timed out waiting for MUX_HELLO payload".into());
        }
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

pub struct KrunLaunchArgs<'a> {
    pub root_uuid: &'a str,
    pub vmlinuz: &'a Path,
    pub initrd: &'a Path,
    pub net_fd: Option<i32>,
    pub mux_fd: i32,
    pub pkg_fd: i32,
    pub print_fd: i32,
}

pub fn build_krun_cmd_args(cfg: &VmConfig, k: &KrunLaunchArgs<'_>) -> Vec<String> {
    let disk = cfg.appliance_dir.join("appliance.qcow2");
    let shm_mb = match cfg.gpu {
        GpuMode::Off => 0,
        GpuMode::Venus => cfg.gpu_shm_mb.max(512),
    };
    let mut args = vec![
        "--vmlinuz".into(),
        k.vmlinuz.display().to_string(),
        "--initrd".into(),
        k.initrd.display().to_string(),
        "--disk".into(),
        disk.display().to_string(),
        "--root-uuid".into(),
        k.root_uuid.to_string(),
        "--cpus".into(),
        cfg.cpus.to_string(),
        "--ram-mb".into(),
        cfg.ram_mb.max(2048).to_string(),
        "--shm-mb".into(),
        shm_mb.to_string(),
        "--mux-fd".into(),
        k.mux_fd.to_string(),
        "--pkg-fd".into(),
        k.pkg_fd.to_string(),
        "--print-fd".into(),
        k.print_fd.to_string(),
    ];
    if let Some(fd) = k.net_fd {
        args.extend(["--net-fd".into(), fd.to_string()]);
    }
    if cfg.audio && cfg!(target_os = "macos") {
        args.push("--audio".into());
    }
    args
}

fn spawn_unix_relay(
    listen_path: PathBuf,
    mut guest_stream: UnixStream,
    stop: Arc<AtomicBool>,
) -> Result<JoinHandle<()>, String> {
    let _ = fs::remove_file(&listen_path);
    let listener = UnixListener::bind(&listen_path)
        .map_err(|e| format!("bind relay {}: {e}", listen_path.display()))?;
    listener
        .set_nonblocking(true)
        .map_err(|e| format!("nonblocking {}: {e}", listen_path.display()))?;
    guest_stream
        .set_nonblocking(true)
        .map_err(|e| format!("nonblocking guest relay: {e}"))?;

    std::thread::Builder::new()
        .name("uc-krun-relay".into())
        .spawn(move || {
            let g_raw = guest_stream.as_raw_fd();
            while !stop.load(Ordering::SeqCst) {
                let mut client = match listener.accept() {
                    Ok((c, _)) => c,
                    Err(e) if e.kind() == ErrorKind::WouldBlock => {
                        std::thread::sleep(Duration::from_millis(10));
                        continue;
                    }
                    Err(_) => break,
                };
                if client.set_nonblocking(true).is_err() {
                    continue;
                }
                let c_raw = client.as_raw_fd();
                let mut buf = [0u8; 65536];
                while !stop.load(Ordering::SeqCst) {
                    let mut fds = [
                        libc::pollfd {
                            fd: c_raw,
                            events: libc::POLLIN,
                            revents: 0,
                        },
                        libc::pollfd {
                            fd: g_raw,
                            events: libc::POLLIN,
                            revents: 0,
                        },
                    ];
                    let prc = unsafe { libc::poll(fds.as_mut_ptr(), 2, 50) };
                    if prc < 0 {
                        let err = std::io::Error::last_os_error();
                        if err.kind() == ErrorKind::Interrupted {
                            continue;
                        }
                        break;
                    }
                    if prc == 0 {
                        continue;
                    }
                    if (fds[0].revents & (libc::POLLIN | libc::POLLHUP | libc::POLLERR)) != 0 {
                        match client.read(&mut buf) {
                            Ok(0) => break,
                            Ok(n) => {
                                let mut off = 0;
                                while off < n && !stop.load(Ordering::SeqCst) {
                                    match guest_stream.write(&buf[off..n]) {
                                        Ok(0) => return,
                                        Ok(w) => off += w,
                                        Err(e) if e.kind() == ErrorKind::WouldBlock => {
                                            std::thread::sleep(Duration::from_millis(1));
                                        }
                                        Err(_) => return,
                                    }
                                }
                            }
                            Err(e) if e.kind() == ErrorKind::WouldBlock => {}
                            Err(_) => break,
                        }
                    }
                    if (fds[1].revents & (libc::POLLIN | libc::POLLHUP | libc::POLLERR)) != 0 {
                        match guest_stream.read(&mut buf) {
                            Ok(0) => return,
                            Ok(n) => {
                                let mut off = 0;
                                while off < n && !stop.load(Ordering::SeqCst) {
                                    match client.write(&buf[off..n]) {
                                        Ok(0) => break,
                                        Ok(w) => off += w,
                                        Err(e) if e.kind() == ErrorKind::WouldBlock => {
                                            std::thread::sleep(Duration::from_millis(1));
                                        }
                                        Err(_) => break,
                                    }
                                }
                                if off < n {
                                    break;
                                }
                            }
                            Err(e) if e.kind() == ErrorKind::WouldBlock => {}
                            Err(_) => return,
                        }
                    }
                }
            }
        })
        .map_err(|e| format!("spawn relay thread: {e}"))
}

const MAX_QEMU_LOG_BYTES: u64 = 2 * 1024 * 1024;

fn open_bounded_log(path: &Path, max_bytes: u64) -> Result<fs::File, String> {
    let truncate = fs::metadata(path)
        .map(|m| m.len() >= max_bytes)
        .unwrap_or(false);
    let mut opts = fs::OpenOptions::new();
    opts.create(true).write(true);
    if truncate {
        opts.truncate(true);
    } else {
        opts.append(true);
    }
    opts.open(path)
        .map_err(|e| format!("open {}: {e}", path.display()))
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
            watchdog: cfg.backend == VmBackend::Qemu,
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
        let console_log = cfg.runtime_dir.join("debian-console.log");
        fs::create_dir_all(&cfg.runtime_dir)
            .map_err(|e| format!("mkdir {}: {e}", cfg.runtime_dir.display()))?;
        let log_file = fs::File::create(&console_log)
            .map_err(|e| format!("create {}: {e}", console_log.display()))?;

        let relay_stop = Arc::new(AtomicBool::new(false));
        let mut relay_handles = Vec::new();
        let deadline = Instant::now() + Duration::from_secs(60);

        let mut mux_stream = match cfg.backend {
            VmBackend::Qemu => {
                let qemu_log_path = cfg.runtime_dir.join("qemu.log");
                let qemu_log = open_bounded_log(&qemu_log_path, MAX_QEMU_LOG_BYTES)?;
                let qemu_args = build_qemu_cmd_args(
                    cfg,
                    &meta.root_uuid,
                    &mux_sock,
                    &pkg_sock,
                    Some(&print_sock),
                    qm_raw_opt,
                );
                let exe = std::env::current_exe().map_err(|e| format!("supervisor path: {e}"))?;
                let mut qcmd = Command::new(exe);
                qcmd.process_group(0)
                    .arg("--watch-qemu")
                    .arg(qemu_binary(&cfg.build_dir));
                qcmd.args(&qemu_args)
                    .stdin(Stdio::piped())
                    .stdout(Stdio::from(log_file))
                    .stderr(Stdio::from(qemu_log));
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

                loop {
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
                }
            }
            VmBackend::Krun => {
                let krun_bin = cfg.build_dir.join("uc-krun");
                if !krun_bin.is_file() {
                    return Err(format!("missing {}", krun_bin.display()));
                }
                let vmlinuz_16k = cfg.appliance_dir.join("vmlinuz-16k");
                let initrd_16k = cfg.appliance_dir.join("initrd-16k.img");
                let (vmlinuz, initrd) = if vmlinuz_16k.is_file() && initrd_16k.is_file() {
                    (vmlinuz_16k, initrd_16k)
                } else {
                    if cfg.gpu == GpuMode::Venus {
                        return Err(
                            "libkrun Venus requires 16 KiB Debian kernel (vmlinuz-16k / initrd-16k.img)"
                                .into(),
                        );
                    }
                    (
                        cfg.appliance_dir.join("vmlinuz"),
                        cfg.appliance_dir.join("initrd.img"),
                    )
                };
                let (mux_host_fd, mux_guest_fd) = make_socketpair()?;
                let (pkg_host_fd, pkg_guest_fd) = make_socketpair()?;
                let (prt_host_fd, prt_guest_fd) = make_socketpair()?;
                let kargs = build_krun_cmd_args(
                    cfg,
                    &KrunLaunchArgs {
                        root_uuid: &meta.root_uuid,
                        vmlinuz: &vmlinuz,
                        initrd: &initrd,
                        net_fd: qm_raw_opt,
                        mux_fd: mux_guest_fd.as_raw_fd(),
                        pkg_fd: pkg_guest_fd.as_raw_fd(),
                        print_fd: prt_guest_fd.as_raw_fd(),
                    },
                );
                let inherit_fds = [
                    qm_raw_opt,
                    Some(mux_guest_fd.as_raw_fd()),
                    Some(pkg_guest_fd.as_raw_fd()),
                    Some(prt_guest_fd.as_raw_fd()),
                ];
                let mut kcmd = Command::new(&krun_bin);
                kcmd.args(&kargs)
                    .stdin(Stdio::piped())
                    .stdout(Stdio::from(log_file))
                    .stderr(Stdio::inherit());
                if let Some(icd_path) = vk_icd_path(&cfg.build_dir, cfg.vk_icd) {
                    kcmd.env("VK_ICD_FILENAMES", icd_path);
                } else if cfg.vk_icd != VkIcd::Auto {
                    return Err(format!("Vulkan ICD JSON not found for {:?}", cfg.vk_icd));
                }
                unsafe {
                    kcmd.pre_exec(move || {
                        for fd in inherit_fds.into_iter().flatten() {
                            libc::fcntl(fd, libc::F_SETFD, 0);
                        }
                        Ok(())
                    });
                }
                guard.qemu = Some(kcmd.spawn().map_err(|e| format!("spawn uc-krun: {e}"))?);
                drop(net_fds);
                drop(mux_guest_fd);
                drop(pkg_guest_fd);
                drop(prt_guest_fd);

                let pkg_stream = unsafe { UnixStream::from_raw_fd(pkg_host_fd.as_raw_fd()) };
                std::mem::forget(pkg_host_fd);
                let prt_stream = unsafe { UnixStream::from_raw_fd(prt_host_fd.as_raw_fd()) };
                std::mem::forget(prt_host_fd);
                relay_handles.push(spawn_unix_relay(
                    pkg_sock.clone(),
                    pkg_stream,
                    Arc::clone(&relay_stop),
                )?);
                relay_handles.push(spawn_unix_relay(
                    print_sock.clone(),
                    prt_stream,
                    Arc::clone(&relay_stop),
                )?);
                let mux_s = unsafe { UnixStream::from_raw_fd(mux_host_fd.as_raw_fd()) };
                std::mem::forget(mux_host_fd);
                mux_s
            }
        };

        let mux_hello = read_mux_hello(&mut mux_stream, deadline)?;
        let _ = mux_stream.set_nonblocking(true);

        let mut pkg_client = PkgdClient::new(&pkg_sock, Duration::from_secs(5));
        let pkg_hello = loop {
            if let Some(q) = guard.qemu.as_mut() {
                if let Ok(Some(st)) = q.try_wait() {
                    return Err(format!("VM exited early waiting for uc-pkgd: {st}"));
                }
            }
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
            qemu: guard.qemu.take().expect("vm spawned"),
            egress: guard.egress.take(),
            mux_stream,
            pkg_socket: pkg_sock,
            print_socket: print_sock,
            mux_hello,
            pkg_hello,
            backend: cfg.backend,
            relay_stop,
            relay_handles,
            _sock_guard: sock_guard,
        })
    }

    pub fn shutdown(&mut self) {
        self.relay_stop.store(true, Ordering::SeqCst);
        // Keep stdin open until the VM exits so libkrun's legacy serial
        // device does not spin on READ_HANG_UP during orderly shutdown.
        let mut stdin_hold = self.qemu.stdin.take();
        match self.backend {
            VmBackend::Qemu => {
                // EOF asks the watchdog to flush, terminate and reap its child.
                drop(stdin_hold.take());
                let _ = self.qemu.wait();
            }
            VmBackend::Krun => {
                if matches!(self.qemu.try_wait(), Ok(None)) {
                    unsafe {
                        libc::kill(self.qemu.id() as libc::pid_t, libc::SIGTERM);
                    }
                }
                let deadline = Instant::now() + Duration::from_secs(12);
                while Instant::now() < deadline {
                    if let Ok(Some(_)) = self.qemu.try_wait() {
                        break;
                    }
                    std::thread::sleep(Duration::from_millis(100));
                }
            }
        }
        if let Ok(None) = self.qemu.try_wait() {
            let _ = self.qemu.kill();
            let _ = self.qemu.wait();
        }
        drop(stdin_hold);
        for h in self.relay_handles.drain(..) {
            let _ = h.join();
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn prefer_staged_qemu_and_keep_development_lookup() {
        let dir = create_socket_dir().unwrap();
        assert_eq!(qemu_binary(&dir.path), PathBuf::from("qemu-system-aarch64"));
        fs::create_dir(dir.path.join("qemu")).unwrap();
        assert_eq!(
            qemu_binary(&dir.path),
            dir.path.join("qemu/bin/qemu-system-aarch64")
        );
    }

    #[test]
    fn krun_cmd_args_enforce_shm_floor_when_venus_enabled() {
        let cfg = VmConfig {
            appliance_dir: PathBuf::from("/tmp/appl"),
            build_dir: PathBuf::from("/tmp/bld"),
            runtime_dir: PathBuf::from("/tmp/rt"),
            audio: true,
            online: true,
            ram_mb: 1536,
            cpus: 4,
            backend: VmBackend::Krun,
            gpu: GpuMode::Venus,
            vk_icd: VkIcd::KosmicKrisp,
            gpu_shm_mb: 1024,
        };
        let args = build_krun_cmd_args(
            &cfg,
            &KrunLaunchArgs {
                root_uuid: "uuid-1",
                vmlinuz: Path::new("/tmp/appl/vmlinuz-16k"),
                initrd: Path::new("/tmp/appl/initrd-16k.img"),
                net_fd: Some(7),
                mux_fd: 10,
                pkg_fd: 11,
                print_fd: 12,
            },
        );
        assert!(args.windows(2).any(|w| w == ["--ram-mb", "2048"]));
        assert!(args.windows(2).any(|w| w == ["--shm-mb", "1024"]));
        assert!(args.windows(2).any(|w| w == ["--net-fd", "7"]));
        assert!(args.windows(2).any(|w| w == ["--mux-fd", "10"]));
        if cfg!(target_os = "macos") {
            assert!(args.iter().any(|a| a == "--audio"));
        }
    }

    #[test]
    fn unix_relay_bridges_multiple_sequential_clients_to_persistent_stream() {
        let sock_path = std::env::temp_dir().join(format!("uc-relay-test-{}.sock", std::process::id()));
        let _ = fs::remove_file(&sock_path);
        let (host_end, mut guest_end) = UnixStream::pair().unwrap();
        let stop = Arc::new(AtomicBool::new(false));
        let h = spawn_unix_relay(sock_path.clone(), host_end, Arc::clone(&stop)).unwrap();

        let srv = std::thread::spawn(move || {
            let mut buf = [0u8; 64];
            for reply in ["{\"ok\":1}\n", "{\"ok\":2}\n"] {
                let mut off = 0;
                while off < 4 {
                    off += guest_end.read(&mut buf[off..]).unwrap();
                }
                guest_end.write_all(reply.as_bytes()).unwrap();
            }
        });

        for (req, want) in [("hi1\n", "{\"ok\":1}\n"), ("hi2\n", "{\"ok\":2}\n")] {
            let mut c = UnixStream::connect(&sock_path).unwrap();
            c.write_all(req.as_bytes()).unwrap();
            let mut rbuf = vec![0u8; want.len()];
            c.read_exact(&mut rbuf).unwrap();
            assert_eq!(String::from_utf8(rbuf).unwrap(), want);
        }

        srv.join().unwrap();
        stop.store(true, Ordering::SeqCst);
        h.join().unwrap();
        let _ = fs::remove_file(&sock_path);
    }

    #[test]
    fn read_mux_hello_enforces_deadline_during_payload_read() {
        let (mut host_end, mut guest_end) = UnixStream::pair().unwrap();
        // Send a valid MUX_HELLO header claiming 64 payload bytes, then send only 4 bytes.
        let mut hdr = [0u8; UC3_MUX_HDR_LEN];
        hdr[6..8].copy_from_slice(&UC3_MUX_HELLO.to_be_bytes());
        hdr[8..12].copy_from_slice(&64u32.to_be_bytes());
        guest_end.write_all(&hdr).unwrap();
        guest_end.write_all(b"part").unwrap();

        let err = read_mux_hello(&mut host_end, Instant::now() + Duration::from_millis(150))
            .expect_err("truncated payload must time out at deadline");
        assert!(
            err.contains("timed out waiting for MUX_HELLO payload"),
            "unexpected error: {err}"
        );
    }

    #[test]
    fn open_bounded_log_appends_and_truncates_when_exceeding_cap() {
        let path = std::env::temp_dir().join(format!("uc-qemu-log-test-{}.log", std::process::id()));
        let _ = fs::remove_file(&path);
        {
            let mut f = open_bounded_log(&path, 16).unwrap();
            f.write_all(b"first-line").unwrap();
        }
        {
            let mut f = open_bounded_log(&path, 16).unwrap();
            f.write_all(b"-second").unwrap();
        }
        assert_eq!(fs::read(&path).unwrap(), b"first-line-second");
        // Now size (17) >= cap (16), so next open truncates before writing.
        {
            let mut f = open_bounded_log(&path, 16).unwrap();
            f.write_all(b"fresh").unwrap();
        }
        assert_eq!(fs::read(&path).unwrap(), b"fresh");
        let _ = fs::remove_file(&path);
    }

    #[test]
    fn vk_icd_path_prefers_staged_bundle_and_resolves_auto() {
        let base = std::env::temp_dir().join(format!("uc-vk-icd-{}", std::process::id()));
        let _ = fs::remove_dir_all(&base);
        let icd_dir = base.join("krun/share/vulkan/icd.d");
        fs::create_dir_all(&icd_dir).unwrap();

        assert_eq!(vk_icd_path(&base, VkIcd::Auto), None);

        let molten = icd_dir.join(MOLTEN_ICD_FILENAME);
        fs::write(&molten, "{}").unwrap();
        assert_eq!(vk_icd_path(&base, VkIcd::Auto), Some(molten.clone()));
        assert_eq!(vk_icd_path(&base, VkIcd::MoltenVk), Some(molten));

        let kosmic = icd_dir.join(KOSMIC_ICD_FILENAME);
        fs::write(&kosmic, "{}").unwrap();
        assert_eq!(vk_icd_path(&base, VkIcd::Auto), Some(kosmic.clone()));
        assert_eq!(vk_icd_path(&base, VkIcd::KosmicKrisp), Some(kosmic));

        let _ = fs::remove_dir_all(&base);
    }
}
