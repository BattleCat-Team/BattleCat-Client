//! The host program next to the game: it runs this player's own menu and Practice, and matches for others
//! (server/gameserver/src/peer in the server project). It starts before the game and ends with it.

use std::io::{BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::mpsc::{RecvTimeoutError, channel};
use std::time::Duration;

use anyhow::{Context, bail, ensure};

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
    std::fs::create_dir_all(logs).and_then(|_| std::fs::File::create(logs.join("errors.log"))).map_or_else(|_| Stdio::null(), Stdio::from)
}
