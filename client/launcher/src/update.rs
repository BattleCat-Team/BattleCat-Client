use std::collections::HashSet;
use std::fs;
use std::io::{Read, Write};
use std::path::{Component, Path, PathBuf};

use anyhow::{Context, ensure};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};

const REPOSITORY: &str = "BattleCat-Team/BattleCat-Assets";
const MANIFEST: &str = "client-manifest.json";
const STAGING: &str = "battlecat/update";
const VERSION_FILE: &str = "battlecat/client-version.txt";
const OLD_SUFFIX: &str = ".battlecat-old";
const MAX_FILE_BYTES: u64 = 256 * 1024 * 1024;
const MAX_MANIFEST_BYTES: u64 = 1024 * 1024;
const PROTECTED: [&str; 3] = ["xdefiant.exe", "xdefiant_be.exe", "version.txt"];

#[derive(Deserialize)]
struct Release {
    tag_name: String,
    draft: bool,
    prerelease: bool,
    assets: Vec<Asset>,
}

#[derive(Deserialize)]
struct Asset {
    name: String,
    browser_download_url: String,
}

#[derive(Debug, Deserialize)]
pub struct Manifest {
    pub version: u32,
    pub files: Vec<Entry>,
}

#[derive(Debug, Deserialize)]
pub struct Entry {
    pub path: String,
    pub size: u64,
    pub sha256: String,
    pub asset: String,
}

#[derive(Clone, Debug, Serialize)]
#[serde(tag = "state", rename_all = "camelCase")]
pub enum Status {
    Checking,
    Downloading { version: u32, received: u64, total: u64 },
    Installing { version: u32 },
    Ready { version: Option<u32>, updated: bool },
    Restarting { version: u32 },
    Failed { version: Option<u32>, message: String, detail: String },
}

#[derive(Debug)]
enum Problem {
    NoRelease,
    BadList(String),
    Damaged(String),
    Locked(String),
}

impl std::fmt::Display for Problem {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::NoRelease => write!(formatter, "no client release is published"),
            Self::BadList(reason) => write!(formatter, "invalid file list: {reason}"),
            Self::Damaged(path) => write!(formatter, "{path} arrived damaged"),
            Self::Locked(path) => write!(formatter, "{path} could not be replaced"),
        }
    }
}

impl std::error::Error for Problem {}

pub fn explain(error: &anyhow::Error) -> String {
    if let Some(problem) = error.downcast_ref::<Problem>() {
        return match problem {
            Problem::NoRelease => "No update has been published yet. You can play with the files you have.".into(),
            Problem::BadList(_) => "The published update is incomplete or broken. Nothing was changed. Tell the BattleCat team.".into(),
            Problem::Damaged(path) => format!("{path} arrived damaged. Nothing was changed. Try again."),
            Problem::Locked(path) => format!("{path} is in use or blocked by antivirus, so nothing was changed. Close the game or add the game folder to your antivirus exclusions, then try again."),
        };
    }
    for cause in error.chain() {
        if let Some(error) = cause.downcast_ref::<reqwest::Error>() {
            return match error.status().map(|status| status.as_u16()) {
                Some(403 | 429) => "GitHub is limiting update checks right now. Try again in a few minutes.".into(),
                Some(status) => format!("GitHub answered with an error ({status}). Try again later."),
                None if error.is_timeout() => "The download took too long. Check your internet connection and try again.".into(),
                None => "GitHub can't be reached. Check your internet connection and try again.".into(),
            };
        }
        if let Some(error) = cause.downcast_ref::<std::io::Error>() {
            match error.kind() {
                std::io::ErrorKind::PermissionDenied => return "The launcher may not change files in the game folder. Move the game out of Program Files or start the launcher as administrator.".into(),
                std::io::ErrorKind::StorageFull => return "The drive with the game is full. Free some space and try again.".into(),
                _ => {}
            }
        }
    }
    "The update failed. Try again, or send launcher.log to the BattleCat team.".into()
}

impl Status {
    pub fn busy(&self) -> bool {
        matches!(self, Self::Checking | Self::Downloading { .. } | Self::Installing { .. } | Self::Restarting { .. })
    }
}

pub fn installed_version(directory: &Path) -> Option<u32> {
    fs::read_to_string(directory.join(VERSION_FILE)).ok()?.trim().parse().ok()
}

