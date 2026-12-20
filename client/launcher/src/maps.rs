//! Map data this PC needs to host matches: the walls and walkable ground the game server plays with. It comes
//! from the published data packs (tools/install-data-packs.py in the server project installs the same files):
//! a release `<build>-v<version>` has a manifest and every file once, compressed as `<sha256>.z`.

use std::collections::BTreeMap;
use std::fs;
use std::io::Read;
use std::path::{Path, PathBuf};
use std::time::Duration;

use anyhow::{Context, ensure};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};

const MAX_FILE: u64 = 1 << 30;
const MAX_FILES: usize = 4096;

#[derive(Debug, Clone, Default, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Status {
    pub state: State,
    /// Maps this PC can host, of all maps in the pack.
    pub maps: usize,
    pub total: usize,
    pub megabytes_left: u64,
}

#[derive(Debug, Clone, Copy, Default, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub enum State {
    /// Hosting is switched off.
    #[default]
    Off,
    Checking,
    Downloading,
    /// A game is running.
    Paused,
    Ready,
    Failed,
}

#[derive(Deserialize)]
struct Release {
    tag_name: String,
    #[serde(default)]
    draft: bool,
    #[serde(default)]
    prerelease: bool,
}

#[derive(Deserialize)]
struct Manifest {
    build: String,
    version: u32,
    files: BTreeMap<String, File>,
}

#[derive(Clone, Deserialize)]
struct File {
    sha256: String,
    size: u64,
    packed: u64,
    release: String,
}

/// What is installed, as the server's tools record it.
#[derive(Default, Serialize, Deserialize)]
struct Record {
    build: String,
    version: u32,
    files: BTreeMap<String, String>,
}

/// `main_1963-v2` names the build and the version of a pack.
fn tag(name: &str) -> Option<(&str, u32)> {
    let (build, version) = name.rsplit_once("-v")?;
    let valid = !build.is_empty() && build.bytes().all(|byte| byte.is_ascii_lowercase() || byte.is_ascii_digit() || byte == b'_');
    Some((build, version.parse().ok().filter(|version| valid && *version > 0)?))
}

/// The map of `collision/<map>.bccol` or `navigation/<map>.bcnav`; None for any other name.
fn map_of(name: &str) -> Option<&str> {
    let map = name.strip_prefix("collision/").and_then(|name| name.strip_suffix(".bccol"))
        .or_else(|| name.strip_prefix("navigation/").and_then(|name| name.strip_suffix(".bcnav")))?;
    (!map.is_empty() && map.bytes().all(|byte| byte.is_ascii_lowercase() || byte.is_ascii_digit() || matches!(byte, b'-' | b'_'))).then_some(map)
}

impl Manifest {
    fn check(self, build: &str, version: u32) -> anyhow::Result<Self> {
        ensure!(self.build == build && self.version == version, "The map data names another version.");
        ensure!(!self.files.is_empty() && self.files.len() <= MAX_FILES && self.files.iter().all(|(name, file)| map_of(name).is_some()
            && file.sha256.len() == 64 && file.sha256.bytes().all(|byte| byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte))
            && file.size <= MAX_FILE && file.packed <= MAX_FILE && tag(&file.release).is_some()), "The map data is invalid.");
        Ok(self)
    }
}

/// The host program's data folder for one build.
struct Store {
    data: PathBuf,
    folder: String,
    record: Record,
}

impl Store {
    fn open(data: &Path, build: &str) -> anyhow::Result<Self> {
        let folder = fs::read_dir(data.join("builds")).context("BattleCat files are missing.")?.flatten().find(|entry| {
            fs::read(entry.path().join("build.json")).ok().and_then(|text| serde_json::from_slice::<serde_json::Value>(&text).ok())
                .is_some_and(|profile| profile["appBuildId"] == build)
        }).and_then(|entry| entry.file_name().into_string().ok()).context("Hosting is not available for this game version.")?;
        let mut store = Self { data: data.to_owned(), folder, record: Record::default() };
        store.record = fs::read(store.record_path()).ok().and_then(|text| serde_json::from_slice::<Record>(&text).ok())
            .filter(|record| record.build == build).unwrap_or_else(|| Record { build: build.to_owned(), ..Record::default() });
        Ok(store)
    }

    fn record_path(&self) -> PathBuf { self.data.join("packs").join(format!("{}.json", self.folder)) }

    fn path(&self, name: &str) -> PathBuf {
        let (kind, file) = name.split_once('/').expect("a checked name");
        self.data.join(kind).join(&self.folder).join(file)
    }

