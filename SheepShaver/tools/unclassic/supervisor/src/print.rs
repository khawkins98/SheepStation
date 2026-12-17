//! Private virtio-serial PDF printing bridge (`uc.print` -> host Prints dir).

use std::fs::{self, OpenOptions};
use std::io::{ErrorKind, Read, Write};
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::Arc;
use std::thread::JoinHandle;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

pub const MAX_PRINT_NAME_BYTES: usize = 128;
pub const MAX_PRINT_PDF_BYTES: usize = 64 * 1024 * 1024;
const PDF_MAGIC: &[u8] = b"%PDF-";

static JOB_SEQ: AtomicU64 = AtomicU64::new(1);

pub fn sanitize_pdf_stem(raw: &str) -> String {
    let mut s = String::new();
    for ch in raw.chars() {
        if s.len() >= MAX_PRINT_NAME_BYTES {
            break;
        }
        if ch.is_ascii_alphanumeric() || matches!(ch, '.' | '_' | '-') {
            s.push(ch);
        } else {
            s.push('_');
        }
    }
    let trimmed = s.trim_start_matches(['.', '_']);
    let without_ext = trimmed
        .strip_suffix(".pdf")
        .or_else(|| trimmed.strip_suffix(".PDF"))
        .unwrap_or(trimmed);
    if without_ext.is_empty() {
        "document".to_string()
    } else {
        without_ext.to_string()
    }
}

pub fn write_pdf_job(prints_dir: &Path, raw_name: &str, pdf: &[u8]) -> Result<PathBuf, String> {
    if pdf.len() > MAX_PRINT_PDF_BYTES || !pdf.starts_with(PDF_MAGIC) {
        return Err("invalid or oversized PDF payload".into());
    }
    if let Ok(meta) = fs::symlink_metadata(prints_dir) {
        if meta.file_type().is_symlink() || !meta.is_dir() {
            return Err(format!(
                "refusing non-directory or symlink prints dir {}",
                prints_dir.display()
            ));
        }
    } else {
        if let Some(parent) = prints_dir.parent() {
            if let Ok(pmeta) = fs::symlink_metadata(parent) {
                if pmeta.file_type().is_symlink() || !pmeta.is_dir() {
                    return Err("refusing symlink parent for prints dir".into());
                }
            }
        }
        fs::create_dir_all(prints_dir)
            .map_err(|e| format!("create prints dir {}: {e}", prints_dir.display()))?;
    }

    let meta = fs::symlink_metadata(prints_dir)
        .map_err(|e| format!("stat prints dir {}: {e}", prints_dir.display()))?;
    if meta.file_type().is_symlink() || !meta.is_dir() {
        return Err("prints dir became symlink".into());
    }

    let stem = sanitize_pdf_stem(raw_name);
    let ts = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0);
    let seq = JOB_SEQ.fetch_add(1, Ordering::Relaxed);
    let filename = format!("{stem}-linux-{ts}-{seq}.pdf");
    let tmp_name = format!(".uc-print-{}-{seq}.tmp", std::process::id());
    let tmp_path = prints_dir.join(tmp_name);
    let final_path = prints_dir.join(filename);

    let mut f = OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(&tmp_path)
        .map_err(|e| format!("create temp pdf {}: {e}", tmp_path.display()))?;
    if let Err(e) = f.write_all(pdf).and_then(|_| f.sync_all()) {
        drop(f);
        let _ = fs::remove_file(&tmp_path);
        return Err(format!("write temp pdf: {e}"));
    }
    drop(f);
    if let Err(e) = fs::rename(&tmp_path, &final_path) {
        let _ = fs::remove_file(&tmp_path);
        return Err(format!("rename pdf {}: {e}", final_path.display()));
    }
    Ok(final_path)
}

fn read_exact_or_stop(
    stream: &mut UnixStream,
    buf: &mut [u8],
    stop: &AtomicBool,
) -> Result<bool, String> {
    let mut off = 0usize;
    while off < buf.len() {
        if stop.load(Ordering::SeqCst) {
            return Ok(false);
        }
        match stream.read(&mut buf[off..]) {
            Ok(0) => return Ok(false),
            Ok(n) => off += n,
            Err(e)
                if matches!(
                    e.kind(),
                    ErrorKind::WouldBlock | ErrorKind::TimedOut | ErrorKind::Interrupted
                ) =>
            {
                continue;
            }
            Err(e) => return Err(format!("read uc.print: {e}")),
        }
    }
    Ok(true)
}

struct PrintActiveGuard<'a>(&'a AtomicBool);

impl Drop for PrintActiveGuard<'_> {
    fn drop(&mut self) {
        self.0.store(false, Ordering::SeqCst);
    }
}

