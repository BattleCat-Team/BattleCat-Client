use std::collections::{HashMap, HashSet};
use std::sync::Mutex;

use anyhow::{Context, bail, ensure};
use serde::Serialize;
use tauri::async_runtime::JoinHandle;
use tauri::{AppHandle, Emitter, Manager, State};
use url::Url;
use zeroize::Zeroize;

use crate::backend::{Backend, Capacity, ExtensionsInfo, FederationInfo, Hosting, IdentityChanged, Info, Mode, QueueStatus, ServerFull, User, UsernameChanges};
use crate::featured::{self, FeaturedServer};
use crate::game::Installation;
use crate::play::{self, measure_extension_pings, measure_host_ping_ms, stored_session, stored_user, version_allowed};
use crate::servers::Server;
use crate::settings::{self, Settings};
use crate::trust::Identity;
use crate::update::{self, Status};
use crate::files;
use crate::{discord, host, log, maps, sessions};

struct App {
    settings: Mutex<Settings>,
    featured: Mutex<Vec<FeaturedServer>>,
    signed_out: Mutex<HashSet<String>>,
    player: Option<String>,
    running: Mutex<Vec<String>>,
    checked: Mutex<HashMap<String, Identity>>,
    update: Mutex<Status>,
    maps: Mutex<maps::Status>,
    /// The map data download, if one runs.
    download: Mutex<Option<JoinHandle<()>>>,
}

impl App {
    fn settings(&self) -> Settings {
        self.settings.lock().unwrap().clone()
    }

    fn featured(&self) -> Vec<FeaturedServer> {
        self.featured.lock().unwrap().clone()
    }

    fn server(&self, address: &str) -> anyhow::Result<Server> {
        let settings = self.settings();
        let featured = self.featured();
        settings.resolve_server(&featured, address).context("This server is not in the list.")
    }

    fn selected_server(&self) -> Server {
        let settings = self.settings();
        let featured = self.featured();
        settings.selected_server(&featured)
    }

    fn overview_snapshot(&self) -> Overview {
        let settings = self.settings();
        let featured = self.featured();
        Overview::of(&settings, &featured, self.player.as_deref())
    }

    async fn connect(&self, server: &Server) -> anyhow::Result<(Backend, Info)> {
        let backend = Backend::new(server)?;
        let info = backend.info().await?;
        if server.identity.is_none() {
            self.change(|settings, _| { settings.remember(&server.address, backend.identity()); Ok(()) })?;
        }
        Ok((backend, info))
    }

    /// Attempts automatic SSO from the player's stored Central BattleCat Discord session
    /// into a federated community node without opening a browser window.
    async fn try_central_sso(&self, target_server: &Server, target_backend: &Backend, target_info: &Info)
        -> Option<(User, Option<UsernameChanges>)>
    {
        if target_info.authentication.mode != Mode::Discord {
            return None;
        }
        let fed = target_info.federation.as_ref()?;
        if fed.role != "node" {
            return None;
        }
        let central_url = fed.central_url.as_deref()?;
        if central_url == target_server.address {
            return None;
        }
        let central_server = self.server(central_url).ok().unwrap_or_else(|| Server {
            name: "BattleCat Official".into(),
            address: central_url.to_owned(),
            identity: self.settings().featured_prefs.get(central_url).and_then(|p| p.identity.clone()),
            prefer_p2p: false,
            preferred_region: None,
        });
        let (central_backend, central_info) = self.connect(&central_server).await.ok()?;
        let (central_token, _, _) = stored_session(&central_backend, &central_server, &central_info, "").await.ok()??;
        let handoff_code = central_backend.federation_handoff(&central_token).await.ok()?;
        let session = target_backend.discord_sso(&handoff_code).await.ok()?;
        if session.server_id != target_info.server_id || session.mode != Mode::Discord {
            return None;
        }
        let key = sessions::key(&target_server.address, &target_info.server_id, Mode::Discord, "");
        if sessions::save(&key, &session.access_token).is_err() {
            return None;
        }
        log::write(format!("Signed in via BattleCat SSO as {} on {}", session.user.username, target_server.name));
        Some((session.user, session.username_changes))
    }

