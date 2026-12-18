//! Keeps this program and the interface changes up to date from your server. The server publishes a signed list
//! of files; the ones that differ are downloaded, checked and swapped in, with the previous ones kept beside them.
//!
//! - A new proxy is tried: if it does not keep running and reach the server, update-guard.sh (run by systemd
//!   before every start) puts the old one back.
//! - Interface files are swapped only while nothing has been written for a while, and put back if the
//!   interface does not stay up with them.

use std::collections::HashSet;
use std::fs;
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Arc;
use std::time::{Duration, SystemTime};

use ring::{digest, signature};
use tokio::io::{AsyncReadExt, AsyncWriteExt};

use crate::watch::newest_page;
use crate::Upstream;

/// The only files an update can touch, relative to the install folder.
const PROXY: &str = "proxy/rml-proxy";
const INTERFACE: [&str; 2] = ["qrc_override.so", "override.rcc"];

const FIRST: Duration = Duration::from_secs(60);
const EVERY: Duration = Duration::from_secs(10 * 60);
// the tablet sleeps soon after it is put down, and timers stand still then: look at the clock often instead
const TICK: Duration = Duration::from_secs(5);
const IDLE: Duration = Duration::from_secs(10 * 60);
const LIMIT: usize = 64 * 1024 * 1024;

/// When the pen, a finger or a button was last used, in seconds since 1970.
static LAST_INPUT: AtomicU64 = AtomicU64::new(0);

fn now() -> u64 {
    SystemTime::now().duration_since(SystemTime::UNIX_EPOCH).map_or(0, |d| d.as_secs())
}

/// Notes the time of every input event; reading along does not take anything from the interface.
fn watch_input() {
    LAST_INPUT.store(now(), Ordering::Relaxed);
    let Ok(devices) = fs::read_dir("/dev/input") else { return };
    for device in devices.flatten().filter(|d| d.file_name().to_string_lossy().starts_with("event")) {
        std::thread::spawn(move || {
            let Ok(mut events) = fs::File::open(device.path()) else { return };
            let mut buffer = [0u8; 384];
            while std::io::Read::read(&mut events, &mut buffer).is_ok_and(|n| n > 0) {
                LAST_INPUT.store(now(), Ordering::Relaxed);
            }
        });
    }
}

struct Entry {
    sha256: String,
    path: String,
}

struct Manifest {
    version: u64,
    files: Vec<Entry>,
}

fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}

fn unhex(text: &str) -> Option<Vec<u8>> {
    if text.len() % 2 != 0 || !text.is_ascii() {
        return None;
    }
    (0..text.len()).step_by(2).map(|i| u8::from_str_radix(&text[i..i + 2], 16).ok()).collect()
}

/// Checks the signature on the last line over everything before it, then reads the list.
fn parse(text: &str, public: &[u8]) -> Result<Manifest, &'static str> {
    let at = text.rfind("signature ").ok_or("no signature")?;
    let (body, last) = text.split_at(at);
    let signed = unhex(last["signature ".len()..].trim()).ok_or("bad signature")?;
    signature::UnparsedPublicKey::new(&signature::ED25519, public)
        .verify(body.as_bytes(), &signed)
        .map_err(|_| "the signature does not match")?;
    let mut lines = body.lines();
    if lines.next() != Some("kind tablet") {
        return Err("not a tablet build");
    }
    let version = lines.next().and_then(|l| l.strip_prefix("version ")).and_then(|v| v.parse().ok()).ok_or("no version")?;
    let mut files = Vec::new();
    for line in lines {
        let mut parts = line.strip_prefix("file ").ok_or("unknown line")?.splitn(3, ' ');
        let (Some(sha256), Some(_size), Some(path)) = (parts.next(), parts.next(), parts.next()) else {
            return Err("short file line");
        };
        files.push(Entry { sha256: sha256.into(), path: path.into() });
    }
    Ok(Manifest { version, files })
}