pub fn serve_print_stream(
    mut stream: UnixStream,
    prints_dir: &Path,
    stop: &AtomicBool,
    active: &AtomicBool,
) -> Result<usize, String> {
    let _ = stream.set_read_timeout(Some(Duration::from_millis(200)));
    let mut delivered = 0usize;
    while !stop.load(Ordering::SeqCst) {
        let mut nlen_buf = [0u8; 4];
        if !read_exact_or_stop(&mut stream, &mut nlen_buf, stop)? {
            break;
        }
        active.store(true, Ordering::SeqCst);
        let _active_guard = PrintActiveGuard(active);
        let nlen = u32::from_be_bytes(nlen_buf) as usize;
        if nlen > MAX_PRINT_NAME_BYTES {
            return Err(format!("uc.print name length {nlen} exceeds cap"));
        }
        let mut name_buf = vec![0u8; nlen];
        if nlen > 0 && !read_exact_or_stop(&mut stream, &mut name_buf, stop)? {
            break;
        }
        let mut plen_buf = [0u8; 4];
        if !read_exact_or_stop(&mut stream, &mut plen_buf, stop)? {
            break;
        }
        let plen = u32::from_be_bytes(plen_buf) as usize;
        if plen < PDF_MAGIC.len() || plen > MAX_PRINT_PDF_BYTES {
            return Err(format!("uc.print PDF length {plen} invalid"));
        }
        let mut pdf = vec![0u8; plen];
        if !read_exact_or_stop(&mut stream, &mut pdf, stop)? {
            break;
        }
        let raw_name = String::from_utf8_lossy(&name_buf);
        match write_pdf_job(prints_dir, &raw_name, &pdf) {
            Ok(_) => delivered += 1,
            Err(e) => eprintln!("uc-supervisor print job rejected: {e}"),
        }
    }
    Ok(delivered)
}

pub struct PrintWorker {
    stop: Arc<AtomicBool>,
    active: Arc<AtomicBool>,
    handle: Option<JoinHandle<()>>,
}

impl PrintWorker {
    pub fn spawn(print_sock: PathBuf, prints_dir: PathBuf) -> Self {
        let stop = Arc::new(AtomicBool::new(false));
        let active = Arc::new(AtomicBool::new(false));
        let stop_bg = Arc::clone(&stop);
        let active_bg = Arc::clone(&active);
        let handle = std::thread::Builder::new()
            .name("uc-print-bridge".into())
            .spawn(move || {
                let deadline = Instant::now() + Duration::from_secs(30);
                let stream = loop {
                    if stop_bg.load(Ordering::SeqCst) || Instant::now() >= deadline {
                        return;
                    }
                    if print_sock.exists() {
                        if let Ok(s) = UnixStream::connect(&print_sock) {
                            break s;
                        }
                    }
                    std::thread::sleep(Duration::from_millis(100));
                };
                if let Err(e) = serve_print_stream(stream, &prints_dir, &stop_bg, &active_bg) {
                    eprintln!("uc-supervisor print bridge ended: {e}");
                }
            })
            .ok();
        Self {
            stop,
            active,
            handle,
        }
    }

    pub fn active_flag(&self) -> Arc<AtomicBool> {
        Arc::clone(&self.active)
    }
}

impl Drop for PrintWorker {
    fn drop(&mut self) {
        self.stop.store(true, Ordering::SeqCst);
        if let Some(h) = self.handle.take() {
            let _ = h.join();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn pack_frame(name: &str, pdf: &[u8]) -> Vec<u8> {
        let nb = name.as_bytes();
        let mut out = Vec::with_capacity(8 + nb.len() + pdf.len());
        out.extend_from_slice(&(nb.len() as u32).to_be_bytes());
        out.extend_from_slice(nb);
        out.extend_from_slice(&(pdf.len() as u32).to_be_bytes());
        out.extend_from_slice(pdf);
        out
    }

    #[test]
    fn print_bridge_delivers_valid_pdf_and_rejects_bad_magic_and_symlinks() {
        let base = std::env::temp_dir().join(format!("uc-print-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&base);
        let out_dir = base.join("prints");
        fs::create_dir_all(&out_dir).unwrap();

        let (mut tx, rx) = UnixStream::pair().unwrap();
        let sample = b"%PDF-1.7\n%ok\n%%EOF\n";
        tx.write_all(&pack_frame("../../../Invoice #1.pdf", sample)).unwrap();
        tx.write_all(&pack_frame("bad", b"%NOTPDF")).unwrap();
        drop(tx);

        let stop = AtomicBool::new(false);
        let active = AtomicBool::new(false);
        let delivered = serve_print_stream(rx, &out_dir, &stop, &active).unwrap();
        assert_eq!(delivered, 1);
        assert!(!active.load(Ordering::SeqCst));

        let files: Vec<_> = fs::read_dir(&out_dir)
            .unwrap()
            .filter_map(|e| e.ok())
            .collect();
        assert_eq!(files.len(), 1);
        let fname = files[0].file_name().to_string_lossy().into_owned();
        assert!(fname.starts_with("Invoice__1-linux-") && fname.ends_with(".pdf"), "{fname}");
        assert_eq!(fs::read(files[0].path()).unwrap(), sample);

        // Symlink prints_dir must be refused.
        let sym_dir = base.join("sym");
        std::os::unix::fs::symlink(&out_dir, &sym_dir).unwrap();
        assert!(write_pdf_job(&sym_dir, "ok", sample).is_err());

        let _ = fs::remove_dir_all(&base);
    }
}