    fn change(&self, change: impl FnOnce(&mut Settings, &[FeaturedServer]) -> anyhow::Result<()>) -> anyhow::Result<Overview> {
        let featured = self.featured();
        let mut settings = self.settings.lock().unwrap();
        let mut changed = settings.clone();
        change(&mut changed, &featured)?;
        if changed != *settings {
            settings::save(&changed)?;
            *settings = changed;
        }
        Ok(Overview::of(&settings, &featured, self.player.as_deref()))
    }

    fn claim(&self, profile: &str, mode: Mode) -> anyhow::Result<()> {
        let mut running = self.running.lock().unwrap();
        ensure!(running.is_empty() || self.settings().multiple_instances, "The game is already running.");
        ensure!(!running.iter().any(|known| known == profile), match mode {
            Mode::Open => "This player name is already in the game.",
            Mode::Accounts | Mode::Discord => "Your account is already in the game.",
        });
        running.push(profile.to_owned());
        Ok(())
    }

    fn release(&self, profile: &str) -> usize {
        let mut running = self.running.lock().unwrap();
        if let Some(index) = running.iter().position(|known| known == profile) {
            running.remove(index);
        }
        running.len()
    }
}

#[derive(Debug, Serialize)]
#[serde(rename_all = "camelCase")]
struct Failure {
    message: String,
    identity_changed: bool,
    server_full: bool,
}

impl From<anyhow::Error> for Failure {
    fn from(error: anyhow::Error) -> Self {
        Self {
            message: error.to_string(),
            identity_changed: error.downcast_ref::<IdentityChanged>().is_some(),
            server_full: error.downcast_ref::<ServerFull>().is_some(),
        }
    }
}

type Reply<T> = Result<T, Failure>;

#[derive(Clone, Serialize)]
#[serde(rename_all = "camelCase")]
struct Overview {
    servers: Vec<Entry>,
    selected: String,
    player_name: String,
    multiple_instances: bool,
    p2p_mode: bool,
    input_fix: bool,
    version: &'static str,
}

#[derive(Clone, Serialize)]
#[serde(rename_all = "camelCase")]
struct Entry {
    name: String,
    address: String,
    prefer_p2p: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    preferred_region: Option<String>,
    featured: bool,
    official: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    region: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    description: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    discord_url: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    website_url: Option<String>,
}

impl Overview {
    fn of(settings: &Settings, featured: &[FeaturedServer], player: Option<&str>) -> Self {
        let mut servers = Vec::with_capacity(featured.len() + settings.servers.len());
        let mut seen = HashSet::new();
        for entry in featured {
            seen.insert(entry.address.clone());
            servers.push(Entry {
                name: entry.name.clone(),
                address: entry.address.clone(),
                prefer_p2p: settings.prefer_p2p_for(&entry.address),
                preferred_region: settings.preferred_region_for(&entry.address),
                featured: true,
                official: entry.official,
                region: entry.region.clone(),
                description: (!entry.description.is_empty()).then(|| entry.description.clone()),
                discord_url: entry.discord_url.clone(),
                website_url: entry.website_url.clone(),
            });
        }
        for server in &settings.servers {
            if seen.insert(server.address.clone()) {
                servers.push(Entry {
                    name: server.name.clone(),
                    address: server.address.clone(),
                    prefer_p2p: server.prefer_p2p,
                    preferred_region: server.preferred_region.clone(),
                    featured: false,
                    official: false,
                    region: None,
                    description: None,
                    discord_url: None,
                    website_url: None,
                });
            }
        }
        let selected = settings.selected_server(featured).address;
        Self {
            servers,
            selected,
            player_name: player.unwrap_or(&settings.player_name).to_owned(),
            multiple_instances: settings.multiple_instances,
            p2p_mode: settings.p2p_mode,
            input_fix: settings.input_fix,
            version: env!("CARGO_PKG_VERSION"),
        }
    }
}

