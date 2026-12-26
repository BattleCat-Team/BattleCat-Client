use std::collections::HashSet;
use std::fs;
use std::path::PathBuf;
use std::time::Duration;

use anyhow::{Context, ensure};
use serde::{Deserialize, Serialize};
use url::Url;

use crate::servers::{self, Server};
use crate::trust::Identity;

pub const OFFICIAL_ADDRESS: &str = "https://185.246.152.87";
const FEATURED_URL: &str = "https://raw.githubusercontent.com/BattleCat-Team/BattleCat-Assets/main/featured-servers.json";
const CACHE_FILE: &str = "featured-servers.json";
const MAX_CATALOG_BYTES: usize = 256 * 1024;
const MAX_FEATURED_SERVERS: usize = 64;

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct FeaturedServer {
    pub id: String,
    pub name: String,
    pub address: String,
    #[serde(default)]
    pub official: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub region: Option<String>,
    #[serde(default)]
    pub description: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub discord_url: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub website_url: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub pin: Option<String>,
}

impl FeaturedServer {
    pub fn to_server(&self, stored_identity: Option<Identity>, prefer_p2p: bool, preferred_region: Option<String>) -> Server {
        let identity = stored_identity.or_else(|| self.pin.clone().map(Identity::Key));
        Server {
            name: self.name.clone(),
            address: self.address.clone(),
            identity,
            prefer_p2p,
            preferred_region,
        }
    }
}

