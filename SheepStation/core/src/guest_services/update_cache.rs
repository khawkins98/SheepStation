//! Host-configured Sheep Apps channel. The webview and guest supply neither URLs nor pins.
use super::{private, root, write_new};
use sha2::{Digest, Sha256};
use std::{
    ffi::OsStr,
    fs,
    io::{self, Read},
    os::unix::fs::{DirBuilderExt, OpenOptionsExt},
    path::Path,
    process::{Command, Stdio},
};

const SECTOR_BYTES: usize = 2048;
const MAX_DISC_BYTES: usize = 16 * 1024 * 1024;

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
    select_channel(
        std::env::var_os("SHEEPSTATION_UPDATES_URL").as_deref(),
        std::env::var_os("SHEEPSTATION_UPDATES_SHA256").as_deref(),
        option_env!("SHEEPSTATION_BUNDLED_UPDATES_URL")
            .zip(option_env!("SHEEPSTATION_BUNDLED_UPDATES_SHA256")),
    )
}

fn select_channel(
    override_url: Option<&OsStr>,
    override_pin: Option<&OsStr>,
    bundled: Option<(&str, &str)>,
) -> Option<Channel> {
    // A trial endpoint and its pin replace the release pair together. A partial
    // override must never pair a new URL with a different disc's checksum.
    let (url, pin) = match (override_url, override_pin) {
        (None, None) => bundled?,
        (Some(url), Some(pin)) => (url.to_str()?, pin.to_str()?),
        _ => return None,
    };
    let parsed = url::Url::parse(url).ok()?;
    (url.starts_with("https://")
        && parsed.has_host()
        && parsed.username().is_empty()
        && parsed.password().is_none()
        && parsed.fragment().is_none()
        && !url.contains(['\\', '@'])
        && url.bytes().all(|c| c.is_ascii_graphic())
        && pin.len() == 64
        && pin.bytes().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f')))
    .then(|| Channel { url: url.into(), pin: pin.into() })
}

pub fn configured() -> bool {
    channel().is_some()
}

fn read_cached_disc(path: &Path) -> io::Result<Vec<u8>> {
    if !path.is_absolute() || !fs::symlink_metadata(path)?.is_file() {
        return Err(io::Error::other("Choose a local file, not a link."));
    }
    let file = fs::OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
        .open(path)?;
    let metadata = file.metadata()?;
    let size = metadata.len();
    if !metadata.is_file()
        || size == 0
        || size > MAX_DISC_BYTES as u64
        || size % SECTOR_BYTES as u64 != 0
    {
        return Err(io::Error::other("Unexpected disc image size."));
    }
    let mut bytes = Vec::new();
    file.take(size + 1).read_to_end(&mut bytes)?;
    if bytes.len() as u64 != size {
        return Err(io::Error::other("Disc image changed while reading."));
    }
    Ok(bytes)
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
            &MAX_DISC_BYTES.to_string(),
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
        .take((MAX_DISC_BYTES + 4) as u64)
        .read_to_end(&mut data);
    let status = child.wait().map_err(|e| e.to_string())?;
    if result.is_err()
        || !status.success()
        || data.len() < SECTOR_BYTES + 3
        || &data[data.len() - 3..] != b"200"
    {
        return Err("Download failed. Try the cached disc or select a local file.".into());
    }
    data.truncate(data.len() - 3);
    if data.len() > MAX_DISC_BYTES || data.len() % SECTOR_BYTES != 0 {
        return Err("Download failed. Try the cached disc or select a local file.".into());
    }
    Ok(data)
}

impl UpdateSource {
    pub fn read(self) -> Result<Vec<u8>, String> {
        let config = channel().ok_or("Sheep Apps downloads are not configured.")?;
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
                read_cached_disc(&path).map_err(|e| e.to_string())?
            }
        };
        if bytes.is_empty()
            || bytes.len() > MAX_DISC_BYTES
            || bytes.len() % SECTOR_BYTES != 0
            || format!("{:x}", Sha256::digest(&bytes)) != pin
        {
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
    fn bundled_and_override_channels_use_complete_verified_pairs() {
        let bundled_url = "https://example.com/apps/v1/Sheep%20Updates.dsk";
        let bundled_pin = "a".repeat(64);
        let bundled = Some((bundled_url, bundled_pin.as_str()));
        let config = select_channel(None, None, bundled).unwrap();
        assert_eq!((config.url.as_str(), config.pin.as_str()), bundled.unwrap());
        assert!(select_channel(None, None, None).is_none());
        assert!(select_channel(None, None, Some((bundled_url, "invalid"))).is_none());

        let override_url = OsStr::new("https://example.org/trial.dsk");
        let override_pin = "b".repeat(64);
        let pin = OsStr::new(&override_pin);
        let config = select_channel(Some(override_url), Some(pin), bundled).unwrap();
        assert_eq!(config.url, override_url.to_str().unwrap());
        assert_eq!(config.pin, override_pin);
        assert!(select_channel(Some(override_url), None, bundled).is_none());
        assert!(select_channel(None, Some(pin), bundled).is_none());
        assert!(select_channel(Some(OsStr::new("http://example.org/trial.dsk")), Some(pin), bundled).is_none());
    }

    #[test]
    fn rejects_offline_corrupt_and_wrong_layout_without_replacement() {
        let session = super::super::Session::new_in(&std::env::temp_dir()).unwrap();
        let dir = &session.path;
        let path = dir.join("Current.dsk");
        write_new(&path, b"previous").unwrap();
        let bad = vec![0; MAX_DISC_BYTES];
        let pin = format!("{:x}", Sha256::digest(&bad));
        assert!(UpdateSource::Download
            .checked(dir, &pin, || Err("offline".into()))
            .is_err());
        assert!(UpdateSource::Download
            .checked(dir, &pin, || Ok(vec![1; MAX_DISC_BYTES]))
            .is_err());
        assert!(UpdateSource::Download
            .checked(dir, &pin, || Ok(vec![0; MAX_DISC_BYTES - 1]))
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
        let last = damaged.len() - 1;
        damaged[last] ^= 1;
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