#[derive(Serialize)]
#[serde(rename_all = "camelCase")]
struct Probe {
    address: String,
    name: String,
    mode: Mode,
    registration: bool,
    supported: bool,
    hosting: Hosting,
    #[serde(skip_serializing_if = "Option::is_none")]
    federation: Option<FederationInfo>,
    #[serde(skip_serializing_if = "Option::is_none")]
    extensions: Option<ExtensionsInfo>,
    #[serde(skip_serializing_if = "HashMap::is_empty")]
    extension_pings: HashMap<String, u32>,
    #[serde(skip_serializing_if = "Option::is_none")]
    capacity: Option<Capacity>,
    #[serde(skip_serializing_if = "Option::is_none")]
    ping_ms: Option<u32>,
    #[serde(skip_serializing_if = "Option::is_none")]
    discord_url: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    github_url: Option<String>,
    user: Option<String>,
    username_changes: Option<UsernameChanges>,
    sso_signed_in: bool,
}

impl Probe {
    fn of(
        address: &str,
        info: Info,
        user: Option<String>,
        username_changes: Option<UsernameChanges>,
        sso_signed_in: bool,
        ping_ms: Option<u32>,
        extension_pings: HashMap<String, u32>,
    ) -> Self {
        let hosting = info.effective_hosting();
        let capacity = info.capacity;
        let federation = info.federation.clone();
        let extensions = info.extensions.clone();
        let discord_url = info.discord_url.clone();
        let github_url = info.github_url.clone();
        Self {
            address: address.to_owned(),
            supported: version_allowed(&info),
            name: info.name,
            mode: info.authentication.mode,
            registration: info.authentication.registration_enabled,
            hosting,
            federation,
            extensions,
            extension_pings,
            capacity,
            ping_ms,
            discord_url,
            github_url,
            user,
            username_changes,
            sso_signed_in,
        }
    }
}

async fn measure_ping_ms(server: &Server) -> Option<u32> {
    let (host, port) = server.endpoint();
    measure_host_ping_ms(&host, port).await
}

async fn probe_pings(server: &Server, info: &Info) -> (Option<u32>, HashMap<String, u32>) {
    let ext_pings = match &info.extensions {
        Some(ext) if !ext.regions.is_empty() => measure_extension_pings(ext).await,
        _ => HashMap::new(),
    };
    let ping_ms = if let Some(pref) = server.preferred_region.as_deref()
        && let Some(&ms) = ext_pings.get(pref)
    {
        Some(ms)
    } else if !ext_pings.is_empty() {
        ext_pings.values().copied().min()
    } else {
        measure_ping_ms(server).await
    };
    (ping_ms, ext_pings)
}

#[tauri::command]
fn overview(app: State<'_, App>) -> Overview {
    app.overview_snapshot()
}

#[tauri::command]
fn select_server(app: State<'_, App>, address: String) -> Reply<Overview> {
    Ok(app.change(|settings, featured| {
        ensure!(settings.resolve_server(featured, &address).is_some(), "This server is not in the list.");
        settings.selected = address;
        Ok(())
    })?)
}

#[tauri::command]
async fn check_address(app: State<'_, App>, address: String) -> Reply<Probe> {
    let server = Server::new("Server", &address)?;
    ensure_new(&app.settings(), &app.featured(), &server)?;
    let backend = Backend::new(&server)?;
    let info = backend.info().await?;
    if let Some(identity) = backend.identity() {
        app.checked.lock().unwrap().insert(server.address.clone(), identity);
    }
    let (ping_ms, ext_pings) = probe_pings(&server, &info).await;
    Ok(Probe::of(&server.address, info, None, None, false, ping_ms, ext_pings))
}

#[tauri::command]
fn add_server(app: State<'_, App>, name: String, address: String) -> Reply<Overview> {
    let mut server = Server::new(&name, &address)?;
    server.identity = app.checked.lock().unwrap().remove(&server.address);
    log::write(format!("Added the server {} ({})", server.name, server.address));
    Ok(app.change(|settings, featured| {
        ensure_new(settings, featured, &server)?;
        settings.selected = server.address.clone();
        settings.servers.push(server);
        Ok(())
    })?)
}

fn ensure_new(settings: &Settings, featured: &[FeaturedServer], server: &Server) -> anyhow::Result<()> {
    ensure!(
        !featured.iter().any(|known| known.address == server.address)
            && !settings.servers.iter().any(|known| known.address == server.address),
        "This server is already in the list."
    );
    Ok(())
}

