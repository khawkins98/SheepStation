//! Private maintainer channel. The webview and guest supply neither URLs nor pins.
use super::{private, read_image, root, write_new};
use sha2::{Digest, Sha256};
use std::{
    fs,
    io::Read,
    os::unix::fs::DirBuilderExt,
    path::Path,
    process::{Command, Stdio},
};

const SIZE: usize = 8 * 1024 * 1024 + 32768;

#[derive(Clone, Copy, serde::Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum UpdateSource {
    Download,
    Cached,
}

struct Channel {
    url: String,
    pin: String,
}

fn channel() -> Option<Channel> {
    let url = std::env::var("SHEEPSTATION_UPDATES_URL").ok()?;
    let pin = std::env::var("SHEEPSTATION_UPDATES_SHA256").ok()?;
    let parsed = tauri::Url::parse(&url).ok()?;
    (url.starts_with("https://")
        && parsed.has_host()
        && parsed.username().is_empty()
        && parsed.password().is_none()
        && parsed.fragment().is_none()
        && !url.contains(['\\', '@'])
        && url.bytes().all(|c| c.is_ascii_graphic())
        && pin.len() == 64
        && pin.bytes().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f')))
    .then_some(Channel { url, pin })
}

pub fn configured() -> bool {
    channel().is_some()
}

fn download(url: &str) -> Result<Vec<u8>, String> {
    // Older curl versions cannot bound chunked responses with --max-filesize
    // alone. Cap the pipe too and require an exact 200, even for a pinned body.
    let mut curl = Command::new("/usr/bin/curl");
    curl.arg("-q");
    #[cfg(test)]
    if let Some(cert) = std::env::var_os("SHEEP_TEST_LOOPBACK_CA") {
        assert!(url.starts_with("https://127.0.0.1:"));
        curl.arg("--cacert").arg(cert);
    }
    let mut child = curl
        .args([
            "--silent",
            "--globoff",
            "--proto",
            "=https",
            "--connect-timeout",
            "10",
            "--max-time",
            "90",
            "--max-filesize",
            &SIZE.to_string(),
            "--write-out",
            "%{http_code}",
            "--url",
            url,
        ])
        .stdin(Stdio::null())
        .stderr(Stdio::null())
        .stdout(Stdio::piped())
        .spawn()
        .map_err(|e| e.to_string())?;
    let mut data = Vec::new();
    let result = child
        .stdout
        .take()
        .unwrap()
        .take((SIZE + 4) as u64)
        .read_to_end(&mut data);
    let status = child.wait().map_err(|e| e.to_string())?;
    if result.is_err() || !status.success() || data.len() != SIZE + 3 || &data[SIZE..] != b"200" {
        return Err("Download failed. Try the cached disc or select a local file.".into());
    }
    data.truncate(SIZE);
    Ok(data)
}

impl UpdateSource {
    pub fn read(self) -> Result<Vec<u8>, String> {
        let config = channel().ok_or("Private updates are not configured.")?;
        let directory = root()
            .map_err(|e| e.to_string())?
            .with_file_name("Sheep Updates");
        self.checked(&directory, &config.pin, || download(&config.url))
    }

    fn checked(
        self,
        directory: &Path,
        pin: &str,
        fetch: impl FnOnce() -> Result<Vec<u8>, String>,
    ) -> Result<Vec<u8>, String> {
        let path = directory.join("Current.dsk");
        let bytes = match self {
            Self::Download => fetch()?,
            Self::Cached => {
                private(directory, true)
                    .and_then(|_| private(&path, false))
                    .map_err(|_| "No private cached disc. Download a verified copy first.")?;
                read_image(&path, &[8]).map_err(|e| e.to_string())?
            }
        };
        if bytes.len() != SIZE || format!("{:x}", Sha256::digest(&bytes)) != pin {
            return Err("Sheep Updates does not match the configured disc checksum.".into());
        }
        crate::guest_tools::check_updates_disc(&bytes)?;
        if matches!(self, Self::Download) {
            fs::DirBuilder::new()
                .recursive(true)
                .mode(0o700)
                .create(directory)
                .and_then(|_| private(directory, true))
                .map_err(|e| e.to_string())?;
            // Only replace the previous verified image after a complete durable write.
            // Different Macs can refresh the shared cache concurrently.
            let tmp = directory.join(format!(".incoming-{}", super::unique_suffix(std::time::SystemTime::now())));
            write_new(&tmp, &bytes).map_err(|e| e.to_string())?;
            if let Err(e) = fs::rename(&tmp, &path) {
                let _ = fs::remove_file(tmp);
                return Err(e.to_string());
            }
        }
        Ok(bytes)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn rejects_offline_corrupt_and_wrong_layout_without_replacement() {
        let session = super::super::Session::new_in(&std::env::temp_dir()).unwrap();
        let dir = &session.path;
        let path = dir.join("Current.dsk");
        write_new(&path, b"previous").unwrap();
        let bad = vec![0; SIZE];
        let pin = format!("{:x}", Sha256::digest(&bad));
        assert!(UpdateSource::Download
            .checked(dir, &pin, || Err("offline".into()))
            .is_err());
        assert!(UpdateSource::Download
            .checked(dir, &pin, || Ok(vec![1; SIZE]))
            .is_err());
        assert!(UpdateSource::Download
            .checked(dir, &pin, || Ok(bad))
            .is_err());
        assert!(UpdateSource::Cached
            .checked(dir, &pin, || panic!())
            .is_err());
        assert_eq!(fs::read(&path).unwrap(), b"previous");
        fs::remove_file(path).unwrap();
    }
    #[test]
    #[ignore = "requires private HFS media"]
    fn check_private_cache() {
        let bytes = fs::read(std::env::var_os("SHEEP_UPDATES_IMAGE").unwrap()).unwrap();
        let pin = format!("{:x}", Sha256::digest(&bytes));
        let session = super::super::Session::new_in(&std::env::temp_dir()).unwrap();
        let dir = &session.path;
        let stale = dir.join(format!(".incoming-{}", std::process::id()));
        write_new(&stale, b"other attempt").unwrap();
        std::thread::scope(|scope| {
            for _ in 0..2 {
                scope.spawn(|| {
                    UpdateSource::Download.checked(dir, &pin, || Ok(bytes.clone())).unwrap();
                });
            }
        });
        assert_eq!(fs::read(&stale).unwrap(), b"other attempt");
        fs::remove_file(stale).unwrap();
        assert_eq!(
            UpdateSource::Cached
                .checked(dir, &pin, || panic!())
                .unwrap(),
            bytes
        );
        let path = dir.join("Current.dsk");
        let mut damaged = bytes;
        damaged[SIZE - 1] ^= 1;
        fs::write(&path, damaged).unwrap();
        assert!(UpdateSource::Cached
            .checked(dir, &pin, || panic!())
            .is_err());
        fs::remove_file(path).unwrap();
    }

    #[test]
    #[ignore = "requires a local HTTPS fixture and private HFS media"]
    fn check_loopback_disc() {
        let config = channel().unwrap();
        assert!(config.url.starts_with("https://127.0.0.1:"));
        let session = super::super::Session::new_in(&std::env::temp_dir()).unwrap();
        let dir = &session.path;
        let check = |suffix: &str| {
            UpdateSource::Download.checked(dir, &config.pin, || {
                download(&format!("{}{suffix}", config.url))
            })
        };
        let good = check("/valid").unwrap();
        for path in ["/redirect", "/corrupt", "/short", "/oversize", "/missing"] {
            assert!(check(path).is_err(), "{path}");
            assert!(
                UpdateSource::Cached
                    .checked(dir, &config.pin, || panic!())
                    .unwrap()
                    == good
            );
        }
        fs::remove_file(dir.join("Current.dsk")).unwrap();
    }
}
