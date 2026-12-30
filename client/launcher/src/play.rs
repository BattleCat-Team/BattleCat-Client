use std::collections::HashMap;
use std::time::{Duration, Instant};

use anyhow::{Context, bail, ensure};
use tokio::net::{TcpStream, lookup_host};
use zeroize::Zeroize;

use crate::backend::{Backend, ExtensionsInfo, Info, Mode, PeerService, User, UsernameChanges};
use crate::featured::{self, FeaturedServer};
use crate::game::Installation;
use crate::host::Host;
use crate::launch::{self, Game};
use crate::servers::Server;
use crate::settings::{self, Settings};
use crate::trust::Identity;
use crate::{fonts, log, quest_files, sessions};

pub async fn measure_host_ping_ms(host: &str, port: u16) -> Option<u32> {
    let addr = tokio::time::timeout(Duration::from_secs(2), lookup_host((host, port)))
        .await.ok()?.ok()?.next()?;
    let started = Instant::now();
    tokio::time::timeout(Duration::from_secs(3), TcpStream::connect(addr)).await.ok()?.ok()?;
    Some(started.elapsed().as_millis().min(u32::MAX as u128) as u32)
}

pub async fn measure_extension_pings(extensions: &ExtensionsInfo) -> HashMap<String, u32> {
    let mut handles = Vec::new();
    for region in &extensions.regions {
        if !region.online {
            continue;
        }
        let id = region.id.clone();
        let address = region.address.clone();
        let port = region.ping_port;
        handles.push(tokio::spawn(async move {
            (id, measure_host_ping_ms(&address, port).await)
        }));
    }
    let mut pings = HashMap::new();
    for handle in handles {
        if let Ok((id, Some(ms))) = handle.await {
            pings.insert(id, ms);
        }
    }
    pings
}

pub async fn stored_session(backend: &Backend, server: &Server, info: &Info, player: &str) -> anyhow::Result<Option<(String, User, Option<UsernameChanges>)>> {
    let key = sessions::key(&server.address, &info.server_id, info.authentication.mode, player);
    let Some(token) = sessions::load(&key) else { return Ok(None) };
    match backend.session(&token).await? {
        Some((user, username_changes)) => Ok(Some((token, user, username_changes))),
        None => {
            sessions::remove(&key);
            Ok(None)
        }
    }
}

pub async fn stored_user(backend: &Backend, server: &Server, info: &Info, player: &str) -> anyhow::Result<Option<(String, User)>> {
    Ok(stored_session(backend, server, info, player).await?.map(|(token, user, _)| (token, user)))
}

pub fn version_allowed(info: &Info) -> bool {
    any_build() || Installation::find().ok().and_then(|installation| installation.build()).is_none_or(|build| info.allowed_builds.contains(&build))
}

fn any_build() -> bool {
    std::env::var("BATTLECAT_DEBUG_ANY_BUILD").is_ok_and(|value| value == "1")
}

pub struct Start {
    installation: Installation,
    service: Option<PeerService>,
    build: Option<String>,
    token: String,
    allow_hosting: bool,
    variables: Vec<(String, String)>,
    username: String,
    server: String,
    pub mode: Mode,
    pub profile: String,
}

impl Start {
    /// Starts the host program when connecting to a peer-to-peer server, and then the game.
    pub fn launch(self) -> anyhow::Result<Game> {
        let host = match &self.service {
            Some(service) => {
                let build = self.build.as_deref().context("Your game version is unknown.")?;
                Some(Host::start(&self.installation, service, build, &self.token, self.allow_hosting)?)
            }
            None => None,
        };
        let game = launch::start(&self.installation, &self.variables)?;
        if let Some(host) = host {
            host.attach(game.id)?;
        }
        log::write(format!("Started the game as {} on {} (process {})", self.username, self.server, game.id));
        Ok(game)
    }
}

impl Drop for Start {
    fn drop(&mut self) {
        self.variables.zeroize();
        self.token.zeroize();
    }
}

