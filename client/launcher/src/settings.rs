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
    pub selected: String,
    pub player_name: String,
    #[serde(default)]
    pub multiple_instances: bool,
    /// Matches for other players may run on this PC when connected to a peer-to-peer server.
    #[serde(default = "yes")]
    pub allow_hosting: bool,
    /// Low-latency mouse and frame pacing fixes in BattleCat.dll.
    #[serde(default = "yes")]
    pub input_fix: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub install_language: Option<String>,
}

fn yes() -> bool { true }

impl Default for Settings {
    fn default() -> Self {
        let local = Server::local();
        Self { selected: local.address.clone(), servers: vec![local], player_name: DEFAULT_PLAYER_NAME.into(), multiple_instances: false,
            allow_hosting: true, input_fix: true, install_language: None }
    }
}

impl Settings {
    pub fn server(&self) -> &Server {
        self.servers.iter().find(|server| server.address == self.selected).unwrap_or(&self.servers[0])
    }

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
