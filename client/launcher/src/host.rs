//! The host program next to the game: it runs this player's own menu and Practice, and matches for others
//! (server/gameserver/src/peer in the server project). It starts before the game and ends with it.

use std::fs;
use std::io::{BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::mpsc::{RecvTimeoutError, channel};
use std::time::Duration;

use anyhow::{Context, bail};
use sha2::{Digest, Sha256};

use crate::backend::PeerService;
use crate::game::Installation;
use crate::{log, settings};

const READY_TIMEOUT: Duration = Duration::from_secs(30);
const PROGRAM: &str = if cfg!(windows) { "BattleCatHost.exe" } else { "battlecat-host" };

pub fn directory(installation: &Installation) -> PathBuf {
    installation.directory.join("battlecat").join("host")
}

pub struct Host {
    child: Child,
    /// The program watches the game itself from here on.
    attached: bool,
}

impl Drop for Host {
    fn drop(&mut self) {
        if !self.attached {
            let _ = self.child.kill();
            let _ = self.child.wait();
        }
    }
}

impl Host {
    /// Starts the program and waits until the server knows this PC.
    pub fn start(installation: &Installation, service: &PeerService, build: &str, token: &str, allow_hosting: bool) -> anyhow::Result<Self> {
        let directory = directory(installation);
        ensure_extracted(&directory)?;
        let program = find_program(&directory)?;
        let logs = settings::directory().join("host");
        let mut command = Command::new(program);
        command.arg("peer").args(["--server", &format!("{}:{}", service.address.host, service.address.port), "--key", &service.key, "--build", build])
            .arg("--data").arg(directory.join("data")).arg("--log").arg(&logs)
            .env("BATTLECAT_ACCESS_TOKEN", token).stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(errors(&logs));
        if !allow_hosting { command.arg("--no-hosting"); }
        #[cfg(windows)]
        {
            use std::os::windows::process::CommandExt;
            const CREATE_NO_WINDOW: u32 = 0x0800_0000;
            command.creation_flags(CREATE_NO_WINDOW);
        }
        let mut host = Self { child: command.spawn().context("The host program could not be started.")?, attached: false };
        let output = host.child.stdout.take().expect("piped output");
        let (sender, lines) = channel();
        std::thread::spawn(move || for line in BufReader::new(output).lines().map_while(Result::ok) {
            if sender.send(line).is_err() { return; }
        });
        match lines.recv_timeout(READY_TIMEOUT) {
            Ok(line) => match line.split_once(' ') {
                Some(("ready", detail)) => log::write(format!("The host program is ready: {detail}")),
                Some(("failed", reason)) => {
                    log::write(format!("The host program failed: {reason}"));
                    bail!("{}.", reason.trim_end_matches('.'));
                }
                _ => bail!("The host program gave an unexpected answer."),
            },
            Err(RecvTimeoutError::Timeout) => bail!("The host program did not start in time. Please try again."),
            Err(RecvTimeoutError::Disconnected) => bail!("The host program closed while starting."),
        }
        Ok(host)
    }

    /// Ties the program to the game: it ends when the game does, also without this launcher.
    pub fn attach(mut self, game: u32) -> anyhow::Result<()> {
        let mut input = self.child.stdin.take().expect("piped input");
        writeln!(input, "game {game}").context("The host program closed while starting.")?;
        self.attached = true;
        Ok(())
    }
}

fn find_program(directory: &Path) -> anyhow::Result<PathBuf> {
    let direct = directory.join(PROGRAM);
    if direct.is_file() {
        return Ok(direct);
    }
    #[cfg(not(windows))]
    {
        let mut candidates = Vec::new();
        if let Some(dir) = std::env::var_os("BATTLECAT_LINUX_HELPERS").filter(|v| !v.is_empty()) {
            candidates.push(PathBuf::from(dir).join(PROGRAM));
        }
        let launcher_dir = crate::game::launcher_directory();
        candidates.push(launcher_dir.join(PROGRAM));
        if let Some(parent) = launcher_dir.parent() {
            candidates.push(parent.join("linux").join(PROGRAM));
            if let Some(grand) = parent.parent() {
                candidates.push(grand.join("linux").join(PROGRAM));
            }
        }
        candidates.push(Path::new(env!("CARGO_MANIFEST_DIR")).join("../../build/linux").join(PROGRAM));
        for candidate in candidates {
            if candidate.is_file() {
                return Ok(candidate);
            }
        }
        bail!("Linux P2P host ({PROGRAM}) is missing. Run linux/build.sh with BattleCat-Server available and copy {PROGRAM} into battlecat/host/.");
    }
    #[cfg(windows)]
    bail!("BattleCat files are missing. Copy everything from output/client into the game folder again.");
}

fn errors(logs: &Path) -> Stdio {
    fs::create_dir_all(logs).and_then(|_| fs::File::create(logs.join("errors.log"))).map_or_else(|_| Stdio::null(), Stdio::from)
}

/// Extracts `battlecat/host.zip` into `battlecat/host` when present and newer than the last extraction,
/// preserving any downloaded map packs (`data/collision`, `data/navigation`, `data/packs`).
pub fn ensure_extracted(directory: &Path) -> anyhow::Result<()> {
    let archive = directory.with_extension("zip");
    if !archive.is_file() { return Ok(()); }
    let digest = format!("{:x}", Sha256::digest(fs::read(&archive).context("Could not read host.zip.")?));
    let stamp = directory.join(".bundle-sha256");
    let extracted = if cfg!(windows) {
        directory.join(PROGRAM).is_file()
    } else {
        directory.join(PROGRAM).is_file() || directory.join("data").join("data-packs.json").is_file()
    };
    if extracted && fs::read_to_string(&stamp).ok().is_some_and(|saved| saved.trim() == digest) {
        return Ok(());
    }
    fs::create_dir_all(directory).context("Could not create host folder.")?;
    // Remove bundled static trees before extracting so deleted files do not linger, while keeping map packs.
    let _ = fs::remove_dir_all(directory.join("data").join("builds"));
    let _ = fs::remove_dir_all(directory.join("data").join("content"));
    let file = fs::File::open(&archive).context("Could not open host.zip.")?;
    let mut zip = zip::ZipArchive::new(file).context("Could not read host.zip.")?;
    let mut total_bytes: u64 = 0;
    const MAX_BUNDLE_BYTES: u64 = 128 * 1024 * 1024;
    for index in 0..zip.len() {
        let mut entry = zip.by_index(index).context("Could not read host.zip entry.")?;
        let Some(relative) = entry.enclosed_name() else {
            bail!("host.zip contains an invalid path.");
        };
        if entry.is_symlink() {
            bail!("host.zip contains an unsupported symlink.");
        }
        let target = directory.join(relative);
        if entry.is_dir() {
            fs::create_dir_all(&target).context("Could not create folder from host.zip.")?;
        } else {
            total_bytes = total_bytes.saturating_add(entry.size());
            if total_bytes > MAX_BUNDLE_BYTES {
                bail!("host.zip exceeds the maximum allowed size.");
            }
            if let Some(parent) = target.parent() {
                fs::create_dir_all(parent).context("Could not create folder from host.zip.")?;
            }
            let mut out = fs::File::create(&target).with_context(|| format!("Could not write {}.", target.display()))?;
            std::io::copy(&mut entry, &mut out).with_context(|| format!("Could not extract {}.", target.display()))?;
            #[cfg(unix)]
            if let Some(mode) = entry.unix_mode() {
                use std::os::unix::fs::PermissionsExt;
                let _ = fs::set_permissions(&target, fs::Permissions::from_mode(mode));
            }
        }
    }
    fs::write(&stamp, format!("{digest}\n")).context("Could not record host bundle version.")?;
    log::write("Extracted P2P host bundle from host.zip.");
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn pack_zip(src: &Path, dst: &Path) {
        let file = fs::File::create(dst).unwrap();
        let mut writer = zip::ZipWriter::new(file);
        let options = zip::write::SimpleFileOptions::default().compression_method(zip::CompressionMethod::Deflated);
        fn add_dir(base: &Path, dir: &Path, writer: &mut zip::ZipWriter<fs::File>, options: zip::write::SimpleFileOptions) {
            for entry in fs::read_dir(dir).unwrap() {
                let entry = entry.unwrap();
                let path = entry.path();
                let rel = path.strip_prefix(base).unwrap().to_string_lossy().replace('\\', "/");
                if path.is_dir() {
                    add_dir(base, &path, writer, options);
                } else {
                    writer.start_file(rel, options).unwrap();
                    writer.write_all(&fs::read(&path).unwrap()).unwrap();
                }
            }
        }
        add_dir(src, src, &mut writer, options);
        writer.finish().unwrap();
    }

    #[test]
    fn extracts_host_zip_once_and_reextracts_when_updated() {
        let root = std::env::temp_dir().join(format!("bc-host-zip-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        let src = root.join("src");
        let battlecat = root.join("battlecat");
        let host_dir = battlecat.join("host");
        let archive = battlecat.join("host.zip");
        fs::create_dir_all(src.join("data").join("content")).unwrap();
        fs::create_dir_all(&battlecat).unwrap();
        fs::write(src.join(PROGRAM), b"v1-binary").unwrap();
        fs::write(src.join("data").join("data-packs.json"), b"{\"v\":1}").unwrap();
        fs::write(src.join("data").join("content").join("old.json"), b"1").unwrap();
        pack_zip(&src, &archive);

        ensure_extracted(&host_dir).unwrap();
        assert_eq!(fs::read(host_dir.join(PROGRAM)).unwrap(), b"v1-binary");
        assert_eq!(fs::read(host_dir.join("data").join("data-packs.json")).unwrap(), b"{\"v\":1}");

        // Simulate a downloaded map pack that must survive future host.zip updates.
        let map_pack = host_dir.join("data").join("collision").join("arena.bccol");
        fs::create_dir_all(map_pack.parent().unwrap()).unwrap();
        fs::write(&map_pack, b"map-data").unwrap();

        // Second call is a no-op when host.zip is unchanged.
        let sentinel = host_dir.join("data").join("content").join("keep.tmp");
        fs::write(&sentinel, b"ok").unwrap();
        ensure_extracted(&host_dir).unwrap();
        assert!(sentinel.is_file(), "unchanged archive should not re-extract");

        // Updating host.zip refreshes bundled files & removes stale content, while keeping map packs.
        fs::write(src.join(PROGRAM), b"v2-binary").unwrap();
        fs::remove_file(src.join("data").join("content").join("old.json")).unwrap();
        pack_zip(&src, &archive);
        ensure_extracted(&host_dir).unwrap();
        assert_eq!(fs::read(host_dir.join(PROGRAM)).unwrap(), b"v2-binary");
        assert!(!host_dir.join("data").join("content").join("old.json").exists(), "stale bundled file removed");
        assert_eq!(fs::read(&map_pack).unwrap(), b"map-data", "downloaded map packs must survive updates");

        let _ = fs::remove_dir_all(&root);
    }
}