#[tauri::command]
fn rename_server(app: State<'_, App>, address: String, name: String) -> Reply<Overview> {
    let renamed = Server::new(&name, &address)?;
    Ok(app.change(|settings, featured| {
        ensure!(!featured.iter().any(|s| s.address == renamed.address), "Featured servers cannot be renamed.");
        let server = settings.servers.iter_mut().find(|server| server.address == renamed.address).context("This server is not in the list.")?;
        server.name = renamed.name;
        Ok(())
    })?)
}

#[tauri::command]
fn remove_server(app: State<'_, App>, address: String) -> Reply<Overview> {
    Ok(app.change(|settings, featured| {
        ensure!(!featured.iter().any(|s| s.address == address), "Featured servers cannot be removed.");
        settings.servers.retain(|server| server.address != address);
        if settings.selected == address {
            settings.selected = settings.selected_server(featured).address;
        }
        Ok(())
    })?)
}

#[tauri::command]
fn trust_again(app: State<'_, App>, address: String) -> Reply<Overview> {
    log::write(format!("Trusting the new identity of {address}"));
    Ok(app.change(|settings, featured| settings.clear_identity(featured, &address))?)
}

#[tauri::command]
fn open_external_url(url: String) -> Reply<()> {
    let result = (|| -> anyhow::Result<()> {
        let parsed = Url::parse(url.trim()).context("Invalid web link.")?;
        ensure!(
            parsed.scheme() == "https" && parsed.has_host() && parsed.username().is_empty() && parsed.password().is_none() && url.len() <= 1024,
            "Only HTTPS links can be opened."
        );
        discord::open_browser(parsed.as_str()).map_err(|_| anyhow::anyhow!("Could not open the link in your browser."))?;
        Ok(())
    })();
    Ok(result?)
}

#[tauri::command]
fn set_player_name(app: State<'_, App>, name: String) -> Reply<Overview> {
    let name = name.trim().to_owned();
    Ok(app.change(|settings, _| {
        ensure!(!name.is_empty() && name.len() <= 64 && !name.chars().any(char::is_control), "Choose a name of up to 64 characters.");
        settings.player_name = name;
        Ok(())
    })?)
}

#[tauri::command]
fn set_multiple_instances(app: State<'_, App>, enabled: bool) -> Reply<Overview> {
    Ok(app.change(|settings, _| {
        settings.multiple_instances = enabled;
        Ok(())
    })?)
}

#[tauri::command]
fn set_p2p_mode(handle: AppHandle, app: State<'_, App>, enabled: bool) -> Reply<Overview> {
    let overview = app.change(|settings, _| {
        settings.p2p_mode = enabled;
        Ok(())
    })?;
    prepare_hosting(&handle);
    Ok(overview)
}

#[tauri::command]
fn set_input_fix(app: State<'_, App>, enabled: bool) -> Reply<Overview> {
    Ok(app.change(|settings, _| {
        settings.input_fix = enabled;
        Ok(())
    })?)
}

#[tauri::command]
fn set_server_p2p(app: State<'_, App>, address: String, enabled: bool) -> Reply<Overview> {
    Ok(app.change(|settings, featured| settings.set_prefer_p2p(featured, &address, enabled))?)
}

#[tauri::command]
fn set_server_region(app: State<'_, App>, address: String, region: Option<String>) -> Reply<Overview> {
    Ok(app.change(|settings, featured| settings.set_preferred_region(featured, &address, region))?)
}

#[tauri::command]
fn map_data(app: State<'_, App>) -> maps::Status {
    app.maps.lock().unwrap().clone()
}

