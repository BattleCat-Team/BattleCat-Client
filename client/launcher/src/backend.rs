use anyhow::{Context, anyhow, ensure};
use reqwest::{Method, StatusCode};
use serde::de::DeserializeOwned;
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};

use std::collections::HashMap;
use std::sync::{Arc, Mutex};

use crate::servers::{ProxyEndpoint, Server};
use crate::trust::{Identity, Observed};

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Mode {
    Open,
    Accounts,
    Discord,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Hosting {
    #[serde(default = "default_true")]
    pub dedicated: bool,
    #[serde(default)]
    pub p2p: bool,
}

fn default_true() -> bool {
    true
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Capacity {
    pub active: u32,
    pub max_players: i32,
    pub queue_length: u32,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct FederationSync {
    #[serde(default)]
    pub progression: bool,
    #[serde(default)]
    pub playlists: bool,
    #[serde(default)]
    pub friends: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct FederationInfo {
    pub role: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub central_url: Option<String>,
    #[serde(default)]
    pub connected: bool,
    #[serde(default)]
    pub outdated: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub central_version: Option<String>,
    #[serde(default)]
    pub sync: FederationSync,
    #[serde(default)]
    pub anti_cheat: bool,
    #[serde(default)]
    pub central_bans: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ExtensionRegion {
    pub id: String,
    pub region: String,
    pub label: String,
    pub address: String,
    pub ping_port: u16,
    #[serde(default = "default_true")]
    pub online: bool,
    #[serde(default)]
    pub local: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ExtensionsInfo {
    pub local_region: String,
    pub local_label: String,
    #[serde(default)]
    pub regions: Vec<ExtensionRegion>,
}

#[derive(Debug, Clone, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Info {
    pub name: String,
    pub server_id: String,
    pub allowed_builds: Vec<String>,
    pub authentication: Authentication,
    pub services: Services,
    #[serde(default)]
    pub hosting: Option<Hosting>,
    #[serde(default)]
    pub federation: Option<FederationInfo>,
    #[serde(default)]
    pub extensions: Option<ExtensionsInfo>,
    #[serde(default)]
    pub capacity: Option<Capacity>,
    #[serde(default)]
    pub version: Option<String>,
    #[serde(default)]
    pub collision_improvements: bool,
    #[serde(default)]
    pub quest_files: Option<crate::quest_files::Info>,
    pub discord_url: Option<String>,
    pub github_url: Option<String>,
}

impl Info {
    pub fn effective_hosting(&self) -> Hosting {
        self.hosting.unwrap_or(Hosting {
            dedicated: self.services.peer.is_none(),
            p2p: self.services.peer.is_some(),
        })
    }
}

#[derive(Debug, Clone, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Services {
    pub proxy_list: ProxyEndpoint,
    #[serde(default)]
    pub peer: Option<PeerService>,
}

#[derive(Debug, Clone, Deserialize)]
pub struct PeerService {
    pub address: ProxyEndpoint,
    pub key: String,
}

#[derive(Debug, Clone, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Authentication {
    pub mode: Mode,
    pub registration_enabled: bool,
}

#[derive(Debug, Clone, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct User {
    pub id: String,
    pub username: String,
    #[allow(dead_code)]
    #[serde(default)]
    pub avatar_url: Option<String>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct UsernameChanges {
    pub used: u32,
    pub max: u32,
    pub remaining: u32,
}

#[derive(Debug, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Session {
    pub access_token: String,
    pub server_id: String,
    pub mode: Mode,
    pub user: User,
    #[serde(default)]
    pub username_changes: Option<UsernameChanges>,
}

#[derive(Debug, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct UsernameUpdated {
    pub user: User,
    pub username_changes: UsernameChanges,
}

#[derive(Debug, Clone, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct DiscordStart {
    pub authorize_url: String,
    pub state: String,
    pub redirect_uri: String,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct SignedIn {
    user: User,
    #[serde(default)]
    username_changes: Option<UsernameChanges>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct QueueStatus {
    pub status: String,
    pub position: u32,
    pub queue_length: u32,
    pub active: u32,
    pub max_players: i32,
    pub poll_ms: u64,
}

#[derive(Deserialize)]
struct Ticket {
    ticket: String,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct HandoffReply {
    handoff_code: String,
}

#[derive(Deserialize)]
struct Failure {
    error: Option<String>,
    message: Option<String>,
}

pub struct Backend {
    client: reqwest::Client,
    origin: String,
    observed: Arc<Mutex<Observed>>,
}

impl Backend {
    pub fn new(server: &Server) -> anyhow::Result<Self> {
        let (client, observed) = server.client()?;
        Ok(Self { client, origin: server.address.clone(), observed })
    }

    pub fn identity(&self) -> Option<Identity> {
        self.observed.lock().unwrap().identity.clone()
    }

    pub async fn info(&self) -> anyhow::Result<Info> {
        let reply: Value = self.call(Method::GET, "/revival/v1/server", None, None).await?;
        let protocol_version = reply["protocolVersion"].as_u64();
        ensure!(reply["protocol"] == "xdefiant-revival" && matches!(protocol_version, Some(1 | 2)),
            "This server uses an unsupported launcher protocol.");
        let mut info: Info = serde_json::from_value(reply).context("The server sent invalid settings.")?;
        ensure!(uuid(&info.server_id), "The server sent invalid settings.");
        if protocol_version == Some(2) {
            let peer = info.services.peer.as_ref().context("The server sent invalid settings.")?;
            ensure!(peer.key.len() == 64 && peer.key.bytes().all(|byte| byte.is_ascii_hexdigit()),
                "The server sent invalid settings.");
        } else {
            info.services.peer = None;
        }
        for link in [&mut info.discord_url, &mut info.github_url] {
            if let Some(address) = link.take() {
                *link = Some(web_link(&address).context("The server sent an invalid link.")?);
            }
        }
        if info.version.as_ref().is_some_and(|v| v.is_empty() || v.len() > 32) {
            info.version = None;
        }
        if let Some(fed) = &mut info.federation {
            fed.central_url = fed.central_url.take().and_then(|url| crate::servers::origin(&url).ok());
        }
        Ok(info)
    }

    pub async fn connect(&self, name: &str) -> anyhow::Result<Session> {
        checked(self.call(Method::POST, "/revival/v1/auth/connect", Some(json!({ "username": name })), None).await?)
    }

    pub async fn login(&self, username: &str, password: &str) -> anyhow::Result<Session> {
        checked(self.call(Method::POST, "/revival/v1/auth/login", Some(json!({ "username": username, "password": password })), None).await?)
    }

    pub async fn register(&self, username: &str, password: &str) -> anyhow::Result<()> {
        let _: Value = self.call(Method::POST, "/revival/v1/auth/register", Some(json!({ "username": username, "password": password })), None).await?;
        Ok(())
    }

    pub async fn discord_start(&self) -> anyhow::Result<DiscordStart> {
        self.call(Method::POST, "/revival/v1/auth/discord/start", Some(json!({})), None).await
    }

    pub async fn discord_exchange(&self, code: &str, state: &str) -> anyhow::Result<Session> {
        checked(self.call(Method::POST, "/revival/v1/auth/discord/exchange", Some(json!({ "code": code, "state": state })), None).await?)
    }

    pub async fn federation_handoff(&self, token: &str) -> anyhow::Result<String> {
        let reply: HandoffReply = self.call(Method::POST, "/revival/v1/auth/federation-handoff", Some(json!({})), Some(token)).await?;
        ensure!(!reply.handoff_code.is_empty() && reply.handoff_code.len() <= 256, "The main server sent an invalid sign-in handoff.");
        Ok(reply.handoff_code)
    }

    pub async fn discord_sso(&self, handoff_code: &str) -> anyhow::Result<Session> {
        checked(self.call(Method::POST, "/revival/v1/auth/discord/sso", Some(json!({ "handoffCode": handoff_code })), None).await?)
    }

    pub async fn session(&self, token: &str) -> anyhow::Result<Option<(User, Option<UsernameChanges>)>> {
        match self.call::<SignedIn>(Method::GET, "/revival/v1/auth/session", None, Some(token)).await {
            Ok(signed_in) => Ok(Some((valid_user(signed_in.user)?, signed_in.username_changes))),
            Err(error) if error.downcast_ref::<Expired>().is_some() => Ok(None),
            Err(error) => Err(error),
        }
    }

    pub async fn change_username(&self, token: &str, username: &str) -> anyhow::Result<UsernameUpdated> {
        let updated: UsernameUpdated = self.call(Method::PUT, "/revival/v1/auth/username", Some(json!({ "username": username })), Some(token)).await?;
        Ok(UsernameUpdated { user: valid_user(updated.user)?, username_changes: updated.username_changes })
    }

    pub async fn logout(&self, token: &str) -> anyhow::Result<()> {
        match self.call::<Value>(Method::POST, "/revival/v1/auth/logout", None, Some(token)).await {
            Err(error) if error.downcast_ref::<Expired>().is_none() => Err(error),
            _ => Ok(()),
        }
    }

    pub async fn change_password(&self, token: &str, current: &str, new: &str) -> anyhow::Result<()> {
        let body = json!({ "currentPassword": current, "newPassword": new });
        let _: Value = self.call(Method::PUT, "/revival/v1/auth/password", Some(body), Some(token)).await?;
        Ok(())
    }

    pub async fn game_ticket(
        &self,
        token: &str,
        p2p: bool,
        region: Option<&str>,
        pings: Option<&HashMap<String, u32>>,
    ) -> anyhow::Result<String> {
        let mut body = serde_json::Map::new();
        if p2p {
            body.insert("p2p".into(), json!(true));
        }
        if let Some(region) = region.filter(|r| !r.is_empty()) {
            body.insert("region".into(), json!(region));
        }
        if let Some(pings) = pings.filter(|p| !p.is_empty()) {
            body.insert("pings".into(), json!(pings));
        }
        let reply: Ticket = self.call(Method::POST, "/revival/v1/auth/bootstrap-ticket", Some(Value::Object(body)), Some(token)).await?;
        ensure!(!reply.ticket.is_empty() && reply.ticket.len() <= 4096, "The server sent an invalid game ticket.");
        Ok(reply.ticket)
    }

    pub async fn queue_join(&self, token: &str) -> anyhow::Result<QueueStatus> {
        self.call(Method::POST, "/revival/v1/queue/join", Some(json!({})), Some(token)).await
    }

    pub async fn queue_status(&self, token: &str) -> anyhow::Result<QueueStatus> {
        self.call(Method::GET, "/revival/v1/queue/status", None, Some(token)).await
    }

    pub async fn queue_leave(&self, token: &str) -> anyhow::Result<()> {
        let _: Value = self.call(Method::DELETE, "/revival/v1/queue/leave", None, Some(token)).await?;
        Ok(())
    }

    pub async fn social(&self, token: &str, build: Option<&str>, action: &str, value: &str) -> anyhow::Result<Value> {
        let query = |key| url::form_urlencoded::Serializer::new(String::new()).append_pair(key, value).finish();
        let build_query = build.map(|build| format!("?build={build}")).unwrap_or_default();
        let (method, path, body) = match action {
            "snapshot" => (Method::GET, format!("snapshot{build_query}"), None),
            "search" => (Method::GET, format!("search?{}", query("q")), None),
            "friends/send" | "friends/accept" | "friends/decline" | "friends/cancel" | "friends/remove" |
            "party/invite" | "party/accept" | "party/decline" | "party/cancel" | "party/kick" | "party/promote" =>
                (Method::POST, format!("{action}{build_query}"), Some(json!({ "id": value }))),
            "party/create" | "party/leave" => (Method::POST, format!("{action}{build_query}"), Some(json!({}))),
            _ => anyhow::bail!("Unknown social action."),
        };
        self.call(method, &format!("/revival/v1/social/{path}"), body, Some(token)).await
    }

    pub async fn quest_files(&self, limit: usize) -> anyhow::Result<Vec<u8>> {
        let mut reply = self.client.get(format!("{}/revival/v1/quest-files", self.origin)).send().await.map_err(|error| self.unreachable(error))?;
        ensure!(reply.status().is_success(), "The server refused the request ({}).", reply.status());
        let mut bytes = Vec::new();
        while let Some(chunk) = reply.chunk().await.map_err(|error| self.unreachable(error))? {
            ensure!(bytes.len() + chunk.len() <= limit, "The server sent too much.");
            bytes.extend_from_slice(&chunk);
        }
        Ok(bytes)
    }

    async fn call<T: DeserializeOwned>(&self, method: Method, path: &str, body: Option<Value>, token: Option<&str>) -> anyhow::Result<T> {
        let mut request = self.client.request(method, format!("{}{path}", self.origin));
        if let Some(body) = body {
            request = request.json(&body);
        }
        if let Some(token) = token {
            request = request.bearer_auth(token);
        }
        let reply = request.send().await.map_err(|error| self.unreachable(error))?;
        let status = reply.status();
        let bytes = reply.bytes().await.map_err(|error| self.unreachable(error))?;
        if !status.is_success() {
            return Err(refused(status, &bytes, token.is_some()));
        }
        let bytes = if bytes.is_empty() { b"null".as_slice().into() } else { bytes };
        serde_json::from_slice(&bytes).context("The server sent an invalid reply.")
    }
}

#[derive(Debug)]
pub struct IdentityChanged;

impl std::fmt::Display for IdentityChanged {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("This server no longer identifies itself as before.")
    }
}

impl std::error::Error for IdentityChanged {}

#[derive(Debug)]
pub struct ServerFull(pub String);

impl std::fmt::Display for ServerFull {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for ServerFull {}

#[derive(Debug)]
struct Expired;

impl std::fmt::Display for Expired {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("Your session has ended. Please sign in again.")
    }
}

impl std::error::Error for Expired {}

impl Backend {
    fn unreachable(&self, error: reqwest::Error) -> anyhow::Error {
        let mut cause = error.to_string();
        let mut source = std::error::Error::source(&error);
        while let Some(inner) = source {
            cause = format!("{cause}: {inner}");
            source = inner.source();
        }
        crate::log::write(format!("Connection to {} failed: {cause}", self.origin));
        if self.observed.lock().unwrap().changed {
            return IdentityChanged.into();
        }
        anyhow!("The server cannot be reached.")
    }
}

fn refused(status: StatusCode, bytes: &[u8], with_token: bool) -> anyhow::Error {
    let failure = serde_json::from_slice::<Failure>(bytes).ok();
    if status == StatusCode::UNAUTHORIZED && with_token
        && failure.as_ref().and_then(|failure| failure.error.as_deref()) == Some("invalid_session") {
        return Expired.into();
    }
    if status == StatusCode::SERVICE_UNAVAILABLE
        && failure.as_ref().and_then(|failure| failure.error.as_deref()) == Some("server_full") {
        let msg = failure.and_then(|f| f.message).unwrap_or_else(|| "The server is full.".into());
        return ServerFull(msg).into();
    }
    let message = failure.and_then(|failure| failure.message);
    anyhow!(message.unwrap_or_else(|| format!("The server refused the request ({status}).")))
}

fn checked(session: Session) -> anyhow::Result<Session> {
    ensure!(uuid(&session.server_id) && !session.access_token.is_empty() && session.access_token.len() <= 4096,
        "The server sent an invalid session.");
    Ok(Session { user: valid_user(session.user)?, ..session })
}

fn valid_user(user: User) -> anyhow::Result<User> {
    ensure!(uuid(&user.id) && !user.username.is_empty() && user.username.len() <= 64 && !user.username.chars().any(char::is_control),
        "The server sent an invalid player profile.");
    Ok(user)
}

fn web_link(text: &str) -> Option<String> {
    let url = url::Url::parse(text).ok().filter(|url| url.scheme() == "https" && url.has_host()
        && url.username().is_empty() && url.password().is_none())?;
    (url.as_str().len() <= 1024).then(|| url.into())
}

fn uuid(text: &str) -> bool {
    text.len() == 36 && text.char_indices().all(|(index, c)| match index {
        8 | 13 | 18 | 23 => c == '-',
        _ => c.is_ascii_digit() || ('a'..='f').contains(&c),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn identifiers_are_lowercase_uuids() {
        assert!(uuid("0f8fad5b-d9cb-469f-a165-70867728950e"));
        assert!(!uuid("0F8FAD5B-D9CB-469F-A165-70867728950E"));
        assert!(!uuid("0f8fad5b-d9cb-469f-a165-70867728950"));
    }

    #[test]
    fn links_are_plain_https_addresses() {
        assert_eq!(web_link("https://discord.gg/battlecat").as_deref(), Some("https://discord.gg/battlecat"));
        assert_eq!(web_link("https://example.com").as_deref(), Some("https://example.com/"));
        assert_eq!(web_link("https://example.com/a b\"c").as_deref(), Some("https://example.com/a%20b%22c"));
        for address in ["http://example.com/", "file:///C:/Windows/notepad.exe", r"C:\Windows\notepad.exe",
            "https://user:pass@example.com/", ""] {
            assert_eq!(web_link(address), None, "{address}");
        }
    }

    #[test]
    fn only_an_invalid_session_ends_the_session() {
        let ended = refused(StatusCode::UNAUTHORIZED, br#"{"error":"invalid_session","message":"Please sign in."}"#, true);
        assert!(ended.downcast_ref::<Expired>().is_some());
        let wrong = refused(StatusCode::UNAUTHORIZED, br#"{"error":"invalid_login","message":"The current password is incorrect."}"#, true);
        assert!(wrong.downcast_ref::<Expired>().is_none());
        assert_eq!(wrong.to_string(), "The current password is incorrect.");
        assert_eq!(refused(StatusCode::BAD_GATEWAY, b"", false).to_string(), "The server refused the request (502 Bad Gateway).");
    }

    #[test]
    fn profiles_need_a_printable_name() {
        let user = |username: &str| User { id: "0f8fad5b-d9cb-469f-a165-70867728950e".into(), username: username.into(), avatar_url: None };
        assert!(valid_user(user("Zwei")).is_ok());
        assert!(valid_user(user("")).is_err());
        assert!(valid_user(user("a\u{7}b")).is_err());
    }

    #[test]
    fn deserializes_discord_session_with_avatar_and_username_changes() {
        let payload = json!({
            "user": {
                "id": "0f8fad5b-d9cb-469f-a165-70867728950e",
                "username": "CyberPlayer",
                "avatarUrl": "https://cdn.discordapp.com/avatars/123/abc.png?size=256"
            },
            "usernameChanges": { "used": 1, "max": 2, "remaining": 1 }
        });
        let parsed: SignedIn = serde_json::from_value(payload).unwrap();
        assert_eq!(parsed.user.avatar_url.as_deref(), Some("https://cdn.discordapp.com/avatars/123/abc.png?size=256"));
        assert_eq!(parsed.username_changes, Some(UsernameChanges { used: 1, max: 2, remaining: 1 }));
    }
}