    fn has(&self, name: &str, file: &File) -> bool {
        self.record.files.get(name) == Some(&file.sha256) && fs::metadata(self.path(name)).is_ok_and(|found| found.len() == file.size)
    }

    fn missing<'a>(&self, manifest: &'a Manifest) -> Vec<(&'a str, &'a File)> {
        let mut missing: Vec<_> = manifest.files.iter().filter(|(name, file)| !self.has(name, file)).map(|(name, file)| (name.as_str(), file)).collect();
        // One map after the other, its walls last: a map counts as hostable once those are there.
        missing.sort_by_key(|(name, _)| (map_of(name), name.starts_with("collision/")));
        missing
    }

    fn install(&mut self, name: &str, file: &File, packed: &[u8]) -> anyhow::Result<()> {
        let mut data = Vec::with_capacity(file.size as usize);
        flate2::read::ZlibDecoder::new(packed).take(file.size + 1).read_to_end(&mut data).context("The map data is damaged.")?;
        let digest = Sha256::digest(&data).iter().map(|byte| format!("{byte:02x}")).collect::<String>();
        ensure!(data.len() as u64 == file.size && digest == file.sha256, "The map data is damaged.");
        let path = self.path(name);
        fs::create_dir_all(path.parent().expect("a folder"))?;
        let partial = path.with_extension(format!("{}.partial", std::process::id()));
        fs::write(&partial, data).and_then(|_| fs::rename(&partial, &path)).inspect_err(|_| { let _ = fs::remove_file(&partial); })
            .context("The map data cannot be saved. Is the disk full?")?;
        self.record.files.insert(name.to_owned(), file.sha256.clone());
        self.save()
    }

    fn save(&self) -> anyhow::Result<()> {
        let path = self.record_path();
        fs::create_dir_all(path.parent().expect("a folder"))?;
        fs::write(path, serde_json::to_vec_pretty(&self.record)?).context("The map data cannot be saved.")
    }
}

fn status(state: State, manifest: &Manifest, missing: &[(&str, &File)]) -> Status {
    let walls = |name: &&str| name.starts_with("collision/");
    let total = manifest.files.keys().filter(|name| name.starts_with("collision/")).count();
    Status { state, total, maps: total - missing.iter().filter(|(name, _)| walls(name)).count(),
        megabytes_left: missing.iter().map(|(_, file)| file.packed).sum::<u64>().div_ceil(1 << 20) }
}