/// Downloads the maps this PC can host, or stops that when hosting is switched off.
fn prepare_hosting(handle: &AppHandle) {
    let app = handle.state::<App>();
    let report = {
        let handle = handle.clone();
        move |status: maps::Status| {
            *handle.state::<App>().maps.lock().unwrap() = status.clone();
            let _ = handle.emit("maps", status);
        }
    };
    let mut download = app.download.lock().unwrap();
    if let Some(running) = download.take() { running.abort(); }
    if !app.settings().p2p_mode { report(maps::Status::default()); return; }
    let Ok(installation) = Installation::find() else { return };
    let host_dir = host::directory(&installation);
    let _ = host::ensure_extracted(&host_dir);
    let data = host_dir.join("data");
    if !data.join("data-packs.json").is_file() { report(maps::Status::default()); return; }
    let Some(build) = installation.build() else { return };
    report(maps::Status { state: maps::State::Checking, ..Default::default() });
    let handle = handle.clone();
    *download = Some(tauri::async_runtime::spawn(async move {
        let busy = || !handle.state::<App>().running.lock().unwrap().is_empty();
        if let Err(error) = maps::download(&data, &build, busy, &report).await {
            log::write(format!("Map data for hosting is incomplete: {error:#}"));
            let known = handle.state::<App>().maps.lock().unwrap().clone();
            report(maps::Status { state: maps::State::Failed, ..known });
        }
    }));
}

#[tauri::command]
async fn probe(app: State<'_, App>, address: String) -> Reply<Probe> {
    let server = app.server(&address)?;
    let (backend, info) = app.connect(&server).await?;
    let (ping_ms, ext_pings) = probe_pings(&server, &info).await;
    let mut sso_signed_in = false;
    let (user, username_changes) = match info.authentication.mode {
        Mode::Open => (None, None),
        Mode::Accounts | Mode::Discord => match stored_session(&backend, &server, &info, "").await? {
            Some((_, user, changes)) => (Some(user.username), changes),
            None => {
                let allow_auto_sso = info.authentication.mode == Mode::Discord
                    && !app.signed_out.lock().unwrap().contains(&server.address);
                if allow_auto_sso && let Some((user, changes)) = app.try_central_sso(&server, &backend, &info).await {
                    sso_signed_in = true;
                    (Some(user.username), changes)
                } else {
                    (None, None)
                }
            }
        },
    };
    Ok(Probe::of(&server.address, info, user, username_changes, sso_signed_in, ping_ms, ext_pings))
}

#[tauri::command]
async fn sign_in(app: State<'_, App>, username: String, mut password: String) -> Reply<Probe> {
    let result = sign_in_with(&app, &username, &password).await;
    password.zeroize();
    Ok(result?)
}

#[tauri::command]
async fn register(app: State<'_, App>, username: String, mut password: String) -> Reply<Probe> {
    let result = async {
        let server = app.selected_server();
        let (backend, _) = app.connect(&server).await?;
        backend.register(&username, &password).await?;
        log::write(format!("Created the account {username} on {}", server.name));
        sign_in_with(&app, &username, &password).await
    }.await;
    password.zeroize();
    Ok(result?)
}

async fn sign_in_with(app: &App, username: &str, password: &str) -> anyhow::Result<Probe> {
    let server = app.selected_server();
    let (backend, info) = app.connect(&server).await?;
    let session = backend.login(username, password).await?;
    ensure!(session.server_id == info.server_id && session.mode == info.authentication.mode, "The server settings changed. Please try again.");
    sessions::save(&sessions::key(&server.address, &info.server_id, Mode::Accounts, ""), &session.access_token)?;
    app.signed_out.lock().unwrap().remove(&server.address);
    log::write(format!("Signed in as {} on {}", session.user.username, server.name));
    let (ping_ms, ext_pings) = probe_pings(&server, &info).await;
    Ok(Probe::of(&server.address, info, Some(session.user.username), session.username_changes, false, ping_ms, ext_pings))
}