pub async fn prepare(settings: &Settings, featured: &[FeaturedServer], player: &str) -> anyhow::Result<(Start, Option<Identity>)> {
    let installation = Installation::find()?;
    let server = settings.selected_server(featured);
    let backend = Backend::new(&server)?;
    let info = backend.info().await?;
    let identity = server.identity.clone().or(backend.identity());
    let build = installation.build().or_else(|| info.allowed_builds.first().cloned());
    if let Some(detected) = installation.build().filter(|_| !any_build()) {
        ensure!(info.allowed_builds.contains(&detected), "This server does not support your game version.");
    }
    let hosting = info.effective_hosting();
    let use_p2p = info.services.peer.is_some() && hosting.p2p && (!hosting.dedicated || settings.p2p_mode);
    if use_p2p {
        ensure!(build.is_some(), "Your game version is unknown.");
    }
    let mode = info.authentication.mode;
    let player = if mode == Mode::Open { player } else { "" };
    let profile = sessions::key(&server.address, &info.server_id, mode, player);
    let (token, user) = match stored_user(&backend, &server, &info, player).await? {
        Some(session) => session,
        None if mode == Mode::Accounts => bail!("Please sign in."),
        None if mode == Mode::Discord => bail!("Please sign in with Discord."),
        None => {
            let session = backend.connect(player).await?;
            ensure!(session.server_id == info.server_id && session.mode == mode, "The server settings changed. Please try again.");
            sessions::save(&profile, &session.access_token)?;
            (session.access_token, session.user)
        }
    };
    let (routing_region, routing_pings) = if !use_p2p && let Some(ext) = &info.extensions {
        let pings = measure_extension_pings(ext).await;
        let region = server.preferred_region.clone().unwrap_or_else(|| "auto".to_owned());
        (Some(region), Some(pings))
    } else {
        (None, None)
    };
    let ticket = backend.game_ticket(&token, use_p2p, routing_region.as_deref(), routing_pings.as_ref()).await?;
    let (host, port) = server.endpoint();
    let mut variables = vec![
        ("BATTLECAT_USER_ID", user.id),
        ("BATTLECAT_USERNAME", user.username.clone()),
        ("BATTLECAT_SERVER_ID", info.server_id),
        ("BATTLECAT_MODE", match mode { Mode::Open => "open", Mode::Accounts | Mode::Discord => "accounts" }.to_owned()),
        ("BATTLECAT_TICKET", ticket),
        ("BATTLECAT_ACCESS_TOKEN", token.clone()),
        ("BATTLECAT_BACKEND_URL", server.address.clone()),
        ("BATTLECAT_BACKEND_HOST", host),
        ("BATTLECAT_BACKEND_PORT", port.to_string()),
        ("BATTLECAT_PROXY_LIST_HOST", info.services.proxy_list.host.clone()),
        ("BATTLECAT_PROXY_LIST_PORT", info.services.proxy_list.port.to_string()),
        ("BATTLECAT_COLLISION_IMPROVEMENTS", info.collision_improvements.to_string()),
        ("BATTLECAT_INPUT_FIX", settings.input_fix.to_string()),
        ("BATTLECAT_ALLOWED_BUILDS", info.allowed_builds.join(",")),
    ];
    if let Some(Identity::Key(key)) = &identity {
        variables.push(("BATTLECAT_SERVER_KEY", key.clone()));
    }
    variables.push(("BATTLECAT_SERVER_NAME", info.name.clone()));
    if let Some(version) = info.version {
        variables.push(("BATTLECAT_SERVER_VERSION", version));
    }
    if let Some(url) = info.discord_url {
        variables.push(("BATTLECAT_DISCORD_URL", url));
    }
    if let Some(url) = info.github_url {
        variables.push(("BATTLECAT_GITHUB_URL", url));
    }
    match fonts::prepare(&installation.directory, &settings::directory().join("fonts")) {
        Ok(directory) => variables.push(("BATTLECAT_FONTS", directory.to_string_lossy().into_owned())),
        Err(error) => log::write(format!("Overlay fonts unavailable: {error:#}")),
    }
    if let Some(quests) = info.quest_files.filter(|quests| build.as_ref() == Some(&quests.build)) {
        // Without them the game starts as usual and does not show the server's quests.
        match quest_files::prepare(&backend, &quests, &settings::directory().join("quest-files")).await {
            Ok(directory) => variables.push(("BATTLECAT_QUEST_FILES", directory.to_string_lossy().into_owned())),
            Err(error) => log::write(format!("Quest files unavailable: {error:#}")),
        }
    }
    if let Some(language) = &settings.install_language {
        variables.push(("BATTLECAT_INSTALL_LANGUAGE", language.clone()));
    }
    let variables = variables.into_iter().map(|(key, value)| (key.to_owned(), value)).collect();
    let start = Start {
        installation,
        service: if use_p2p { info.services.peer } else { None },
        build,
        token,
        allow_hosting: settings.p2p_mode || !hosting.dedicated,
        variables,
        username: user.username,
        server: server.name.clone(),
        mode,
        profile,
    };
    Ok((start, identity.filter(|_| server.identity.is_none())))
}

pub fn headless(player: Option<String>) -> anyhow::Result<()> {
    let mut settings = settings::load();
    let featured = featured::load_cached();
    let player = player.unwrap_or_else(|| settings.player_name.clone());
    let (start, identity) = tauri::async_runtime::block_on(prepare(&settings, &featured, &player))?;
    let address = settings.selected_server(&featured).address;
    if settings.remember(&address, identity) {
        settings::save(&settings)?;
    }
    let game = start.launch()?;
    if let Some(path) = std::env::var_os("BATTLECAT_DEBUG_PID_FILE") {
        std::fs::write(path, game.id.to_string())?;
    }
    game.wait_ready()?;
    log::write("The game is connected");
    Ok(())
}