pub async fn run(report: impl Fn(Status)) -> (Status, bool) {
    let Some(directory) = game_directory() else {
        return (Status::Ready { version: None, updated: false }, false);
    };
    remove_old_files(&directory);
    report(Status::Checking);
    match update(&directory, &report).await {
        Ok((version, updated, restart)) => {
            if restart {
                (Status::Restarting { version }, true)
            } else {
                (Status::Ready { version: Some(version), updated }, false)
            }
        }
        Err(error) => {
            crate::log::write(format!("Update failed: {error:#}"));
            (Status::Failed { version: installed_version(&directory), message: explain(&error), detail: format!("{error:#}") }, false)
        }
    }
}

fn game_directory() -> Option<PathBuf> {
    if std::env::var_os("BATTLECAT_NO_UPDATE").is_some_and(|value| value == "1") {
        crate::log::write("Updates are off (BATTLECAT_NO_UPDATE=1)");
        return None;
    }
    let directory = crate::game::launcher_directory();
    if !directory.join("XDefiant.exe").is_file() {
        crate::log::write("Updates are off: the launcher is not in a game folder");
        return None;
    }
    Some(directory)
}

async fn update(directory: &Path, report: &impl Fn(Status)) -> anyhow::Result<(u32, bool, bool)> {
    let client = reqwest::Client::builder()
        .user_agent(concat!("BattleCatLauncher/", env!("CARGO_PKG_VERSION")))
        .https_only(true)
        .connect_timeout(std::time::Duration::from_secs(10))
        .timeout(std::time::Duration::from_secs(600))
        .build()?;
    let releases: Vec<Release> = client.get(format!("https://api.github.com/repos/{REPOSITORY}/releases?per_page=100"))
        .header("Accept", "application/vnd.github+json").send().await.context("GitHub is not reachable")?
        .error_for_status().context("GitHub did not list the releases")?.json().await.context("GitHub sent an invalid release list")?;
    let Some((version, release)) = newest(&releases) else { return Err(Problem::NoRelease.into()) };
    let manifest_url = &release.assets.iter().find(|asset| asset.name == MANIFEST)
        .ok_or_else(|| Problem::BadList(format!("client-{version} has no {MANIFEST}")))?.browser_download_url;
    let manifest: Manifest = serde_json::from_slice(&download(&client, manifest_url, MAX_MANIFEST_BYTES, |_| {}).await?)
        .map_err(|error| Problem::BadList(error.to_string()))?;
    if manifest.version != version {
        return Err(Problem::BadList(format!("the file list of client-{version} names version {}", manifest.version)).into());
    }
    validate(&manifest, &release.assets).map_err(|error| Problem::BadList(format!("{error:#}")))?;

    let changed: Vec<&Entry> = manifest.files.iter().filter(|entry| !matches(&directory.join(&entry.path), entry)).collect();
    if changed.is_empty() {
        record_version(directory, version);
        return Ok((version, false, false));
    }
    crate::log::write(format!("Updating to client-{version}: {}", changed.iter().map(|entry| entry.path.as_str()).collect::<Vec<_>>().join(", ")));

    let staging = directory.join(STAGING);
    let _ = fs::remove_dir_all(&staging);
    fs::create_dir_all(&staging)?;
    let total: u64 = changed.iter().map(|entry| entry.size).sum();
    let mut received = 0;
    let mut staged = Vec::new();
    for (index, entry) in changed.iter().enumerate() {
        let url = &release.assets.iter().find(|asset| asset.name == entry.asset).expect("validated").browser_download_url;
        let before = received;
        let bytes = download(&client, url, entry.size, |count| report(Status::Downloading { version, received: before + count, total })).await
            .with_context(|| format!("downloading {}", entry.path))?;
        if bytes.len() as u64 != entry.size || digest(&bytes) != entry.sha256 {
            return Err(Problem::Damaged(entry.path.clone()).into());
        }
        received += entry.size;
        let path = staging.join(index.to_string());
        fs::write(&path, &bytes)?;
        staged.push((path, directory.join(&entry.path)));
    }

    report(Status::Installing { version });
    install(directory, &staged)?;
    let _ = fs::remove_dir_all(&staging);
    remove_old_files(directory);
    record_version(directory, version);
    let launcher = std::env::current_exe().ok().and_then(|path| fs::canonicalize(path).ok());
    let restart = launcher.is_some_and(|launcher| staged.iter().any(|(_, target)| fs::canonicalize(target).is_ok_and(|target| target == launcher)));
    crate::log::write(format!("Updated to client-{version}"));
    Ok((version, true, restart))
}

fn client_version(tag: &str) -> Option<u32> {
    let number = tag.strip_prefix("client-")?;
    if number.is_empty() || number.len() > 9 || !number.bytes().all(|byte| byte.is_ascii_digit()) || number.starts_with('0') {
        return None;
    }
    number.parse().ok()
}