#[tauri::command]
async fn sign_in_discord(app: State<'_, App>) -> Reply<Probe> {
    let result = async {
        let server = app.selected_server();
        let (backend, info) = app.connect(&server).await?;
        ensure!(info.authentication.mode == Mode::Discord, "This server does not use Discord sign-in.");
        app.signed_out.lock().unwrap().remove(&server.address);
        // Try instant SSO from Central first; if not signed in on Central, fall back to browser OAuth.
        if let Some((user, changes)) = app.try_central_sso(&server, &backend, &info).await {
            let (ping_ms, ext_pings) = probe_pings(&server, &info).await;
            return Ok::<_, anyhow::Error>(Probe::of(&server.address, info, Some(user.username), changes, true, ping_ms, ext_pings));
        }
        let start = backend.discord_start().await?;
        let (code, state) = tauri::async_runtime::spawn_blocking(move || discord::authorize(&start)).await??;
        let session = backend.discord_exchange(&code, &state).await?;
        ensure!(session.server_id == info.server_id && session.mode == Mode::Discord, "The server settings changed. Please try again.");
        sessions::save(&sessions::key(&server.address, &info.server_id, Mode::Discord, ""), &session.access_token)?;
        log::write(format!("Signed in via Discord as {} on {}", session.user.username, server.name));
        let (ping_ms, ext_pings) = probe_pings(&server, &info).await;
        Ok::<_, anyhow::Error>(Probe::of(&server.address, info, Some(session.user.username), session.username_changes, false, ping_ms, ext_pings))
    }.await;
    Ok(result?)
}

#[tauri::command]
async fn change_username(app: State<'_, App>, username: String) -> Reply<Probe> {
    let result = async {
        let server = app.selected_server();
        let (backend, info) = app.connect(&server).await?;
        ensure!(info.authentication.mode == Mode::Discord, "Username changes are only available with Discord sign-in.");
        let Some((token, _)) = stored_user(&backend, &server, &info, "").await? else { bail!("Please sign in with Discord.") };
        let updated = backend.change_username(&token, username.trim()).await?;
        log::write(format!("Changed BattleCat username to {} on {}", updated.user.username, server.name));
        let (ping_ms, ext_pings) = probe_pings(&server, &info).await;
        Ok::<_, anyhow::Error>(Probe::of(&server.address, info, Some(updated.user.username), Some(updated.username_changes), false, ping_ms, ext_pings))
    }.await;
    Ok(result?)
}

#[tauri::command]
async fn sign_out(app: State<'_, App>) -> Reply<()> {
    let server = app.selected_server();
    let (backend, info) = app.connect(&server).await?;
    let key = sessions::key(&server.address, &info.server_id, info.authentication.mode, "");
    if let Some(token) = sessions::load(&key) {
        backend.logout(&token).await?;
    }
    sessions::remove(&key);
    app.signed_out.lock().unwrap().insert(server.address.clone());
    log::write(format!("Signed out of {}", server.name));
    Ok(())
}

#[tauri::command]
async fn change_password(app: State<'_, App>, mut current: String, mut new: String) -> Reply<()> {
    let result = async {
        let server = app.selected_server();
        let (backend, info) = app.connect(&server).await?;
        let Some((token, _)) = stored_user(&backend, &server, &info, "").await? else { bail!("Please sign in again.") };
        backend.change_password(&token, &current, &new).await?;
        log::write(format!("Changed the password on {}", server.name));
        Ok(())
    }.await;
    current.zeroize();
    new.zeroize();
    Ok(result?)
}

#[tauri::command]
async fn social(app: State<'_, App>, action: String, value: String) -> Reply<serde_json::Value> {
    let result = async {
        let settings = app.settings();
        let server = app.selected_server();
        let (backend, info) = app.connect(&server).await?;
        let mode = info.authentication.mode;
        let player = if mode == Mode::Open { app.player.as_deref().unwrap_or(&settings.player_name) } else { "" };
        let (token, user) = match stored_user(&backend, &server, &info, player).await? {
            Some(session) => session,
            None if action == "notifications" => return Ok(serde_json::Value::Null),
            None if mode == Mode::Accounts => bail!("Please sign in."),
            None if mode == Mode::Discord => bail!("Please sign in with Discord."),
            None => {
                let session = backend.connect(player).await?;
                ensure!(session.server_id == info.server_id && session.mode == mode, "The server settings changed. Please try again.");
                sessions::save(&sessions::key(&server.address, &info.server_id, mode, player), &session.access_token)?;
                (session.access_token, session.user)
            }
        };
        let token = zeroize::Zeroizing::new(token);
        let build = crate::game::Installation::find().ok().and_then(|game| game.build())
            .filter(|build| info.allowed_builds.contains(build));
        if action.starts_with("party/") {
            ensure!(build.is_some(), "Start a supported installation to manage a party.");
        }
        let operation = if action == "notifications" { "snapshot" } else { &action };
        let data = backend.social(&token, build.as_deref(), operation, &value).await?;
        Ok(serde_json::json!({ "profile": user.id, "data": data }))
    }.await;
    Ok(result?)
}

