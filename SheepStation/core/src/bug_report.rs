use serde_json::Value;
use std::collections::HashSet;
use std::fs;
use std::io::{self, Seek, Write};
use std::path::Path;
use std::sync::OnceLock;
use zip::{write::SimpleFileOptions, ZipWriter};

const REDACTED: &str = "<redacted-path>";
const FRAMES: &[(char, char)] = &[
    ('\'', '\''),
    ('"', '"'),
    ('<', '>'),
    ('(', ')'),
    ('[', ']'),
    ('{', '}'),
];
// Free-form logs mix host paths with guest paths, URLs and slash-separated settings.
// Recognize conventional host roots and the actual paths supplied to this report.
const HOST_ROOTS: &[&str] = &[
    "/Users",
    "/Volumes",
    "/Applications",
    "/Library",
    "/System/Volumes/Data",
    "/private",
    "/tmp",
    "/var",
    "/opt",
    "/usr",
    "/home",
    "/dev",
];

pub struct Report<'a> {
    pub vm_dir: &'a Path,
    pub home: Option<&'a Path>,
    pub profile: Value,
    pub inspector: Option<Value>,
    pub environment: &'a str,
    pub emulator: Option<&'a str>,
    pub ui_screenshot: Option<&'a [u8]>,
}

/// Short plain-text summary for pasting into an issue: the report's sanitized environment plus the
/// Mac's version, graphics, memory and machine type.
///
/// Built from named fields, not by redacting a whole profile, so a new profile field cannot leak
/// into a clipboard. The Mac's name is left out because people name Macs after themselves.
pub fn summary(environment: &str, home: Option<&Path>, profile: &crate::vm::VmProfile) -> String {
    let paths: Vec<String> = home
        .map(|home| home.to_string_lossy().trim_end_matches('/').to_string())
        .filter(|home| !home.is_empty())
        .into_iter()
        .collect();
    // Only SheepStation Display stores its name; the other adapters live in older flags. The
    // error text is dropped because it can repeat whatever was in the file.
    let graphics = match crate::vm::resolve_graphics_adapter(profile) {
        Ok(crate::vm::GraphicsAdapter::Default) => "Standard Display",
        Ok(crate::vm::GraphicsAdapter::Rage128) => "ATI Rage 128 Pro",
        Ok(crate::vm::GraphicsAdapter::R100) => "ATI Radeon R100",
        Ok(crate::vm::GraphicsAdapter::Sheepstation) => "SheepStation Display",
        Err(_) => "conflicting or unknown setting",
    };
    let mut text = environment.trim_end().to_string();
    text.push_str(&format!(
        "\nMac OS target: {}\nMac OS last seen: {}\nMachine: {}\nGraphics (saved setting): {}\nMac memory (saved setting): {} MB\n",
        profile.os_target.as_deref().unwrap_or("not set"),
        profile.os_version.as_deref().unwrap_or("not recorded"),
        profile.machine_target,
        graphics,
        profile.ram_mb,
    ));
    // Belt and braces: these strings come from an editable library file.
    redact_text(&text, &paths)
}

fn visit_strings(value: &mut Value, visit: &mut impl FnMut(&mut String)) {
    match value {
        Value::String(value) => visit(value),
        Value::Array(values) => values
            .iter_mut()
            .for_each(|value| visit_strings(value, visit)),
        Value::Object(values) => values
            .values_mut()
            .for_each(|value| visit_strings(value, visit)),
        _ => {}
    }
}

fn absolute_path(value: &str) -> Option<&str> {
    let value = value.trim_start().trim_start_matches('*');
    let value = match value.chars().next() {
        Some(quote @ ('\'' | '"')) => {
            let unwrapped = &value[1..];
            unwrapped.strip_suffix(quote).unwrap_or(unwrapped)
        }
        _ => value,
    };
    value.starts_with('/').then_some(value)
}

fn host_path_prefix_len(path: &str, paths: &[String]) -> Option<usize> {
    paths
        .iter()
        .filter(|known| path.starts_with(known.as_str()))
        .map(String::len)
        .max()
        .or_else(|| {
            HOST_ROOTS.iter().find_map(|root| {
                let tail = path.strip_prefix(root)?;
                tail.chars()
                    .next()
                    .is_none_or(|ch| {
                        ch.is_whitespace()
                            || matches!(ch, '/' | ';')
                            || FRAMES.iter().any(|&(_, close)| close == ch)
                    })
                    .then_some(root.len())
            })
        })
}

fn frame(previous: Option<char>) -> Option<(char, char)> {
    FRAMES
        .iter()
        .copied()
        .find(|&(open, _)| Some(open) == previous)
}