#[derive(Deserialize)]
#[serde(untagged)]
enum CatalogPayload {
    Wrapped { servers: Vec<RawFeaturedServer> },
    List(Vec<RawFeaturedServer>),
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct RawFeaturedServer {
    #[serde(default)]
    id: String,
    name: String,
    address: String,
    #[serde(default)]
    official: bool,
    #[serde(default)]
    region: Option<String>,
    #[serde(default)]
    description: String,
    #[serde(default)]
    discord_url: Option<String>,
    #[serde(default)]
    website_url: Option<String>,
    #[serde(default)]
    pin: Option<String>,
}

pub fn official_default() -> FeaturedServer {
    FeaturedServer {
        id: "battlecat-official".into(),
        name: "BattleCat Official".into(),
        address: OFFICIAL_ADDRESS.into(),
        official: true,
        region: None,
        description: "Official BattleCat EU server. Hosts your account, friends list, and progression, with automatic sync to all linked featured servers".into(),
        discord_url: None,
        website_url: None,
        pin: None,
    }
}

fn cache_path() -> PathBuf {
    crate::settings::directory().join(CACHE_FILE)
}

pub fn load_cached() -> Vec<FeaturedServer> {
    if let Ok(bytes) = fs::read(cache_path())
        && let Ok(list) = parse_catalog(&bytes)
    {
        return list;
    }
    vec![official_default()]
}

pub async fn fetch() -> anyhow::Result<Vec<FeaturedServer>> {
    let url = std::env::var("BATTLECAT_FEATURED_URL")
        .ok()
        .filter(|value| value.starts_with("https://"))
        .unwrap_or_else(|| FEATURED_URL.to_owned());
    let client = reqwest::Client::builder()
        .https_only(true)
        .connect_timeout(Duration::from_secs(6))
        .timeout(Duration::from_secs(10))
        .user_agent(concat!("BattleCatLauncher/", env!("CARGO_PKG_VERSION")))
        .build()
        .context("Cannot prepare HTTPS client for featured servers.")?;
    let response = client.get(&url).send().await.context("Featured servers list is not reachable.")?.error_for_status()?;
    let bytes = response.bytes().await.context("Could not read featured servers list.")?;
    ensure!(bytes.len() <= MAX_CATALOG_BYTES, "Featured servers list is too large.");
    let list = parse_catalog(&bytes)?;
    save_cache(&list);
    Ok(list)
}

fn save_cache(servers: &[FeaturedServer]) {
    let path = cache_path();
    let payload = serde_json::json!({ "version": 1, "servers": servers });
    if let Ok(bytes) = serde_json::to_vec_pretty(&payload) {
        let _ = fs::create_dir_all(crate::settings::directory());
        let tmp = path.with_extension("json.tmp");
        if fs::write(&tmp, bytes).is_ok() {
            let _ = fs::rename(&tmp, &path);
        }
    }
}

fn sanitize_url(raw: Option<String>) -> Option<String> {
    let text = raw?.trim().to_owned();
    if text.is_empty() || text.len() > 512 {
        return None;
    }
    let parsed = Url::parse(&text).ok()?;
    if parsed.scheme() != "https" || !parsed.has_host() || !parsed.username().is_empty() || parsed.password().is_some() {
        return None;
    }
    Some(parsed.into())
}

fn sanitize_text(raw: &str, max_chars: usize, allow_newlines: bool) -> String {
    raw.trim()
        .chars()
        .filter(|&c| !c.is_control() || (allow_newlines && c == '\n'))
        .take(max_chars)
        .collect::<String>()
        .trim()
        .to_owned()
}

fn sanitize_pin(raw: Option<String>) -> Option<String> {
    let pin = raw?.trim().to_owned();
    if pin.starts_with("sha256//") && pin.len() >= 16 && pin.len() <= 128 && !pin.chars().any(char::is_control) {
        Some(pin)
    } else {
        None
    }
}

pub fn parse_catalog(bytes: &[u8]) -> anyhow::Result<Vec<FeaturedServer>> {
    let payload: CatalogPayload = serde_json::from_slice(bytes).context("Invalid featured servers JSON.")?;
    let raw_list = match payload {
        CatalogPayload::Wrapped { servers } => servers,
        CatalogPayload::List(servers) => servers,
    };
    let mut seen = HashSet::new();
    let mut result = Vec::new();
    for raw in raw_list.into_iter().take(MAX_FEATURED_SERVERS) {
        let Ok(address) = servers::origin(&raw.address) else { continue };
        let name = sanitize_text(&raw.name, 40, false);
        if name.is_empty() || !seen.insert(address.clone()) {
            continue;
        }
        let id = sanitize_text(&raw.id, 64, false);
        let id = if id.is_empty() { address.clone() } else { id };
        let region = raw.region.map(|r| sanitize_text(&r, 32, false)).filter(|r| !r.is_empty());
        let description = sanitize_text(&raw.description, 600, true);
        let official = raw.official || address == OFFICIAL_ADDRESS;
        result.push(FeaturedServer {
            id,
            name,
            address,
            official,
            region,
            description,
            discord_url: sanitize_url(raw.discord_url),
            website_url: sanitize_url(raw.website_url),
            pin: sanitize_pin(raw.pin),
        });
    }
    if !seen.contains(OFFICIAL_ADDRESS) {
        result.insert(0, official_default());
    } else {
        // Keep official server(s) at the top while preserving author order within each group.
        result.sort_by_key(|s| !s.official);
    }
    Ok(result)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_wrapped_catalog_and_ensures_official_server_first() {
        let raw = br#"{
          "version": 1,
          "servers": [
            {
              "id": "eu-community",
              "name": "EU Frag House",
              "address": "eu.example.com",
              "region": "EU",
              "description": "High tick community server with custom playlists.",
              "discordUrl": "https://discord.gg/example",
              "websiteUrl": "http://insecure.example"
            },
            {
              "id": "official",
              "name": "BattleCat Main",
              "address": "185.246.152.87",
              "official": true,
              "region": "Global",
              "description": "Official main server.",
              "discordUrl": "https://discord.gg/battlecat"
            }
          ]
        }"#;
        let list = parse_catalog(raw).unwrap();
        assert_eq!(list.len(), 2);
        assert_eq!(list[0].address, OFFICIAL_ADDRESS);
        assert!(list[0].official);
        assert_eq!(list[0].name, "BattleCat Main");
        assert_eq!(list[1].address, "https://eu.example.com");
        assert!(!list[1].official);
        assert_eq!(list[1].region.as_deref(), Some("EU"));
        assert_eq!(list[1].discord_url.as_deref(), Some("https://discord.gg/example"));
        assert_eq!(list[1].website_url, None, "non-https website link is stripped");
    }

    #[test]
    fn injects_official_default_when_missing_and_deduplicates() {
        let raw = br#"[
          { "name": "Community One", "address": "https://one.example.com/" },
          { "name": "Duplicate", "address": "one.example.com" },
          { "name": "Bad Scheme", "address": "http://bad.example.com" }
        ]"#;
        let list = parse_catalog(raw).unwrap();
        assert_eq!(list.len(), 2);
        assert_eq!(list[0].address, OFFICIAL_ADDRESS);
        assert!(list[0].official);
        assert_eq!(list[1].address, "https://one.example.com");
    }
}