/// A plain GET with HTTP/1.0, so the answer is never sent in chunks.
async fn get(upstream: &Upstream, key: &str, path: &str) -> std::io::Result<Vec<u8>> {
    let error = |message: String| std::io::Error::new(std::io::ErrorKind::Other, message);
    let mut stream = upstream.connect().await?;
    let request = format!("GET {path} HTTP/1.0\r\nHost: {}\r\nX-Update-Key: {key}\r\n\r\n", upstream.authority);
    stream.write_all(request.as_bytes()).await?;
    let mut reply = Vec::new();
    let mut chunk = [0u8; 16 * 1024];
    let mut expected = None;
    loop {
        let read = tokio::time::timeout(Duration::from_secs(60), stream.read(&mut chunk))
            .await
            .map_err(|_| error("the server stopped answering".into()))??;
        reply.extend_from_slice(&chunk[..read]);
        if reply.len() > LIMIT {
            return Err(error("the answer is too large".into()));
        }
        if expected.is_none() {
            if let Some(end) = reply.windows(4).position(|w| w == b"\r\n\r\n") {
                let head = String::from_utf8_lossy(&reply[..end]).to_ascii_lowercase();
                if head.split_whitespace().nth(1) != Some("200") {
                    return Err(error(format!("{path}: {}", head.lines().next().unwrap_or(""))));
                }
                let length = head.lines().find_map(|l| l.strip_prefix("content-length:")?.trim().parse::<usize>().ok());
                expected = Some((end + 4, length));
            }
        }
        if let Some((start, Some(length))) = expected {
            if reply.len() >= start + length {
                return Ok(reply[start..start + length].to_vec());
            }
        }
        if read == 0 {
            return match expected {
                Some((start, None)) => Ok(reply.split_off(start)),
                _ => Err(error("the answer was cut off".into())),
            };
        }
    }
}

fn sha256_of(data: &[u8]) -> String {
    hex(digest::digest(&digest::SHA256, data).as_ref())
}

fn beside(file: &Path, ending: &str) -> PathBuf {
    let mut name = file.as_os_str().to_owned();
    name.push(ending);
    name.into()
}

/// Puts `file.new` in place, keeping what was there as `file.old`.
fn swap(file: &Path) -> std::io::Result<()> {
    if file.exists() {
        fs::copy(file, beside(file, ".old"))?;
    }
    fs::rename(beside(file, ".new"), file)
}

fn restore(file: &Path) {
    let _ = fs::rename(beside(file, ".old"), file);
}

fn systemctl(args: &[&str]) -> bool {
    Command::new("systemctl").args(args).status().is_ok_and(|s| s.success())
}

/// How often systemd has had to start the interface again.
fn restarts() -> Vec<u8> {
    Command::new("systemctl").args(["show", "-p", "NRestarts", "--value", "xochitl"]).output().map(|o| o.stdout).unwrap_or_default()
}

fn interface_stays_up() -> bool {
    let before = restarts();
    (0..12).all(|_| {
        std::thread::sleep(Duration::from_secs(5));
        systemctl(&["is-active", "--quiet", "xochitl"]) && restarts() == before
    })
}

struct Updater {
    /// The install folder, holding update.conf, the proxy folder and the interface files.
    folder: PathBuf,
    library: Option<PathBuf>,
    upstream: Arc<Upstream>,
    key: String,
    public: Vec<u8>,
    /// Downloaded interface files (path, hash) that wait for the tablet to be left alone.
    waiting: Vec<(String, String)>,
    /// Interface builds that did not stay up, not to be tried again.
    failed: HashSet<String>,
}

impl Updater {
    fn idle(&self) -> bool {
        if now().saturating_sub(LAST_INPUT.load(Ordering::Relaxed)) < IDLE.as_secs() {
            return false;
        }
        match self.library.as_deref().and_then(newest_page) {
            Some(time) => SystemTime::now().duration_since(time).is_ok_and(|quiet| quiet >= IDLE),
            None => true,
        }
    }

    /// Swaps in the downloaded interface files, which restarts the interface. Needs no network, so it can be
    /// done in the short moments the tablet wakes by itself.
    fn change_interface(&mut self) -> std::io::Result<()> {
        let waiting = std::mem::take(&mut self.waiting);
        eprintln!("update: changing the interface");
        for (path, _) in &waiting {
            swap(&self.folder.join(path))?;
        }
        systemctl(&["restart", "xochitl"]);
        if !interface_stays_up() {
            eprintln!("update: the interface did not stay up; putting the old files back");
            for (path, sha256) in waiting {
                restore(&self.folder.join(path));
                self.failed.insert(sha256);
            }
            systemctl(&["restart", "xochitl"]);
        }
        Ok(())
    }