fn web_url_end(value: &str, closing: Option<char>) -> Option<usize> {
    let scheme = ["http://", "https://"].into_iter().find(|scheme| {
        value
            .get(..scheme.len())
            .is_some_and(|start| start.eq_ignore_ascii_case(scheme))
    })?;
    // A semicolon within a web URL is part of the token, even before a segment
    // spelled like a host root. A surrounding frame can end the URL before a list.
    // The brackets around an IPv6 authority belong to the URL itself.
    let tail = &value[scheme.len()..];
    let address_len = tail
        .strip_prefix('[')
        .and_then(|host| host.split_once(']'))
        .filter(|(host, _)| host.parse::<std::net::Ipv6Addr>().is_ok())
        .map_or(0, |(host, _)| host.len() + 2);
    let end = tail[address_len..].find(|ch: char| ch.is_whitespace() || Some(ch) == closing);
    Some(end.map_or(value.len(), |index| scheme.len() + address_len + index))
}

fn path_end(path: &str, minimum: usize, closing: Option<char>, paths: &[String]) -> usize {
    // Consume every byte of the longest known spelling before looking for syntax.
    // For framed values, the first closing delimiter after that prefix ends this
    // value. Later delimiters can belong to other fields on the same line.
    let tail = &path[minimum..];
    if let Some(closing) = closing {
        return tail
            .find(closing)
            .map_or(path.len(), |index| minimum + index);
    }

    // An unquoted path can legally contain both " key=value" and punctuation after an
    // exact configured prefix. Only split a semicolon list if the next path is also
    // recognized and will be masked. Otherwise redact the whole ambiguous tail.
    tail.match_indices(';')
        .find(|&(index, _)| {
            let next = tail[index + 1..]
                .trim_start()
                .trim_start_matches(|ch| frame(Some(ch)).is_some());
            host_path_prefix_len(next, paths).is_some()
        })
        .map_or(path.len(), |(index, _)| minimum + index)
}

const CANNOT_OPEN: &str = "WARNING: Cannot open ";

fn cannot_open_reason(line: &str) -> Option<&str> {
    let (path, reason) = line
        .strip_prefix(CANNOT_OPEN)?
        .strip_suffix(')')?
        .rsplit_once(" (")?;
    if !path.starts_with('/') {
        return None;
    }

    // sys_unix.cpp prints the raw filename followed by strerror(errno). Accept the
    // host's errno messages so a bare parenthesized filename suffix stays private.
    // macOS and Linux both assign their filesystem errno values within this range.
    is_errno_reason(reason).then_some(reason)
}

fn is_errno_reason(reason: &str) -> bool {
    static ERRNO_REASONS: OnceLock<HashSet<String>> = OnceLock::new();
    let reasons = ERRNO_REASONS.get_or_init(|| {
        (1..=255)
            .filter_map(|errno| {
                io::Error::from_raw_os_error(errno)
                    .to_string()
                    .rsplit_once(" (os error ")
                    .map(|(message, _)| message.to_string())
            })
            .collect()
    });
    reasons.contains(reason)
}

fn redact_text(text: &str, paths: &[String]) -> String {
    let mut redacted = String::with_capacity(text.len());
    for line in text.split_inclusive('\n') {
        let body = line.trim_end_matches(['\r', '\n']);
        redact_line(body, paths, &mut redacted);
        redacted.push_str(&line[body.len()..]);
    }
    redacted
}

fn redact_line(mut line: &str, paths: &[String], output: &mut String) {
    if let Some(reason) = cannot_open_reason(line) {
        output.push_str(CANNOT_OPEN);
        output.push_str(REDACTED);
        output.push_str(" (");
        output.push_str(reason);
        output.push(')');
        return;
    }
    if let Some((before, after)) = vde_failure_endpoint_frame(line) {
        output.push_str(before);
        output.push_str(REDACTED);
        output.push_str(after);
        return;
    }
    // LoadPrefsFromStream echoes the whole saved value. A retained launch log
    // can predate the current prefs, so this field is its own path evidence.
    if let Some(endpoint) = line
        .strip_prefix("  ether = ")
        .and_then(absolute_vde_endpoint)
    {
        output.push_str(&line[..line.len() - endpoint.len()]);
        output.push_str(REDACTED);
        return;
    }

    while let Some((index, end, redact)) =
        line.match_indices(['/', 'h', 'H'])
            .find_map(|(index, token)| {
                let prefix = &line[..index];
                let value = &line[index..];
                let previous = prefix.chars().next_back();
                let value_frame = frame(previous);
                if !previous.is_none_or(|ch| {
                    ch.is_whitespace() || matches!(ch, '=' | ':' | ',' | ';' | '*')
                }) && value_frame.is_none()
                    && !prefix.ends_with("file://")
                {
                    return None;
                }

                let closing = value_frame.map(|(_, close)| close);
                if token != "/" {
                    return web_url_end(value, closing).map(|end| (index, end, false));
                }
                let minimum = host_path_prefix_len(value, paths)?;
                Some((index, path_end(value, minimum, closing, paths), true))
            })
    {
        if redact {
            output.push_str(&line[..index]);
            output.push_str(REDACTED);
        } else {
            output.push_str(&line[..index + end]);
        }
        line = &line[index + end..];
    }
    output.push_str(line);
}

