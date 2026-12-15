use std::path::{Path, PathBuf};

use anyhow::ensure;

/// The game folder the launcher was copied into.
pub struct Installation {
    pub directory: PathBuf,
    pub executable: PathBuf,
    /// BattleCatCore, injected before the game initializes.
    pub core: PathBuf,
}

impl Installation {
    pub fn find() -> anyhow::Result<Self> {
        let directory = resolve_game_directory();
        let installation = Self { executable: directory.join("XDefiant.exe"), core: directory.join("inject").join("BattleCat.dll"), directory };
        ensure!(installation.executable.is_file(), "Put the launcher into your XDefiant folder (or set BATTLECAT_GAME_DIR), next to XDefiant.exe.");
        ensure!(installation.core.is_file(), "BattleCat files are missing. Copy everything from output/client into the game folder again.");
        Ok(installation)
    }

    /// The build ID the server's allowed builds list, read from version.txt.
    pub fn build(&self) -> Option<String> {
        build_id(&std::fs::read_to_string(self.directory.join("version.txt")).ok()?)
    }
}

pub fn launcher_directory() -> PathBuf {
    std::env::current_exe().ok().and_then(|path| path.parent().map(Path::to_path_buf)).expect("the launcher's own path")
}

fn resolve_game_directory() -> PathBuf {
    let local = launcher_directory();
    if local.join("XDefiant.exe").is_file() {
        return local;
    }
    if let Some(dir) = std::env::var_os("BATTLECAT_GAME_DIR").filter(|value| !value.is_empty()) {
        return PathBuf::from(dir);
    }
    local
}

/// `main_<a>_<b>_<c>_<revision>_...` and `s02_...` name the builds `main_<revision>` and `s02_<revision>`.
fn build_id(version: &str) -> Option<String> {
    let mut parts = version.lines().next()?.trim().split('_');
    let family = parts.next().filter(|family| matches!(*family, "main" | "s02"))?;
    let revision = parts.nth(3).filter(|revision| (1..=10).contains(&revision.len()) && revision.bytes().all(|b| b.is_ascii_digit()))?;
    Some(format!("{family}_{revision}"))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn version_files_name_their_build() {
        assert_eq!(build_id("main_D6126914_C6126671_S6126854_1963_S3_1_CM5\r\n").as_deref(), Some("main_1963"));
        assert_eq!(build_id("s02_0_0_0_65").as_deref(), Some("s02_65"));
        assert_eq!(build_id("beta_1_2_3_4"), None);
        assert_eq!(build_id("main_1_2_3_x"), None);
    }
}