fn newest(releases: &[Release]) -> Option<(u32, &Release)> {
    releases.iter().filter(|release| !release.draft && !release.prerelease)
        .filter_map(|release| Some((client_version(&release.tag_name)?, release)))
        .max_by_key(|(version, _)| *version)
}

fn validate(manifest: &Manifest, assets: &[Asset]) -> anyhow::Result<()> {
    ensure!(!manifest.files.is_empty(), "the file list is empty");
    let mut seen = HashSet::new();
    for entry in &manifest.files {
        ensure!(safe_path(&entry.path), "the file list names an unsafe path: {}", entry.path);
        ensure!(seen.insert(entry.path.to_ascii_lowercase()), "the file list names {} twice", entry.path);
        ensure!(entry.size <= MAX_FILE_BYTES, "{} is too large", entry.path);
        ensure!(entry.sha256.len() == 64 && entry.sha256.bytes().all(|byte| matches!(byte, b'0'..=b'9' | b'a'..=b'f')),
            "{} has an invalid digest", entry.path);
        ensure!(assets.iter().any(|asset| asset.name == entry.asset), "the release is missing {}", entry.asset);
    }
    Ok(())
}

fn safe_path(path: &str) -> bool {
    let relative = Path::new(path);
    !path.is_empty() && !path.contains('\\') && !path.contains(':')
        && relative.components().all(|component| matches!(component, Component::Normal(_)))
        && relative.file_name().and_then(|name| name.to_str())
            .is_some_and(|name| !name.ends_with(OLD_SUFFIX) && !PROTECTED.contains(&name.to_ascii_lowercase().as_str()))
        && !path.to_ascii_lowercase().starts_with(&format!("{STAGING}/"))
}

fn digest(bytes: &[u8]) -> String {
    Sha256::digest(bytes).iter().map(|byte| format!("{byte:02x}")).collect()
}

fn matches(path: &Path, entry: &Entry) -> bool {
    let Ok(metadata) = fs::metadata(path) else { return false };
    if !metadata.is_file() || metadata.len() != entry.size { return false; }
    let Ok(mut file) = fs::File::open(path) else { return false };
    let mut hasher = Sha256::new();
    let mut buffer = vec![0; 1 << 16];
    loop {
        match file.read(&mut buffer) {
            Ok(0) => break,
            Ok(count) => hasher.update(&buffer[..count]),
            Err(_) => return false,
        }
    }
    hasher.finalize().iter().map(|byte| format!("{byte:02x}")).collect::<String>() == entry.sha256
}

async fn download(client: &reqwest::Client, url: &str, limit: u64, progress: impl Fn(u64)) -> anyhow::Result<Vec<u8>> {
    let mut response = client.get(url).send().await?.error_for_status()?;
    let mut bytes = Vec::new();
    let mut reported = 0;
    while let Some(chunk) = response.chunk().await? {
        ensure!(bytes.len() as u64 + chunk.len() as u64 <= limit, "the download is larger than announced");
        bytes.extend_from_slice(&chunk);
        if bytes.len() - reported >= 256 * 1024 {
            reported = bytes.len();
            progress(reported as u64);
        }
    }
    progress(bytes.len() as u64);
    Ok(bytes)
}

fn install(directory: &Path, staged: &[(PathBuf, PathBuf)]) -> anyhow::Result<()> {
    let shown = |target: &Path| target.strip_prefix(directory).unwrap_or(target).to_string_lossy().replace('\\', "/");
    let mut done: Vec<(&Path, Option<PathBuf>)> = Vec::new();
    let result = (|| -> anyhow::Result<()> {
        for (source, target) in staged {
            if let Some(parent) = target.parent() { fs::create_dir_all(parent)?; }
            let aside = target.is_file().then(|| aside(target));
            if let Some(aside) = &aside {
                let _ = fs::remove_file(aside);
                fs::rename(target, aside).map_err(|error| anyhow::Error::new(error).context(Problem::Locked(shown(target))))?;
            }
            done.push((target, aside));
            fs::rename(source, target).with_context(|| format!("placing {}", target.display()))?;
        }
        Ok(())
    })();
    if result.is_err() {
        for (target, aside) in done.into_iter().rev() {
            if let Some(aside) = aside {
                let _ = fs::remove_file(target);
                let _ = fs::rename(aside, target);
            }
            else {
                let _ = fs::remove_file(target);
            }
        }
    }
    result
}

fn aside(target: &Path) -> PathBuf {
    let mut name = target.file_name().expect("a file").to_os_string();
    name.push(OLD_SUFFIX);
    target.with_file_name(name)
}

