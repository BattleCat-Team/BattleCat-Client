use anyhow::{bail, ensure};
use zeroize::Zeroize;

use crate::backend::{Backend, Info, Mode, User, UsernameChanges};
use crate::game::Installation;
use crate::launch::{self, Game};
use crate::servers::Server;
use crate::settings::{self, Settings};
use crate::trust::Identity;
use crate::{fonts, log, sessions};

/// The stored session for this server and profile, while the server still accepts it.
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

/// The stored session for this server and profile, while the server still accepts it.
pub async fn stored_user(backend: &Backend, server: &Server, info: &Info, player: &str) -> anyhow::Result<Option<(String, User)>> {
    Ok(stored_session(backend, server, info, player).await?.map(|(token, user, _)| (token, user)))
}

/// Whether the server accepts the installed game; an installation without version file is not refused.
pub fn version_allowed(info: &Info) -> bool {
    Installation::find().ok().and_then(|installation| installation.build()).is_none_or(|build| info.allowed_builds.contains(&build))
}

/// A game start whose session is ready.
pub struct Start {
    installation: Installation,
    variables: Vec<(String, String)>,
    username: String,
    server: String,
    pub mode: Mode,
    /// The session's profile; each profile plays only once at a time.
    pub profile: String,
}

impl Start {
    /// Starts the game; the session's secrets are wiped once it has them.
    pub fn launch(self) -> anyhow::Result<Game> {
        let game = launch::start(&self.installation, &self.variables)?;
        log::write(format!("Started the game as {} on {} (process {})", self.username, self.server, game.id));
        Ok(game)
    }
}

impl Drop for Start {
    fn drop(&mut self) {
        self.variables.zeroize();
    }
}

/// Connects to the selected server and prepares the game's session. Returns the identity a server
/// proved on first contact, for the settings.
pub async fn prepare(settings: &Settings, player: &str) -> anyhow::Result<(Start, Option<Identity>)> {
    let installation = Installation::find()?;
    let server = settings.server();
    let backend = Backend::new(server)?;
    let info = backend.info().await?;
    let identity = server.identity.clone().or(backend.identity());
    if let Some(build) = installation.build() {
        ensure!(info.allowed_builds.contains(&build), "This server does not support your game version.");
    }
    let mode = info.authentication.mode;
    let player = if mode == Mode::Open { player } else { "" };
    let profile = sessions::key(&server.address, &info.server_id, mode, player);
    let (token, user) = match stored_user(&backend, server, &info, player).await? {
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
    let ticket = backend.game_ticket(&token).await?;
    let (host, port) = server.endpoint();
    let mut variables = vec![
        ("BATTLECAT_USER_ID", user.id),
        ("BATTLECAT_USERNAME", user.username.clone()),
        ("BATTLECAT_SERVER_ID", info.server_id),
        ("BATTLECAT_MODE", match mode { Mode::Open => "open", Mode::Accounts | Mode::Discord => "accounts" }.to_owned()),
        ("BATTLECAT_TICKET", ticket),
        ("BATTLECAT_ACCESS_TOKEN", token),
        ("BATTLECAT_BACKEND_URL", server.address.clone()),
        ("BATTLECAT_BACKEND_HOST", host),
        ("BATTLECAT_BACKEND_PORT", port.to_string()),
        ("BATTLECAT_PROXY_LIST_HOST", info.services.proxy_list.host.clone()),
        ("BATTLECAT_PROXY_LIST_PORT", info.services.proxy_list.port.to_string()),
        ("BATTLECAT_COLLISION_IMPROVEMENTS", info.collision_improvements.to_string()),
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
    // The overlay's fonts come from the player's game packages; without them it uses system fonts.
    match fonts::prepare(&installation.directory, &settings::directory().join("fonts")) {
        Ok(directory) => variables.push(("BATTLECAT_FONTS", directory.to_string_lossy().into_owned())),
        Err(error) => log::write(format!("Overlay fonts unavailable: {error:#}")),
    }
    if let Some(language) = &settings.install_language {
        variables.push(("BATTLECAT_INSTALL_LANGUAGE", language.clone()));
    }
    let variables = variables.into_iter().map(|(key, value)| (key.to_owned(), value)).collect();
    let start = Start { installation, variables, username: user.username, server: server.name.clone(), mode, profile };
    Ok((start, identity.filter(|_| server.identity.is_none())))
}

/// `--play`: starts the game with the saved settings without a window and returns once it connected.
pub fn headless(player: Option<String>) -> anyhow::Result<()> {
    let mut settings = settings::load();
    let player = player.unwrap_or_else(|| settings.player_name.clone());
    let (start, identity) = tauri::async_runtime::block_on(prepare(&settings, &player))?;
    let address = settings.server().address.clone();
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