#[tauri::command]
fn update_status(app: State<'_, App>) -> Status {
    app.update.lock().unwrap().clone()
}

#[tauri::command]
fn retry_update(handle: AppHandle, app: State<'_, App>) {
    if !app.update.lock().unwrap().busy() {
        start_update(handle);
    }
}

#[tauri::command]
fn open_logs() -> Reply<()> {
    crate::discord::open_browser(&settings::directory().to_string_lossy()).map_err(|_| anyhow::anyhow!("The log folder could not be opened."))?;
    Ok(())
}

fn report_update(handle: &AppHandle, status: Status) {
    *handle.state::<App>().update.lock().unwrap() = status.clone();
    let _ = handle.emit("update", status);
}

fn start_update(handle: AppHandle) {
    report_update(&handle, Status::Checking);
    tauri::async_runtime::spawn(async move {
        let progress = handle.clone();
        let task = tauri::async_runtime::spawn(async move { update::run(|status| report_update(&progress, status)).await });
        let (status, restart) = match task.await {
            Ok(result) => result,
            Err(error) => {
                log::write(format!("The update stopped unexpectedly: {error}"));
                let version = update::installed_version(&crate::game::launcher_directory());
                (Status::Failed { version, message: "The update stopped unexpectedly. Try again, or send launcher.log to the BattleCat team.".into(),
                    detail: error.to_string() }, false)
            }
        };
        if restart {
            report_update(&handle, status);
            if update::relaunch() {
                handle.exit(0);
                return;
            }
            let version = update::installed_version(&crate::game::launcher_directory());
            report_update(&handle, Status::Failed { version, message: "The update is installed, but the launcher could not restart. Close it and start it again.".into(),
                detail: String::new() });
            return;
        }
        report_update(&handle, status);
    });
}

fn refresh_featured(handle: AppHandle) {
    tauri::async_runtime::spawn(async move {
        match featured::fetch().await {
            Ok(list) => {
                let app = handle.state::<App>();
                let changed = {
                    let mut current = app.featured.lock().unwrap();
                    if *current != list {
                        *current = list;
                        true
                    } else {
                        false
                    }
                };
                if changed {
                    log::write("Refreshed featured servers list");
                    let _ = handle.emit("featured", app.overview_snapshot());
                }
            }
            Err(error) => {
                log::write(format!("Featured servers refresh skipped: {error:#}"));
            }
        }
    });
}

async fn queue_session(app: &App) -> anyhow::Result<(Backend, String)> {
    let settings = app.settings();
    let server = app.selected_server();
    let (backend, info) = app.connect(&server).await?;
    let mode = info.authentication.mode;
    let player = if mode == Mode::Open {
        app.player.clone().unwrap_or_else(|| settings.player_name.clone())
    } else {
        String::new()
    };
    let profile = sessions::key(&server.address, &info.server_id, mode, &player);
    let token = match stored_user(&backend, &server, &info, &player).await? {
        Some((token, _)) => token,
        None if mode == Mode::Accounts => bail!("Please sign in."),
        None if mode == Mode::Discord => bail!("Please sign in with Discord."),
        None => {
            let session = backend.connect(&player).await?;
            sessions::save(&profile, &session.access_token)?;
            session.access_token
        }
    };
    Ok((backend, token))
}

#[tauri::command]
async fn queue_join(app: State<'_, App>) -> Reply<QueueStatus> {
    let (backend, token) = queue_session(&app).await?;
    Ok(backend.queue_join(&token).await?)
}

#[tauri::command]
async fn queue_status(app: State<'_, App>) -> Reply<QueueStatus> {
    let (backend, token) = queue_session(&app).await?;
    Ok(backend.queue_status(&token).await?)
}

