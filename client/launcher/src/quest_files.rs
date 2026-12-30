//! The game files that show a server's own quests. The server makes them; they are kept in the launcher's folder, one
//! folder for each version, and the client puts them in place of the game's own in memory.
use std::fs;
use std::io::Read;
use std::path::{Path, PathBuf};
use std::time::Duration;

use anyhow::{Context, ensure};
use base64::Engine;
use serde::Deserialize;
use sha2::{Digest, Sha256};

use crate::backend::Backend;

/// A server can only replace these files of the game.
const ALLOWED: [&str; 10] = [
    "battlecat/game system data/juice/challenges/bc_legacy_challenge_ar001.mchallenge",
    "battlecat/game system data/juice/challenges/legacy_challenge_settings.juice",
    "battlecat/game system data/juice/rewards/bc_legacy_challenge_ar001_reward.mreward",
    "battlecat/nodes/compounds/bc_ui_challenge_widget.mcompoundnode",
    "battlecat/nodes/compounds/bc_ui_challenges_button.mcompoundnode",
    "battlecat/ui/graphs/bc_mainmenu.muigraph",
    "battlecat/ui/graphs/bc_playerhud_announcements.muigraph",
    "battlecat/ui/graphs/bc_ui_challenges_core.muigraph",
    "battlecat/ui/graphs/bc_ui_challenges_prestige.muigraph",
    "battlecat/ui/graphs/bc_ui_missions.muigraph",
];
const MAX_REPLY: usize = 8 << 20;
const MAX_FILE: u64 = 8 << 20;
const TIMEOUT: Duration = Duration::from_secs(15);

/// The server's announcement: the game version the files are for, and the hash of the reply that holds them.
#[derive(Debug, Clone, Deserialize)]
pub struct Info {
    pub build: String,
    pub sha256: String,
}

#[derive(Deserialize)]
struct Reply {
    files: Vec<File>,
}

#[derive(Deserialize)]
struct File {
    path: String,
    /// Gzip, in base64.
    data: String,
}

/// The folder with the server's files, downloaded when this version is not there yet.
pub async fn prepare(backend: &Backend, info: &Info, cache: &Path) -> anyhow::Result<PathBuf> {
    ensure!(info.sha256.len() == 64 && info.sha256.bytes().all(|byte| matches!(byte, b'0'..=b'9' | b'a'..=b'f')), "the server sent an invalid hash");
    let folder = cache.join(&info.sha256);
    if !folder.is_dir() {
        let reply = tokio::time::timeout(TIMEOUT, backend.quest_files(MAX_REPLY)).await.context("the download took too long")??;
        install(&reply, &info.sha256, cache)?;
    }
    Ok(folder)
}

/// Writes the files next to their folder first, so a folder that exists is complete.
fn install(reply: &[u8], sha256: &str, cache: &Path) -> anyhow::Result<()> {
    let hash: String = Sha256::digest(reply).iter().map(|byte| format!("{byte:02x}")).collect();
    ensure!(hash == sha256, "the files do not match their hash");
    let partial = cache.join(format!("{sha256}.{}.part", std::process::id()));
    let folder = cache.join(sha256);
    let written = write(&serde_json::from_slice(reply)?, &partial).and_then(|()| match fs::rename(&partial, &folder) {
        Err(_) if folder.is_dir() => Ok(()), // Another launcher was first.
        result => Ok(result?),
    });
    if partial.exists() {
        let _ = fs::remove_dir_all(&partial);
    }
    written
}

fn write(reply: &Reply, folder: &Path) -> anyhow::Result<()> {
    for File { path, data } in &reply.files {
        ensure!(ALLOWED.contains(&path.as_str()), "{path} may not be replaced");
        let packed = base64::engine::general_purpose::STANDARD.decode(data)?;
        let mut contents = Vec::new();
        flate2::read::GzDecoder::new(packed.as_slice()).take(MAX_FILE + 1).read_to_end(&mut contents)?;
        ensure!(contents.len() as u64 <= MAX_FILE, "{path} is too large");
        let target = folder.join(path);
        fs::create_dir_all(target.parent().context("no folder")?)?;
        fs::write(target, contents)?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    fn reply(path: &str) -> (Vec<u8>, String) {
        let mut packed = flate2::write::GzEncoder::new(Vec::new(), flate2::Compression::default());
        packed.write_all(b"quests").unwrap();
        let data = base64::engine::general_purpose::STANDARD.encode(packed.finish().unwrap());
        let reply = serde_json::to_vec(&serde_json::json!({ "files": [{ "path": path, "data": data }] })).unwrap();
        let hash = Sha256::digest(&reply).iter().map(|byte| format!("{byte:02x}")).collect();
        (reply, hash)
    }

    #[test]
    fn only_known_files_with_the_right_hash_are_installed() {
        let cache = std::env::temp_dir().join(format!("battlecat-quest-files-{}", std::process::id()));
        let _ = fs::remove_dir_all(&cache);
        let (good, hash) = reply(ALLOWED[0]);
        install(&good, &hash, &cache).unwrap();
        assert_eq!(fs::read(cache.join(&hash).join(ALLOWED[0])).unwrap(), b"quests");
        install(&good, &hash, &cache).unwrap(); // A second launcher at the same time.
        assert!(install(&good, &"0".repeat(64), &cache).is_err());
        for path in ["../../evil.dll", "C:/evil.dll", "battlecat/ui/graphs/other.muigraph"] {
            let (bad, hash) = reply(path);
            assert!(install(&bad, &hash, &cache).is_err());
            assert!(!cache.join(&hash).exists());
        }
        assert_eq!(fs::read_dir(&cache).unwrap().count(), 1, "nothing half-written stays");
        fs::remove_dir_all(&cache).unwrap();
    }
}