fn remove_old_files(directory: &Path) {
    let folders = std::iter::once(directory.to_path_buf()).chain(fs::read_dir(directory).into_iter().flatten().flatten()
        .filter(|entry| entry.file_type().is_ok_and(|kind| kind.is_dir())).map(|entry| entry.path()));
    for folder in folders {
        for entry in fs::read_dir(&folder).into_iter().flatten().flatten() {
            if entry.file_name().to_string_lossy().ends_with(OLD_SUFFIX) {
                let _ = fs::remove_file(entry.path());
            }
        }
    }
}

fn record_version(directory: &Path, version: u32) {
    if installed_version(directory) == Some(version) { return; }
    let path = directory.join(VERSION_FILE);
    let written = path.parent().map_or(Ok(()), fs::create_dir_all)
        .and_then(|_| fs::File::create(&path)).and_then(|mut file| writeln!(file, "{version}"));
    if let Err(error) = written {
        crate::log::write(format!("Could not record the client version: {error}"));
    }
}

pub fn relaunch() -> bool {
    let started = std::env::current_exe().and_then(|launcher| std::process::Command::new(launcher).args(std::env::args_os().skip(1)).spawn());
    match started {
        Ok(_) => { crate::log::write("Restarting the updated launcher"); true }
        Err(error) => { crate::log::write(format!("The updated launcher did not start: {error}")); false }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn release(tag: &str, draft: bool, prerelease: bool) -> Release {
        Release { tag_name: tag.into(), draft, prerelease, assets: Vec::new() }
    }

    fn entry(path: &str, bytes: &[u8]) -> Entry {
        Entry { path: path.into(), size: bytes.len() as u64, sha256: digest(bytes), asset: path.replace('/', ".") }
    }

    fn scratch(name: &str) -> PathBuf {
        let directory = std::env::temp_dir().join(format!("battlecat-update-test-{name}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&directory);
        fs::create_dir_all(&directory).unwrap();
        directory
    }

    #[test]
    fn client_tags_are_numbered_and_data_pack_tags_are_not_clients() {
        assert_eq!(client_version("client-1"), Some(1));
        assert_eq!(client_version("client-42"), Some(42));
        for other in ["client-0", "client-01", "client-", "client-1a", "main_1963-v6", "s02_65-v1", "Client-1", "client-1-v2"] {
            assert_eq!(client_version(other), None, "{other}");
        }
    }

    #[test]
    fn the_newest_published_client_release_wins() {
        let releases = [release("main_1963-v9", false, false), release("client-3", false, false), release("client-12", false, false),
            release("client-13", true, false), release("client-14", false, true)];
        assert_eq!(newest(&releases).map(|(version, release)| (version, release.tag_name.as_str())), Some((12, "client-12")));
        assert!(newest(&[release("main_1963-v1", false, false)]).is_none());
    }

    #[test]
    fn file_lists_name_only_plain_paths_outside_the_game_files() {
        for good in ["BattleCatLauncher.exe", "inject/BattleCat.dll", "BattlEye/BELauncher.ini", "battlecat/licenses/THIRD_PARTY.txt"] {
            assert!(safe_path(good), "{good}");
        }
        for bad in ["", "../x.dll", "inject/../../x.dll", "/etc/passwd", "C:/x.dll", "inject\\x.dll", "XDefiant.exe",
            "xdefiant_be.exe", "version.txt", "inject/BattleCat.dll.battlecat-old", "battlecat/update/0", "./x.dll"] {
            assert!(!safe_path(bad), "{bad}");
        }
        let assets = vec![Asset { name: "a.dll".into(), browser_download_url: String::new() }];
        let one = |path: &str| Entry { path: path.into(), size: 1, sha256: "0".repeat(64), asset: "a.dll".into() };
        assert!(validate(&Manifest { version: 1, files: vec![one("a.dll")] }, &assets).is_ok());
        assert!(validate(&Manifest { version: 1, files: vec![one("a.dll"), one("A.DLL")] }, &assets).is_err(), "duplicates");
        assert!(validate(&Manifest { version: 1, files: vec![Entry { asset: "missing".into(), ..one("a.dll") }] }, &assets).is_err());
        assert!(validate(&Manifest { version: 1, files: vec![Entry { sha256: "XYZ".into(), ..one("a.dll") }] }, &assets).is_err());
        assert!(validate(&Manifest { version: 1, files: Vec::new() }, &assets).is_err());
    }

    #[test]
    fn only_files_with_the_listed_size_and_digest_match() {
        let directory = scratch("match");
        let file = directory.join("a.dll");
        fs::write(&file, b"new").unwrap();
        assert!(matches(&file, &entry("a.dll", b"new")));
        assert!(!matches(&file, &entry("a.dll", b"old")), "same size, other content");
        assert!(!matches(&file, &entry("a.dll", b"newer")));
        assert!(!matches(&directory.join("missing.dll"), &entry("missing.dll", b"new")));
        fs::remove_dir_all(directory).unwrap();
    }

    #[test]
    fn installing_replaces_files_and_creates_folders() {
        let directory = scratch("install");
        fs::write(directory.join("a.dll"), b"old").unwrap();
        fs::write(directory.join("0"), b"new").unwrap();
        fs::write(directory.join("1"), b"added").unwrap();
        install(&directory, &[(directory.join("0"), directory.join("a.dll")), (directory.join("1"), directory.join("inject").join("b.dll"))]).unwrap();
        assert_eq!(fs::read(directory.join("a.dll")).unwrap(), b"new");
        assert_eq!(fs::read(directory.join("inject").join("b.dll")).unwrap(), b"added");
        assert_eq!(fs::read(directory.join("a.dll.battlecat-old")).unwrap(), b"old", "kept until the next cleanup");
        remove_old_files(&directory);
        assert!(!directory.join("a.dll.battlecat-old").exists());
        fs::remove_dir_all(directory).unwrap();
    }

    #[test]
    fn a_failed_install_puts_the_previous_files_back() {
        let directory = scratch("rollback");
        fs::write(directory.join("a.dll"), b"old a").unwrap();
        fs::write(directory.join("b.dll"), b"old b").unwrap();
        fs::write(directory.join("0"), b"new a").unwrap();
        let result = install(&directory, &[(directory.join("0"), directory.join("a.dll")), (directory.join("1"), directory.join("b.dll"))]);
        assert!(result.is_err());
        assert_eq!(fs::read(directory.join("a.dll")).unwrap(), b"old a");
        assert_eq!(fs::read(directory.join("b.dll")).unwrap(), b"old b");
        assert!(!directory.join("a.dll.battlecat-old").exists() && !directory.join("b.dll.battlecat-old").exists());
        fs::remove_dir_all(directory).unwrap();
    }

    #[test]
    fn failures_are_explained_in_words_a_player_can_act_on() {
        let explained = |error: anyhow::Error| explain(&error);
        assert!(explained(Problem::NoRelease.into()).starts_with("No update has been published"));
        assert!(explained(Problem::Damaged("inject/BattleCat.dll".into()).into()).starts_with("inject/BattleCat.dll arrived damaged"));
        let locked = anyhow::Error::new(std::io::Error::from(std::io::ErrorKind::PermissionDenied)).context(Problem::Locked("uplay_r264.dll".into()));
        assert!(explained(locked).starts_with("uplay_r264.dll is in use"), "the problem wins over the io error under it");
        let denied = anyhow::Error::new(std::io::Error::from(std::io::ErrorKind::PermissionDenied)).context("creating the staging folder");
        assert!(explained(denied).contains("Program Files"));
        let full = anyhow::Error::new(std::io::Error::from(std::io::ErrorKind::StorageFull));
        assert!(explained(full).contains("is full"));
        assert!(explained(anyhow::anyhow!("something else")).starts_with("The update failed"));
    }

    #[cfg(windows)]
    #[test]
    fn a_file_held_open_by_another_program_is_named_and_kept() {
        use std::os::windows::fs::OpenOptionsExt;
        let directory = scratch("locked");
        fs::create_dir_all(directory.join("inject")).unwrap();
        let target = directory.join("inject").join("BattleCat.dll");
        fs::write(&target, b"old").unwrap();
        fs::write(directory.join("0"), b"new").unwrap();
        let held = fs::OpenOptions::new().read(true).share_mode(0).open(&target).unwrap();
        let error = install(&directory, &[(directory.join("0"), target.clone())]).unwrap_err();
        drop(held);
        assert!(explain(&error).starts_with("inject/BattleCat.dll is in use"), "{}", explain(&error));
        assert_eq!(fs::read(&target).unwrap(), b"old");
        fs::remove_dir_all(directory).unwrap();
    }

    #[test]
    fn the_recorded_version_is_read_back() {
        let directory = scratch("version");
        assert_eq!(installed_version(&directory), None);
        record_version(&directory, 7);
        assert_eq!(installed_version(&directory), Some(7));
        fs::remove_dir_all(directory).unwrap();
    }
}