#[tauri::command]
async fn queue_leave(app: State<'_, App>) -> Reply<()> {
    if let Ok((backend, token)) = queue_session(&app).await {
        let _ = backend.queue_leave(&token).await;
    }
    Ok(())
}

#[tauri::command]
fn check_files() -> Option<files::Report> {
    files::check(&Installation::find().ok()?)
}

#[tauri::command]
async fn play(handle: AppHandle, app: State<'_, App>) -> Reply<()> {
    if app.update.lock().unwrap().busy() {
        return Err(anyhow::anyhow!("Wait until the update has finished.").into());
    }
    let settings = app.settings();
    let featured = app.featured();
    let player = app.player.clone().unwrap_or_else(|| settings.player_name.clone());
    let (start, identity) = play::prepare(&settings, &featured, &player).await?;
    let selected_address = settings.selected_server(&featured).address;
    app.change(|settings, _| { settings.remember(&selected_address, identity); Ok(()) })?;
    app.claim(&start.profile, start.mode)?;
    let profile = start.profile.clone();
    let started = async {
        tauri::async_runtime::spawn_blocking(move || {
            let game = start.launch()?;
            game.wait_ready().map(|_| game)
        }).await?
    }.await;
    let game = match started {
        Ok(game) => game,
        Err(error) => {
            app.release(&profile);
            return Err(error.into());
        }
    };
    log::write("The game is connected");
    let _ = handle.emit("games", app.running.lock().unwrap().len());
    if let Some(window) = handle.get_webview_window("main") {
        let _ = window.minimize();
    }
    std::thread::spawn(move || {
        let code = game.wait_exit();
        log::write(format!("The game closed (code {code:#x})"));
        let running = handle.state::<App>().release(&profile);
        let _ = handle.emit("games", running);
        if running == 0 && let Some(window) = handle.get_webview_window("main") {
            let _ = window.unminimize();
        }
    });
    Ok(())
}

struct Options {
    play: bool,
    player: Option<String>,
}

impl Options {
    fn parse(mut args: impl Iterator<Item = String>) -> Self {
        let mut options = Self { play: false, player: None };
        while let Some(arg) = args.next() {
            match arg.as_str() {
                "--play" => options.play = true,
                "--player" => options.player = args.next().map(|name| name.trim().to_owned()).filter(|name| !name.is_empty()),
                _ => {}
            }
        }
        options
    }
}

pub fn run() {
    log::open();
    log::write(concat!("BattleCat Launcher ", env!("CARGO_PKG_VERSION")));
    let options = Options::parse(std::env::args().skip(1));
    if options.play {
        let (status, restart) = tauri::async_runtime::block_on(update::run(|_| {}));
        if restart && update::relaunch() {
            return;
        }
        if let Status::Failed { message, .. } = status {
            log::write(format!("Starting without the update: {message}"));
        }
        if let Err(error) = play::headless(options.player) {
            log::write(format!("Start failed: {error:#}"));
            std::process::exit(1);
        }
        return;
    }
    let app = App {
        settings: Mutex::new(settings::load()),
        featured: Mutex::new(featured::load_cached()),
        signed_out: Mutex::new(HashSet::new()),
        player: options.player,
        running: Mutex::new(Vec::new()),
        checked: Mutex::new(HashMap::new()),
        update: Mutex::new(Status::Checking),
        maps: Mutex::default(),
        download: Mutex::default(),
    };
    let built = tauri::Builder::default()
        .manage(app)
        .setup(|tauri| {
            start_update(tauri.handle().clone());
            refresh_featured(tauri.handle().clone());
            prepare_hosting(tauri.handle());
            Ok(())
        })
        .invoke_handler(tauri::generate_handler![
            overview, select_server, check_address, add_server, rename_server, remove_server,
            trust_again, open_external_url, set_player_name, set_multiple_instances, set_p2p_mode,
            set_input_fix, set_server_p2p, set_server_region, map_data, update_status, retry_update, open_logs, probe,
            sign_in, register, sign_in_discord, change_username, sign_out, change_password, social,
            queue_join, queue_status, queue_leave, check_files, play
        ])
        .run(tauri::generate_context!());
    if let Err(error) = built {
        log::write(format!("The window could not open: {error}"));
    }
}
