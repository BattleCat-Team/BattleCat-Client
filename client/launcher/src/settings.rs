use std::fs;
use std::path::PathBuf;

use anyhow::Context;
use serde::{Deserialize, Serialize};

use crate::servers::Server;
use crate::trust::Identity;

pub const DEFAULT_PLAYER_NAME: &str = "XDefiantPlayer";

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Settings {
    pub servers: Vec<Server>,
    /// The address of the server the launcher connects to.
    pub selected: String,
    /// The name on servers with free profiles.
    pub player_name: String,
    /// Lets the player start the game again while it runs, e.g. two profiles on one PC.
    #[serde(default)]
    pub multiple_instances: bool,
    /// Overrides the language from uplay_install.state for installations without it.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub install_language: Option<String>,
}

impl Default for Settings {
    fn default() -> Self {
        let local = Server::local();
        Self { selected: local.address.clone(), servers: vec![local], player_name: DEFAULT_PLAYER_NAME.into(), multiple_instances: false,
            install_language: None }
    }
}

impl Settings {
    pub fn server(&self) -> &Server {
        self.servers.iter().find(|server| server.address == self.selected).unwrap_or(&self.servers[0])
    }

    /// Keeps the identity a server proved on first contact. Returns whether it is new.
    pub fn remember(&mut self, address: &str, identity: Option<Identity>) -> bool {
        match (self.servers.iter_mut().find(|server| server.address == address), identity) {
            (Some(server), Some(identity)) if server.identity.is_none() => {
                server.identity = Some(identity);
                true
            }
            _ => false,
        }
    }
}

#[cfg(windows)]
pub fn directory() -> PathBuf {
    PathBuf::from(std::env::var_os("LOCALAPPDATA").expect("Windows sets LOCALAPPDATA")).join("BattleCat")
}

#[cfg(not(windows))]
pub fn directory() -> PathBuf {
    if let Some(data_home) = std::env::var_os("XDG_DATA_HOME").filter(|value| !value.is_empty()) {
        return PathBuf::from(data_home).join("battlecat");
    }
    PathBuf::from(std::env::var_os("HOME").expect("Unix sets HOME")).join(".local").join("share").join("battlecat")
}

fn path() -> PathBuf {
    directory().join("settings.json")
}

/// A settings file that cannot be read is set aside, so the launcher still starts.
pub fn load() -> Settings {
    let path = path();
    let Ok(text) = fs::read_to_string(&path) else { return Settings::default() };
    match serde_json::from_str::<Settings>(&text) {
        Ok(settings) if !settings.servers.is_empty() => settings,
        _ => {
            let _ = fs::rename(&path, path.with_extension("broken.json"));
            crate::log::write("Settings were unreadable and have been reset");
            Settings::default()
        }
    }
}

pub fn save(settings: &Settings) -> anyhow::Result<()> {
    let path = path();
    fs::create_dir_all(directory()).context("Cannot save the settings.")?;
    let temporary = path.with_extension("json.tmp");
    fs::write(&temporary, serde_json::to_vec_pretty(settings)?).context("Cannot save the settings.")?;
    fs::rename(&temporary, &path).context("Cannot save the settings.")
}
