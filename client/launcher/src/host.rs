//! The host program next to the game: it runs this player's own menu and Practice, and matches for others
//! (server/gameserver/src/peer in the server project). It starts before the game and ends with it.

use std::fs;
use std::io::{BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::mpsc::{RecvTimeoutError, channel};
use std::time::Duration;

use anyhow::{Context, bail, ensure};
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
        let program = directory.join(PROGRAM);
        ensure!(program.is_file(), "BattleCat files are missing. Copy everything from output/client into the game folder again.");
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
    if directory.join(PROGRAM).is_file()
        && fs::read_to_string(&stamp).ok().is_some_and(|saved| saved.trim() == digest)
    {
        return Ok(());
    }
    fs::create_dir_all(directory).context("Could not create host folder.")?;
    // Remove bundled static trees before extracting so deleted files do not linger, while keeping map packs.
    let _ = fs::remove_dir_all(directory.join("data").join("builds"));
    let _ = fs::remove_dir_all(directory.join("data").join("content"));
    let mut command = Command::new(if cfg!(windows) { "tar.exe" } else { "tar" });
    command.arg("-xf").arg(&archive).arg("-C").arg(directory).stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::piped());
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;
        command.creation_flags(CREATE_NO_WINDOW);
    }
    let output = command.output().context("Could not extract host.zip.")?;
    if !output.status.success() {
        let detail = String::from_utf8_lossy(&output.stderr);
        bail!("Could not extract host.zip: {}", detail.trim());
    }
    fs::write(&stamp, format!("{digest}\n")).context("Could not record host bundle version.")?;
    log::write("Extracted P2P host bundle from host.zip.");
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn pack_zip(src: &Path, dst: &Path) {
        let status = Command::new(if cfg!(windows) { "tar.exe" } else { "tar" })
            .arg("-a").arg("-cf").arg(dst).arg("-C").arg(src).arg(".")
            .status().expect("tar");
        assert!(status.success(), "tar failed to create zip");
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