/// Downloads what is missing, file by file; stopping it loses at most one file. `busy` holds it back while
/// a game runs.
pub async fn download(data: &Path, build: &str, busy: impl Fn() -> bool, report: impl Fn(Status)) -> anyhow::Result<()> {
    let mut store = Store::open(data, build)?;
    let repository = serde_json::from_slice::<serde_json::Value>(&fs::read(data.join("data-packs.json")).context("BattleCat files are missing.")?)?
        ["repository"].as_str().context("BattleCat files are damaged.")?.to_owned();
    let client = reqwest::Client::builder().https_only(true).connect_timeout(Duration::from_secs(10)).read_timeout(Duration::from_secs(30))
        .user_agent(concat!("BattleCatLauncher/", env!("CARGO_PKG_VERSION"))).build()?;
    let get = async |url: String| -> anyhow::Result<reqwest::Response> { Ok(client.get(url).send().await?.error_for_status()?) };
    let releases: Vec<Release> = get(format!("https://api.github.com/repos/{repository}/releases?per_page=100")).await?.json().await?;
    let version = releases.iter().filter(|release| !release.draft && !release.prerelease).filter_map(|release| tag(&release.tag_name))
        .filter(|(known, _)| *known == build).map(|(_, version)| version).max().context("No map data is published for this game version.")?;
    let files = format!("https://github.com/{repository}/releases/download");
    let manifest: Manifest = get(format!("{files}/{build}-v{version}/{build}-v{version}.json")).await?.json().await?;
    let manifest = manifest.check(build, version)?;
    loop {
        let missing = store.missing(&manifest);
        let Some((name, file)) = missing.first() else { break };
        if busy() {
            report(status(State::Paused, &manifest, &missing));
            while busy() { tokio::time::sleep(Duration::from_secs(2)).await; }
        }
        report(status(State::Downloading, &manifest, &missing));
        let mut response = get(format!("{files}/{}/{}.z", file.release, file.sha256)).await?;
        let mut packed = Vec::new();
        while let Some(chunk) = response.chunk().await? {
            ensure!((packed.len() + chunk.len()) as u64 <= file.packed, "The map data is larger than expected.");
            packed.extend_from_slice(&chunk);
        }
        store.install(name, file, &packed)?;
    }
    if store.record.version != version {
        store.record.version = version;
        store.record.files.retain(|name, _| manifest.files.contains_key(name));
        store.save()?;
    }
    report(status(State::Ready, &manifest, &[]));
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    fn packed(data: &[u8]) -> (File, Vec<u8>) {
        let mut encoder = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::fast());
        encoder.write_all(data).unwrap();
        let packed = encoder.finish().unwrap();
        let sha256 = Sha256::digest(data).iter().map(|byte| format!("{byte:02x}")).collect();
        (File { sha256, size: data.len() as u64, packed: packed.len() as u64, release: "main_1963-v2".into() }, packed)
    }

    #[test]
    fn names_stay_inside_the_data_folder() {
        assert_eq!(tag("main_1963-v12"), Some(("main_1963", 12)));
        for name in ["main_1963", "main_1963-v0", "-v1", "Main-v1", "client-2", "main_1963-vx"] { assert_eq!(tag(name), None, "{name}"); }
        assert_eq!(map_of("collision/el-barrio.bccol"), Some("el-barrio"));
        assert_eq!(map_of("navigation/practice.bcnav"), Some("practice"));
        for name in ["collision/../x.bccol", "collision/.bccol", "collision/a.exe", "x/a.bccol", "collision/a/b.bccol", "collision/A.bccol"] {
            assert_eq!(map_of(name), None, "{name}");
        }
    }

    /// Fetches what a host folder lacks from the published pack:
    /// `BATTLECAT_HOST_DATA=<game>/battlecat/host/data cargo test -- --ignored published`.
    #[test]
    #[ignore = "downloads from the published data packs"]
    fn the_published_pack_completes_a_host_folder() {
        let data = PathBuf::from(std::env::var_os("BATTLECAT_HOST_DATA").expect("BATTLECAT_HOST_DATA"));
        let reports = std::sync::Mutex::new(Vec::new());
        tauri::async_runtime::block_on(download(&data, "main_1963", || false, |status| {
            println!("{status:?}");
            reports.lock().unwrap().push(status);
        })).unwrap();
        let last = reports.lock().unwrap().pop().unwrap();
        assert_eq!((last.state, last.maps, last.megabytes_left), (State::Ready, last.total, 0));
    }

    #[test]
    fn maps_become_hostable_one_by_one_and_damage_is_noticed() {
        let data = std::env::temp_dir().join(format!("battlecat-maps-{}", std::process::id()));
        fs::create_dir_all(data.join("builds/season3")).unwrap();
        fs::write(data.join("builds/season3/build.json"), r#"{"appBuildId":"main_1963"}"#).unwrap();
        assert!(Store::open(&data, "s02_65").is_err());
        let (walls, walls_packed) = packed(b"walls");
        let (ground, ground_packed) = packed(b"walkable ground");
        let manifest = Manifest { build: "main_1963".into(), version: 2, files: BTreeMap::from([("collision/b.bccol".into(), walls.clone()),
            ("collision/a.bccol".into(), walls.clone()), ("navigation/a.bcnav".into(), ground.clone())]) }.check("main_1963", 2).unwrap();
        let mut store = Store::open(&data, "main_1963").unwrap();
        let names = |store: &Store| store.missing(&manifest).iter().map(|(name, _)| (*name).to_owned()).collect::<Vec<_>>();
        assert_eq!(names(&store), ["navigation/a.bcnav", "collision/a.bccol", "collision/b.bccol"]);
        assert!(store.install("collision/a.bccol", &walls, &ground_packed).is_err(), "another file");
        assert!(store.install("collision/a.bccol", &walls, &walls_packed[..4]).is_err(), "cut off");
        store.install("navigation/a.bcnav", &ground, &ground_packed).unwrap();
        store.install("collision/a.bccol", &walls, &walls_packed).unwrap();
        assert_eq!(fs::read(data.join("collision/season3/a.bccol")).unwrap(), b"walls");
        let store = Store::open(&data, "main_1963").unwrap();
        assert_eq!(names(&store), ["collision/b.bccol"], "remembered");
        let found = status(State::Downloading, &manifest, &store.missing(&manifest));
        assert_eq!((found.maps, found.total, found.megabytes_left), (1, 2, 1));
        fs::write(data.join("collision/season3/a.bccol"), b"cut").unwrap();
        assert_eq!(names(&store), ["collision/a.bccol", "collision/b.bccol"]);
        fs::remove_dir_all(&data).unwrap();
    }
}