fn vde_failure_endpoint_frame(line: &str) -> Option<(&str, &str)> {
    // The engine prints the endpoint unquoted. Match the fixed diagnostic in
    // stderr and in the inspector's detail, and preserve the errno and remedy.
    let detail = line
        .strip_prefix("VDE-NET state=open-failed ")
        .unwrap_or(line);
    let value = detail.strip_prefix("VDE Bridge could not connect to ")?;
    if !value.starts_with('/') {
        return None;
    }
    let summary = value.strip_suffix(concat!(
        "). Start the switch or check the configured endpoint and its permissions. ",
        "Shut down this Mac if it is still running, then start it again."
    ))?;
    let (endpoint, reason) = summary.rsplit_once(" (")?;
    if reason != "switch unavailable" && !is_errno_reason(reason) {
        return None;
    }
    let start = line.len() - value.len();
    Some((&line[..start], &value[endpoint.len()..]))
}

fn prefs_entry(line: &str) -> Option<(&str, &str)> {
    let line = line.trim_start();
    if line.starts_with(['#', ';']) {
        return None;
    }
    let split = line.find(char::is_whitespace)?;
    Some((&line[..split], line[split..].trim_start()))
}

fn extfs_root_spec_path(value: &str) -> Option<&str> {
    let rest = value.strip_prefix("ro:").unwrap_or(value);
    if rest.starts_with('/') {
        return Some(rest);
    }
    rest.split_once('=')
        .map(|(_, path)| path)
        .filter(|path| path.starts_with('/'))
}

fn prefs_path_value<'a>(key: &str, value: &'a str) -> &'a str {
    // The ether selector passes the literal suffix of vde: to libvdeplug.
    if key == "extfs_root" {
        return extfs_root_spec_path(value).unwrap_or(value);
    }
    if key != "ether" {
        return value;
    }
    absolute_vde_endpoint(value).unwrap_or(value)
}

fn absolute_vde_endpoint(value: &str) -> Option<&str> {
    value
        .strip_prefix("vde:")
        .filter(|endpoint| endpoint.starts_with('/') && !endpoint.contains("://"))
}

fn redact_prefs(prefs: &str, paths: &[String]) -> String {
    let mut redacted = String::with_capacity(prefs.len());
    for line in prefs.split_inclusive('\n') {
        let body = line.trim_end_matches(['\r', '\n']);
        if let Some(value) = prefs_entry(body)
            .map(|(key, value)| prefs_path_value(key, value))
            .filter(|value| absolute_path(value).is_some())
        {
            redacted.push_str(&body[..body.len() - value.len()]);
            // SheepShaver's leading '*' on media values requests read-only access.
            if value.starts_with('*') {
                redacted.push('*');
            }
            redacted.push_str(REDACTED);
        } else {
            redact_line(body, paths, &mut redacted);
        }
        redacted.push_str(&line[body.len()..]);
    }
    redacted
}

pub fn graphics_route_report(log: &str) -> String {
    let config = log.lines().find(|line| line.starts_with("CONFIG-FP:"));
    let startup = log
        .lines()
        .find(|line| line.starts_with("[ATI-HOST-3D] requested="));
    let completion = log
        .lines()
        .rev()
        .find(|line| line.starts_with("[ATI-PRIM-SINK]"));
    let mut report = String::from(
        "Graphics route evidence from last_run.log. Host paths may be redacted.\nCONFIG-FP is resolved policy; ATI completion counters prove renderer liveness.\n",
    );
    for line in [config, startup, completion].into_iter().flatten() {
        report.push_str(line);
        report.push('\n');
    }
    if config.is_none() {
        report.push_str("UNMEASURED: last_run.log has no CONFIG-FP route identity.\n");
    }
    report
}

fn write_member<W: Write + Seek>(
    zip: &mut ZipWriter<W>,
    name: &str,
    data: &[u8],
) -> zip::result::ZipResult<()> {
    zip.start_file(name, SimpleFileOptions::default())?;
    zip.write_all(data)?;
    Ok(())
}