    async fn check(&mut self) -> Result<(), String> {
        let text = |e: std::io::Error| e.to_string();
        let reply = get(&self.upstream, &self.key, "/update/v1/tablet/manifest").await.map_err(text)?;
        let manifest = parse(&String::from_utf8_lossy(&reply), &self.public)?;
        // the server has been reached and understood: this program is good to keep
        let _ = fs::remove_file(self.folder.join("proxy/trial"));
        let installed: u64 = fs::read_to_string(self.folder.join("update.version"))
            .ok()
            .and_then(|v| v.trim().parse().ok())
            .unwrap_or(0);
        if manifest.version < installed {
            return Ok(()); // never go back
        }

        let mut changed = Vec::new();
        for entry in &manifest.files {
            let known = entry.path == PROXY || INTERFACE.contains(&entry.path.as_str());
            let file = self.folder.join(&entry.path);
            // only replace what is installed
            let Some(current) = known.then(|| fs::read(&file).ok()).flatten() else { continue };
            if sha256_of(&current) == entry.sha256 || self.failed.contains(&entry.sha256) {
                continue;
            }
            let data = get(&self.upstream, &self.key, &format!("/update/v1/tablet/{}", entry.sha256)).await.map_err(text)?;
            if sha256_of(&data) != entry.sha256 {
                return Err(format!("{}: the download does not match", entry.path));
            }
            fs::write(beside(&file, ".new"), data).map_err(text)?;
            changed.push(entry);
        }

        self.waiting = changed.iter().filter(|e| e.path != PROXY).map(|e| (e.path.clone(), e.sha256.clone())).collect();
        if !self.waiting.is_empty() {
            eprintln!("update: build {} changes the interface once the tablet is left alone", manifest.version);
        }
        fs::write(self.folder.join("update.version"), manifest.version.to_string()).map_err(text)?;

        if changed.iter().any(|e| e.path == PROXY) {
            let program = self.folder.join(PROXY);
            let new = beside(&program, ".new");
            fs::set_permissions(&new, fs::Permissions::from_mode(0o700)).map_err(text)?;
            if !Command::new(&new).arg("--check").status().is_ok_and(|s| s.success()) {
                return Err("the new proxy does not run".into());
            }
            fs::write(self.folder.join("proxy/trial"), "0\n").map_err(text)?;
            swap(&program).map_err(text)?;
            eprintln!("update: restarting as build {}", manifest.version);
            std::process::exit(0); // systemd starts the new one
        }
        Ok(())
    }
}

/// Reads <folder>/update.conf ("key <hex>" and "public <hex>") and checks for updates on a thread of its own.
pub fn start(folder: PathBuf, library: Option<PathBuf>, upstream: Arc<Upstream>) {
    let conf = fs::read_to_string(folder.join("update.conf")).unwrap_or_default();
    let value = |name: &str| conf.lines().find_map(|l| l.strip_prefix(name)).map(str::trim);
    let (Some(key), Some(public)) = (value("key "), value("public ").and_then(unhex)) else {
        eprintln!("update: off, there is no update.conf");
        return;
    };
    let mut updater = Updater { key: key.to_string(), public, folder, library, upstream, failed: HashSet::new(), waiting: Vec::new() };
    watch_input();
    std::thread::spawn(move || {
        let Ok(runtime) = tokio::runtime::Builder::new_current_thread().enable_all().build() else { return };
        std::thread::sleep(FIRST);
        let mut checked = 0;
        loop {
            if now().saturating_sub(checked) >= EVERY.as_secs() {
                checked = now();
                if let Err(error) = runtime.block_on(updater.check()) {
                    eprintln!("update: {error}");
                }
            }
            if !updater.waiting.is_empty() && updater.idle() {
                if let Err(error) = updater.change_interface() {
                    eprintln!("update: {error}");
                }
            }
            std::thread::sleep(TICK);
        }
    });
}

#[cfg(test)]
mod tests {
    use super::{parse, unhex};
    use ring::signature::{Ed25519KeyPair, KeyPair};

    #[test]
    fn only_a_signed_list_is_believed() {
        let pair = Ed25519KeyPair::from_seed_unchecked(&[7; 32]).unwrap();
        let body = "kind tablet\nversion 12\nfile abc 3 proxy/rml-proxy\n";
        let signed: String = pair.sign(body.as_bytes()).as_ref().iter().map(|b| format!("{b:02x}")).collect();
        let text = format!("{body}signature {signed}\n");
        let manifest = parse(&text, pair.public_key().as_ref()).unwrap();
        assert_eq!((manifest.version, manifest.files[0].path.as_str()), (12, "proxy/rml-proxy"));
        assert!(parse(&text.replace("version 12", "version 13"), pair.public_key().as_ref()).is_err());
        assert!(unhex("zz").is_none());
    }
}
