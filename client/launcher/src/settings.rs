use std::collections::HashMap;
use std::fs;
use std::path::PathBuf;

use anyhow::{Context, ensure};
use serde::{Deserialize, Serialize};

use crate::featured::{FeaturedServer, OFFICIAL_ADDRESS};
use crate::servers::Server;
use crate::trust::Identity;

pub const DEFAULT_PLAYER_NAME: &str = "XDefiantPlayer";

fn is_false(value: &bool) -> bool {
    !*value
}

#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ServerPrefs {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub identity: Option<Identity>,
    #[serde(default, skip_serializing_if = "is_false")]
    pub prefer_p2p: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub preferred_region: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Settings {
    #[serde(default)]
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
    /// Per-address identity pins and P2P toggles for featured servers.
    #[serde(default, skip_serializing_if = "HashMap::is_empty")]
    pub featured_prefs: HashMap<String, ServerPrefs>,
}

fn yes() -> bool { true }

impl Default for Settings {
    fn default() -> Self {
        Self {
            selected: OFFICIAL_ADDRESS.into(),
            servers: Vec::new(),
            player_name: DEFAULT_PLAYER_NAME.into(),
            multiple_instances: false,
            allow_hosting: true,
            input_fix: true,
            install_language: None,
            featured_prefs: HashMap::new(),
        }
    }
}

impl Settings {
    pub fn resolve_server(&self, featured: &[FeaturedServer], address: &str) -> Option<Server> {
        if let Some(entry) = featured.iter().find(|server| server.address == address) {
            let prefs = self.featured_prefs.get(address);
            let fallback_custom = self.servers.iter().find(|server| server.address == address);
            let identity = prefs.and_then(|p| p.identity.clone())
                .or_else(|| fallback_custom.and_then(|s| s.identity.clone()));
            let prefer_p2p = prefs.map(|p| p.prefer_p2p)
                .unwrap_or_else(|| fallback_custom.is_some_and(|s| s.prefer_p2p));
            let preferred_region = prefs.and_then(|p| p.preferred_region.clone())
                .or_else(|| fallback_custom.and_then(|s| s.preferred_region.clone()));
            return Some(entry.to_server(identity, prefer_p2p, preferred_region));
        }
        self.servers.iter().find(|server| server.address == address).cloned()
    }

    pub fn selected_server(&self, featured: &[FeaturedServer]) -> Server {
        self.resolve_server(featured, &self.selected)
            .or_else(|| featured.first().and_then(|entry| self.resolve_server(featured, &entry.address)))
            .or_else(|| self.servers.first().cloned())
            .unwrap_or_else(|| crate::featured::official_default().to_server(None, false, None))
    }

    pub fn prefer_p2p_for(&self, address: &str) -> bool {
        if let Some(prefs) = self.featured_prefs.get(address) {
            return prefs.prefer_p2p;
        }
        self.servers.iter().find(|s| s.address == address).is_some_and(|s| s.prefer_p2p)
    }

    pub fn preferred_region_for(&self, address: &str) -> Option<String> {
        if let Some(prefs) = self.featured_prefs.get(address)
            && prefs.preferred_region.is_some()
        {
            return prefs.preferred_region.clone();
        }
        self.servers.iter().find(|s| s.address == address).and_then(|s| s.preferred_region.clone())
    }

    pub fn remember(&mut self, address: &str, identity: Option<Identity>) -> bool {
        let Some(identity) = identity else { return false };
        if let Some(server) = self.servers.iter_mut().find(|server| server.address == address) {
            if server.identity.is_none() {
                server.identity = Some(identity);
                return true;
            }
            return false;
        }
        let prefs = self.featured_prefs.entry(address.to_owned()).or_default();
        if prefs.identity.is_none() {
            prefs.identity = Some(identity);
            return true;
        }
        false
    }

    pub fn clear_identity(&mut self, featured: &[FeaturedServer], address: &str) -> anyhow::Result<()> {
        let known = featured.iter().any(|s| s.address == address) || self.servers.iter().any(|s| s.address == address);
        ensure!(known, "This server is not in the list.");
        if let Some(server) = self.servers.iter_mut().find(|s| s.address == address) {
            server.identity = None;
        }
        if let Some(prefs) = self.featured_prefs.get_mut(address) {
            prefs.identity = None;
        }
        Ok(())
    }

    pub fn set_prefer_p2p(&mut self, featured: &[FeaturedServer], address: &str, enabled: bool) -> anyhow::Result<()> {
        if let Some(server) = self.servers.iter_mut().find(|s| s.address == address) {
            server.prefer_p2p = enabled;
            return Ok(());
        }
        ensure!(featured.iter().any(|s| s.address == address), "This server is not in the list.");
        self.featured_prefs.entry(address.to_owned()).or_default().prefer_p2p = enabled;
        Ok(())
    }

    pub fn set_preferred_region(&mut self, featured: &[FeaturedServer], address: &str, region: Option<String>) -> anyhow::Result<()> {
        let clean = region.map(|r| r.trim().to_owned()).filter(|r| !r.is_empty() && !r.eq_ignore_ascii_case("auto"));
        if let Some(ref r) = clean {
            ensure!(r.len() <= 64 && !r.chars().any(char::is_control), "Invalid region choice.");
        }
        if let Some(server) = self.servers.iter_mut().find(|s| s.address == address) {
            server.preferred_region = clean;
            return Ok(());
        }
        ensure!(featured.iter().any(|s| s.address == address), "This server is not in the list.");
        self.featured_prefs.entry(address.to_owned()).or_default().preferred_region = clean;
        Ok(())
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
        Ok(settings) => settings,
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