impl Report<'_> {
    pub fn write_zip<W: Write + Seek>(mut self, writer: W) -> zip::result::ZipResult<W> {
        // A missing or unreadable optional source should not prevent collecting the others.
        let prefs = fs::read(self.vm_dir.join("prefs")).ok();
        let prefs = prefs.as_deref().map(String::from_utf8_lossy);
        let last_log = self.vm_dir.join("last_run.log");
        // Managed runs may live outside the VM bundle under a custom slot root. Keep the
        // target we opened so its path and adjacent run files can be recognized in the text.
        let log_path = fs::read_link(&last_log)
            .map(|target| self.vm_dir.join(target))
            .unwrap_or(last_log);
        let log = fs::read(&log_path).ok();

        let mut paths = Vec::new();
        let mut remember = |value: &str| {
            if let Some(path) = absolute_path(value) {
                let path = path.trim_end_matches('/');
                // A root-only value (e.g. ExtFS '/') cannot identify a logged path.
                if !path.is_empty() {
                    paths.push(path.to_string());
                }
            }
        };
        remember(&self.vm_dir.to_string_lossy());
        if let Some(home) = self.home {
            remember(&home.to_string_lossy());
        }
        if let Some(emulator) = self.emulator {
            remember(emulator);
        }
        let canonical_log = log_path.canonicalize().ok();
        for path in [Some(log_path.as_path()), canonical_log.as_deref()]
            .into_iter()
            .flatten()
        {
            remember(&path.to_string_lossy());
            if let Some(parent) = path.parent() {
                remember(&parent.to_string_lossy());
            }
        }
        visit_strings(&mut self.profile, &mut |value| remember(value));
        if let Some(prefs) = &prefs {
            for (key, value) in prefs.lines().filter_map(prefs_entry) {
                remember(prefs_path_value(key, value));
            }
        }
        paths.sort_unstable();
        paths.dedup();

        let mut zip = ZipWriter::new(writer);
        // Write only the report's fixed members. No unredacted staging files or prior
        // report contents can be picked up by a directory scan.
        visit_strings(&mut self.profile, &mut |value| {
            *value = if absolute_path(value).is_some() {
                REDACTED.to_string()
            } else {
                redact_text(value, &paths)
            };
        });
        write_member(
            &mut zip,
            "vm-profile.json",
            &serde_json::to_vec_pretty(&self.profile).map_err(io::Error::other)?,
        )?;
        if let Some(prefs) = prefs {
            write_member(
                &mut zip,
                "prefs.txt",
                redact_prefs(&prefs, &paths).as_bytes(),
            )?;
        }
        if let Some(log) = log {
            let log = redact_text(&String::from_utf8_lossy(&log), &paths);
            write_member(&mut zip, "last_run.log", log.as_bytes())?;
            write_member(
                &mut zip,
                "graphics-route.txt",
                graphics_route_report(&log).as_bytes(),
            )?;
        }
        if let Some(mut inspector) = self.inspector {
            visit_strings(&mut inspector, &mut |value| {
                *value = redact_text(value, &paths)
            });
            write_member(
                &mut zip,
                "inspector-stats.json",
                &serde_json::to_vec_pretty(&inspector).map_err(io::Error::other)?,
            )?;
        }
        let mut environment = redact_text(self.environment, &paths);
        if let Some(emulator) = self.emulator {
            let emulator = if absolute_path(emulator).is_some() {
                REDACTED
            } else {
                emulator
            };
            environment.push_str(&format!("Emulator: {emulator}\n"));
        }
        write_member(&mut zip, "environment.txt", environment.as_bytes())?;
        if let Ok(screenshot) = fs::read(self.vm_dir.join("screenshot.png")) {
            write_member(&mut zip, "guest-screen.png", &screenshot)?;
        }
        if let Some(screenshot) = self.ui_screenshot {
            write_member(&mut zip, "ui-screenshot.png", screenshot)?;
        }
        zip.finish()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;
    use std::collections::BTreeMap;
    use std::io::{Cursor, Read};

    #[test]
    #[cfg(unix)]
    fn bug_report_zip_redacts_every_text_member_and_keeps_source_files() {
        let vm_dir = std::env::temp_dir().join(format!(
            "sheep-report-test-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        fs::create_dir(&vm_dir).unwrap();
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(vm_dir.clone());

        let home = "/custom/Redaction Tést";
        let rom = "/custom/Redaction Tést/Private ROM.rom";
        let disk = r#"/Volumes/Example Médias/Project "Orchid"\Boot.dsk"#;
        let source = "/storage/Import Origïn/Private Disk.dsk";
        let prefs_only = "/archive/Config Clïent/Custom Folder";
        let unknown_log_path = "/private/var/Redaction Trial/Unknown Recipient";
        let emulator = "/build/Local Tëst/SheepShaver";
        let configured_prefix = "/archive/Prefïx Project";
        let rooted_angle = "/Users/Angle Identity Médias/Private.dsk";
        let angled_filename = "/Volumes/Synthetic Home/Project> Private.dsk";
        let left = "/Volumes/Synthetic Home/Left.dsk";
        let right = "/Volumes/Synthetic Home/Right.dsk";
        let separate = "/Volumes/Synthetic Home/Separate Secret.dsk";
        let quoted_filename = "/archive/Trailing Quote Secret.dsk'";
        let guide = "https://example.invalid/guide";
        let web_url = "https://example.invalid/a;/Users/tutorial.html";
        let ipv6_url = "https://[::1]/a;/Users/tutorial.html";
        let angle_line = format!("angle=<{rooted_angle}> count=83");
        let list_line = format!("media={configured_prefix};{disk}");
        let mut review_lines = format!(
            "{angle_line}\nconfigured=<{disk}> engine=jit\n{list_line}\n\
             WARNING: Cannot open {configured_prefix} (Parenthetical Secret) (Permission denied)\n\
             WARNING: Cannot open {configured_prefix} (Reason-Like Secret)\n\
             quoted='{configured_prefix}' count=83\n\
             angle=<{angled_filename}>, count=83\n\
             quoted='{left}' count=83 next='{right}' mode=read-only\n\
             quoted='{quoted_filename}' count=84\n\
             url={web_url} status=200\n\
             url='{web_url}';{left};{right}\n\
             url=[{guide}];{separate} status=200\n\
             url=[{ipv6_url}];[{separate}] status=200\n"
        );
        let mut frame_controls = Vec::new();
        for (open, close) in [
            ('\'', '\''),
            ('"', '"'),
            ('<', '>'),
            ('(', ')'),
            ('[', ']'),
            ('{', '}'),
        ] {
            review_lines.push_str(&format!(
                "url={open}{web_url}{close};{open}{separate}{close} status=200\n\
                 mounted={open}{separate}{close} count=83\n"
            ));
            frame_controls.push(format!(
                "url={open}{web_url}{close};{open}{REDACTED}{close} status=200\n"
            ));
            frame_controls.push(format!("mounted={open}{REDACTED}{close} count=83\n"));
        }
        for suffix in [
            " Client=Field Secret.dsk",
            ",Comma Secret.dsk",
            ":Colon Secret.dsk",
            ")Paren Secret.dsk",
            "]Bracket Secret.dsk",
            ";Semicolon Secret.dsk",
            ">Angle Suffix Secret.dsk",
            "'Quote Secret.dsk'",
            "\"Double Quote Secret.dsk\"",
        ] {
            review_lines.push_str(&format!("[PATH] image={configured_prefix}{suffix}\n"));
        }
        let manifest = json!({
            "id": "test-mac", "name": "Regression Mac",
            "rom_path": rom, "ram_mb": 256, "screen": "win/800/600",
            "disk_paths": [disk, "relative/work.dsk", configured_prefix, angled_filename, left, right, separate],
            "cd_path": "",
            "rom_override": quoted_filename,
            "shared_disk_warning": format!("Selected {disk}\n{review_lines}"),
            "media_rom": {
                "path": rom, "family": "v02.28", "asset": "test-rom",
                "sha256": "synthetic-hash", "md5": "synthetic-md5",
                "source_path": source, "source_size": 1024, "source_mtime_ns": 10,
                "filesystem": "hfs", "catalog_path": "System Folder:Mac OS ROM"
            },
            "writable_volumes": [{
                "path": disk, "kind": "local", "label": "Work Disk",
                "handover_dir": "/archive/Separate Handover/Private Folder"
            }]
        });
        let manifest_bytes = serde_json::to_vec(&manifest).unwrap();
        fs::write(vm_dir.join("profile.json"), &manifest_bytes).unwrap();
        let profile: crate::vm::VmProfile =
            serde_json::from_slice(&fs::read(vm_dir.join("profile.json")).unwrap()).unwrap();

        let endpoint = "/switches/private-project/control";
        let alternate = "/switches/Private Project (stage);control";
        let previous_endpoint = "/switches/Past Project (stage);control";
        let previous_echo = format!("  ether = vde:{previous_endpoint}");
        let vde_failure = format!(
            "VDE Bridge could not connect to {endpoint} (Permission denied). \
             Start the switch or check the configured endpoint and its permissions. \
             Shut down this Mac if it is still running, then start it again."
        );
        let base_prefs = format!(
            "rom {rom}\r\ndisk *{disk}\r\ndisk relative/work.dsk\r\nextfs {prefs_only}\r\nscreen win/800/600\r\n# last export {unknown_log_path}\r\n"
        );
        let mut prefs = base_prefs.clone();
        prefs.push_str(&format!(
            "ether vde:{alternate}\r\nether\tvde:{endpoint}\r\n\
             # ether vde:/switches/comment-control\r\nextfs vde:/switches/other-key\r\n\
             ether vde\r\nether vde:relative/switch\r\nether vde:vxvde://host/switch\r\n"
        ));
        for line in review_lines.lines() {
            prefs.push_str(&format!("# {line}\r\n"));
        }
        fs::write(vm_dir.join("prefs"), &prefs).unwrap();
        let target = Path::new("logs/boot.log");
        let log_path = vm_dir.join(target);
        let mut log = format!(
            "CONFIG-FP: ticks=40 rom=v02.28 disk=\"{disk}\" engine=jit\n\
             [ATI-HOST-3D] requested=auto platform=metal resolved=metal {angle_line} {list_line}\n\
             [ATI-PRIM-SINK] handled=7 route=metal image={configured_prefix} Client=Field Secret.dsk\n\
             [WARN] launch failed at {unknown_log_path}\n\
             [WARN] host home {home}\n\
             [WARN] vm folder {}\n\
             log=\"{}\" blocks=83\n\
             [READY] guest=/cpus/PowerPC,750@0 display=win/800/600 pc=0x50000000\n\
             \x20 ether = vde:{alternate}\n\
             {previous_echo}\n\
             \x20\x20ether = vde:relative/switch\n\
             \x20\x20ether = vde:vxvde://host/switch\n\
             [NOTE] ether = vde:/switches/unanchored-control\n\
             VDE-NET state=open-failed {vde_failure}\n\
             {review_lines}",
            vm_dir.display(),
            log_path.display(),
        )
        .into_bytes();
        log.extend_from_slice(b"[WARN] legacy byte \xff survived\n");
        fs::create_dir(vm_dir.join("logs")).unwrap();
        fs::write(&log_path, &log).unwrap();
        std::os::unix::fs::symlink(target, vm_dir.join("last_run.log")).unwrap();
        fs::write(vm_dir.join("screenshot.png"), b"guest fixture").unwrap();

        let inspector = json!({
            "stats": {"blocks": "83"},
            "log_tail": [format!("disk={disk}"), format!("rom={rom}"), "[READY]", review_lines, previous_echo],
            "vdeLaunch": {"launchId": 4, "detail": vde_failure},
            "signals": [{"kind": "WARN", "payload": format!("Invalid input: {unknown_log_path}")}]
        });
        let writer = Report {
            vm_dir: &vm_dir,
            home: Some(Path::new(home)),
            profile: serde_json::to_value(&profile).unwrap(),
            inspector: Some(inspector.clone()),
            environment: &format!("OS: macos\nArch: aarch64\nReport issues at: https://example.invalid/project/issues\n{review_lines}"),
            emulator: Some(emulator),
            ui_screenshot: Some(b"UI fixture"),
        }
        .write_zip(Cursor::new(Vec::new()))
        .unwrap();
        let mut archive = zip::ZipArchive::new(writer).unwrap();
        assert_eq!(archive.len(), 8);
        let mut entries = BTreeMap::new();
        for name in [
            "vm-profile.json",
            "prefs.txt",
            "last_run.log",
            "graphics-route.txt",
            "inspector-stats.json",
            "environment.txt",
        ] {
            let mut text = String::new();
            archive
                .by_name(name)
                .unwrap()
                .read_to_string(&mut text)
                .unwrap();
            assert!(text.contains(REDACTED), "{name}");
            for identity in [
                "Redaction Tést",
                "Example Médias",
                "Orchid",
                "Import Origïn",
                "Config Clïent",
                "Unknown Recipient",
                "Local Tëst",
                "Separate Handover",
                "Prefïx Project",
                "Angle Identity Médias",
                "Synthetic Home",
                "Private.dsk",
                "private-project",
                "Private Project (stage);control",
                "Past Project (stage);control",
                " Secret",
                vm_dir.to_str().unwrap(),
            ] {
                assert!(!text.contains(identity), "{name} exposed {identity}");
            }
            entries.insert(name, text);
        }

        let exported: Value = serde_json::from_str(&entries["vm-profile.json"]).unwrap();
        assert_eq!(
            exported["disk_paths"],
            json!([
                REDACTED,
                "relative/work.dsk",
                REDACTED,
                REDACTED,
                REDACTED,
                REDACTED,
                REDACTED
            ])
        );
        assert_eq!(exported["media_rom"]["sha256"], "synthetic-hash");
        assert_eq!(
            exported["media_rom"]["catalog_path"],
            "System Folder:Mac OS ROM"
        );
        assert_eq!(exported["ram_mb"], 256);
        assert!(entries["prefs.txt"].starts_with(concat!(
            "rom <redacted-path>\r\ndisk *<redacted-path>\r\ndisk relative/work.dsk\r\n",
            "extfs <redacted-path>\r\nscreen win/800/600\r\n# last export <redacted-path>\r\n"
        )));
        assert!(entries["last_run.log"].contains("legacy byte \u{fffd} survived"));
        assert!(entries["prefs.txt"].contains(
            "ether vde:<redacted-path>\r\nether\tvde:<redacted-path>\r\n\
             # ether vde:/switches/comment-control\r\nextfs vde:/switches/other-key\r\n\
             ether vde\r\nether vde:relative/switch\r\nether vde:vxvde://host/switch\r\n"
        ));
        let safe_failure = concat!(
            "VDE Bridge could not connect to <redacted-path> (Permission denied). ",
            "Start the switch or check the configured endpoint and its permissions. ",
            "Shut down this Mac if it is still running, then start it again."
        );
        assert!(entries["last_run.log"].contains("ether = vde:<redacted-path>\n"));
        assert!(entries["last_run.log"].contains(concat!(
            "  ether = vde:<redacted-path>\n",
            "  ether = vde:relative/switch\n",
            "  ether = vde:vxvde://host/switch\n",
            "[NOTE] ether = vde:/switches/unanchored-control\n"
        )));
        assert!(entries["last_run.log"]
            .contains(&format!("VDE-NET state=open-failed {safe_failure}\n")));
        let exported_inspector: Value =
            serde_json::from_str(&entries["inspector-stats.json"]).unwrap();
        assert_eq!(exported_inspector["vdeLaunch"]["detail"], safe_failure);
        assert_eq!(exported_inspector["vdeLaunch"]["launchId"], 4);
        assert_eq!(
            exported_inspector["log_tail"][4],
            "  ether = vde:<redacted-path>"
        );
        assert!(entries["last_run.log"].contains("log=\"<redacted-path>\" blocks=83"));
        assert!(entries["last_run.log"]
            .contains("[READY] guest=/cpus/PowerPC,750@0 display=win/800/600 pc=0x50000000"));
        assert!(entries["graphics-route.txt"].contains("disk=\"<redacted-path>\" engine=jit"));
        assert!(entries["graphics-route.txt"].contains("angle=<<redacted-path>> count=83"));
        assert!(entries["graphics-route.txt"].contains("media=<redacted-path>;<redacted-path>"));
        assert!(entries["graphics-route.txt"].contains("handled=7 route=metal"));
        let exported_inspector: Value =
            serde_json::from_str(&entries["inspector-stats.json"]).unwrap();
        assert_eq!(exported_inspector["stats"], inspector["stats"]);
        assert_eq!(exported_inspector["log_tail"][2], "[READY]");
        let inspector_log = exported_inspector["log_tail"][3].as_str().unwrap();
        for log in [entries["last_run.log"].as_str(), inspector_log] {
            assert!(log.contains("WARNING: Cannot open <redacted-path> (Permission denied)\n"));
            assert!(log.contains("WARNING: Cannot open <redacted-path>\n"));
            assert!(log.contains("quoted='<redacted-path>' count=83\n"));
            assert!(log.contains("configured=<<redacted-path>> engine=jit\n"));
            assert!(log.contains("angle=<<redacted-path>>, count=83\n"));
            assert!(log.contains(
                "quoted='<redacted-path>' count=83 next='<redacted-path>' mode=read-only\n"
            ));
            assert!(log.contains("quoted='<redacted-path>' count=84\n"));
            assert!(log.contains(&format!("url={web_url} status=200\n")));
            assert!(log.contains(&format!(
                "url='{web_url}';<redacted-path>;<redacted-path>\n"
            )));
        }
        for text in [
            entries["last_run.log"].as_str(),
            inspector_log,
            entries["environment.txt"].as_str(),
        ] {
            assert!(text.contains(&format!("url=[{guide}];<redacted-path>\n")));
            assert!(text.contains(&format!("url=[{ipv6_url}];[<redacted-path>] status=200\n")));
            for expected in &frame_controls {
                assert!(
                    text.contains(expected),
                    "missing framed control {expected:?}"
                );
            }
        }
        for member in [
            "vm-profile.json",
            "prefs.txt",
            "last_run.log",
            "environment.txt",
        ] {
            assert!(
                entries[member].contains("angle=<<redacted-path>> count=83"),
                "{member}"
            );
        }
        assert!(entries["environment.txt"].contains("https://example.invalid/project/issues"));
        assert!(entries["environment.txt"].contains("Emulator: <redacted-path>"));
        for (name, expected) in [
            ("guest-screen.png", "guest fixture"),
            ("ui-screenshot.png", "UI fixture"),
        ] {
            let mut screenshot = String::new();
            archive
                .by_name(name)
                .unwrap()
                .read_to_string(&mut screenshot)
                .unwrap();
            assert_eq!(screenshot, expected);
        }

        assert_eq!(
            fs::read(vm_dir.join("profile.json")).unwrap(),
            manifest_bytes
        );
        assert_eq!(fs::read_to_string(vm_dir.join("prefs")).unwrap(), prefs);
        assert_eq!(fs::read_link(vm_dir.join("last_run.log")).unwrap(), target);
        assert_eq!(fs::read(vm_dir.join(target)).unwrap(), log);
    }

    #[test]
    fn bug_report_text_distinguishes_host_paths_from_other_slashes() {
        let known = vec!["/custom/Private Home".to_string()];
        let input = concat!(
            "home='/custom/Private Home';/custom/Private Home\r\n",
            "url=https://example.invalid/Users/guide file=file:///Users/Another User/file name\n",
            "volume=/VolumesBackup device=/cpus/PowerPC,750@0\n",
            "sibling=/custom/Private Homeward\n",
            "home_child=/custom/Private Home/Private Folder"
        );
        assert_eq!(
            redact_text(input, &known),
            concat!(
                "home='<redacted-path>';<redacted-path>\r\n",
                "url=https://example.invalid/Users/guide file=file://<redacted-path>\n",
                "volume=/VolumesBackup device=/cpus/PowerPC,750@0\n",
                "sibling=<redacted-path>\n",
                "home_child=<redacted-path>"
            )
        );
    }

    #[test]
    fn redact_prefs_redacts_extfs_root_paths_and_preserves_ro_label_prefix() {
        let prefs = concat!(
            "extfs false\n",
            "extfs_root /Users/secret/Drop Box\n",
            "extfs_root ro:/Users/secret/Music\n",
            "extfs_root ro:Archive=/Users/secret/Old Stuff\n",
        );
        let redacted = redact_prefs(prefs, &[]);
        assert_eq!(
            redacted,
            concat!(
                "extfs false\n",
                "extfs_root <redacted-path>\n",
                "extfs_root ro:<redacted-path>\n",
                "extfs_root ro:Archive=<redacted-path>\n",
            )
        );
    }

    #[test]
    fn summary_names_the_setup_without_paths_or_the_mac_name() {
        let profile: crate::vm::VmProfile = serde_json::from_value(json!({
            "id": "test-mac", "name": "Sam Example's Mac",
            "rom_path": "/Users/sam/Private ROMs/rom.bin", "ram_mb": 512, "screen": "win/800/600",
            "disk_paths": ["/Volumes/Secret/disk.dsk"], "cd_path": "/Users/sam/secret.iso",
            "os_target": "macos922", "machine_target": "newworld",
            // A hand-edited library file must not smuggle a path through a shown field.
            "graphics_adapter": "/Users/sam/adapter"
        }))
        .unwrap();
        assert_eq!(
            summary("OS: macos\nmacOS: 27.0\n", Some(Path::new("/Users/sam")), &profile),
            "OS: macos\nmacOS: 27.0\nMac OS target: macos922\nMac OS last seen: not recorded\n\
             Machine: newworld\nGraphics (saved setting): conflicting or unknown setting\n\
             Mac memory (saved setting): 512 MB\n"
        );
    }

    #[test]
    fn summary_names_every_graphics_adapter() {
        use crate::vm::GraphicsAdapter as Adapter;
        let mut profile: crate::vm::VmProfile = serde_json::from_value(json!({
            "id": "test-mac", "name": "Test", "rom_path": "", "ram_mb": 256, "screen": "win/800/600",
            "disk_paths": [], "cd_path": "", "machine_target": "newworld", "os_version": "9.2.2"
        }))
        .unwrap();
        for (adapter, name) in [
            (Adapter::Default, "Standard Display"),
            (Adapter::Rage128, "ATI Rage 128 Pro"),
            (Adapter::R100, "ATI Radeon R100"),
            (Adapter::Sheepstation, "SheepStation Display"),
        ] {
            adapter.apply_to_profile(&mut profile);
            let text = summary("OS: macos\n", None, &profile);
            assert!(text.contains(&format!("Graphics (saved setting): {name}\n")), "{text}");
            assert!(text.contains("Mac OS last seen: 9.2.2\n"), "{text}");
        }
    }
}
