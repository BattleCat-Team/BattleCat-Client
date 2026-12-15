//! The in-game overlay uses the game's own menu fonts, read once from the player's game packages
//! (Season 3 SDF, version 38) into the launcher's cache. BattleCat ships no font files.
use std::{
    collections::HashMap,
    fs,
    io::{Read, Seek, SeekFrom},
    path::{Path, PathBuf},
};

use aes::cipher::{BlockEncrypt, KeyInit};
use anyhow::{bail, ensure, Context};

/// Asset paths of the overlay's fonts; each is cached under its file name.
const FONTS: [&str; 3] = [
    "battlecat/baked/fonts/ccelephantmen-italic.otf",
    "battlecat/baked/fonts/universltpro-regular.otf",
    "battlecat/baked/fonts/universltpro-bold.otf",
];
const VERSION: u32 = 38;
const PAGE: usize = 65536;
const MAX_FONT: usize = 1 << 20;
const MAX_TREE: usize = 256 << 20;
const KEY: [u8; 24] = *b"BTCa31qWpMIL+v/V1exHTTh5";
const IV: [u8; 16] = *b"+1Icj09/dt+bTca4";

/// The cache folder holding every overlay font, filled from the game's packages when needed.
pub fn prepare(game: &Path, cache: &Path) -> anyhow::Result<PathBuf> {
    let missing: Vec<&str> = FONTS.into_iter().filter(|path| !cache.join(file_name(path)).is_file()).collect();
    if missing.is_empty() {
        return Ok(cache.to_path_buf());
    }
    let archive = Archive::open(&game.join("hunter/sdf/pc/data/sdf.sdftoc"))?;
    let chunks = archive.find(&missing)?;
    fs::create_dir_all(cache)?;
    for path in missing {
        let bytes = archive.read(&chunks[path])?;
        let target = cache.join(file_name(path));
        let partial = target.with_extension("part");
        fs::write(&partial, bytes)?;
        fs::rename(&partial, &target)?;
    }
    Ok(cache.to_path_buf())
}

fn file_name(path: &str) -> &str {
    path.rsplit('/').next().unwrap_or(path)
}

struct Chunk {
    flags: u8,
    size: usize,
    stored: usize,
    offset: u64,
    package: u16,
    pages: Vec<usize>,
}

struct Archive {
    directory: PathBuf,
    name: String,
    tree: Vec<u8>,
    slots: usize,
}

/// The SDF prefix transform: AES-192 in output-feedback mode over the first 256 bytes.
fn transform(data: &mut [u8]) {
    let cipher = aes::Aes192::new(&KEY.into());
    let mut state = aes::Block::from(IV);
    let count = data.len().min(256);
    for block in data[..count].chunks_mut(16) {
        cipher.encrypt_block(&mut state);
        block.iter_mut().zip(state.iter()).for_each(|(byte, key)| *byte ^= key);
    }
}

fn inflate(data: &[u8], length: usize) -> anyhow::Result<Vec<u8>> {
    let mut output = Vec::with_capacity(length);
    flate2::read::ZlibDecoder::new(data).take(length as u64 + 1).read_to_end(&mut output)?;
    ensure!(output.len() == length, "a compressed SDF block has the wrong size");
    Ok(output)
}

fn u32_at(bytes: &[u8], offset: usize) -> anyhow::Result<usize> {
    let value = bytes.get(offset..offset + 4).context("truncated SDF table of contents")?;
    Ok(u32::from_le_bytes(value.try_into()?) as usize)
}

impl Archive {
    fn open(toc_path: &Path) -> anyhow::Result<Self> {
        let toc = fs::read(toc_path).with_context(|| format!("cannot read {}", toc_path.display()))?;
        ensure!(toc.starts_with(b"WEST") && u32_at(&toc, 4)? as u32 == VERSION, "the game packages are not a supported SDF version");
        let (tree_length, compressed_length) = (u32_at(&toc, 8)?, u32_at(&toc, 12)?);
        let (slots, prefixes, auxiliary) = (u32_at(&toc, 20)?, u32_at(&toc, 24)?, u32_at(&toc, 28)?);
        ensure!(tree_length <= MAX_TREE && slots > 0 && slots <= 26000 && prefixes <= 100_000 && auxiliary <= 1_000_000,
            "the SDF table of contents has invalid counts");
        let tree_offset = 98 + if toc[96] != 0 { 320 } else { 0 } + auxiliary * 8 + 60 + slots * 60 + prefixes * 152;
        ensure!(tree_offset + compressed_length + 48 == toc.len(), "the SDF table of contents has invalid section sizes");
        let mut compressed = toc[tree_offset..tree_offset + compressed_length].to_vec();
        if toc[97] != 0 {
            transform(&mut compressed);
        }
        let directory = toc_path.parent().context("the SDF table of contents has no folder")?.to_path_buf();
        let name = toc_path.file_stem().and_then(|stem| stem.to_str()).context("invalid SDF file name")?.to_owned();
        Ok(Self { directory, name, tree: inflate(&compressed, tree_length)?, slots })
    }

    /// Walks the name tree once and returns the chunks of each wanted asset.
    fn find(&self, wanted: &[&str]) -> anyhow::Result<HashMap<String, Vec<Chunk>>> {
        let tree = &self.tree;
        let number = |position: &mut usize, width: usize| -> anyhow::Result<u64> {
            let bytes = tree.get(*position..*position + width).context("truncated SDF name tree")?;
            *position += width;
            Ok(bytes.iter().rev().fold(0, |value, byte| value << 8 | u64::from(*byte)))
        };
        let mut found = HashMap::new();
        let mut stack = vec![(0usize, String::new())];
        let mut steps = 0usize;
        while let Some((mut position, mut path)) = stack.pop() {
            loop {
                steps += 1;
                ensure!(steps <= tree.len(), "the SDF name tree loops");
                let token = *tree.get(position).context("truncated SDF name tree")?;
                position += 1;
                match token {
                    1..=31 => {
                        let text = tree.get(position..position + token as usize).context("truncated SDF name tree")?;
                        path.extend(text.iter().map(|&byte| byte as char));
                        position += token as usize;
                        ensure!(path.len() <= 4096, "an SDF asset path is too long");
                    }
                    65..=90 => {
                        let count = (token - 65) & 7;
                        if count != 0 {
                            number(&mut position, 4)?;
                            let header = number(&mut position, 1)? as usize;
                            if header & 3 != 0 {
                                number(&mut position, header & 3)?;
                            }
                        }
                        let mut chunks = Vec::new();
                        for _ in 0..count {
                            let flags = number(&mut position, 1)? as u8;
                            let width = usize::from(flags & 3) + 1;
                            let size = number(&mut position, width)? as usize;
                            let compressed = flags & 32 != 0;
                            let stored = if compressed { number(&mut position, width)? as usize } else { size };
                            let offset_width = usize::from((flags >> 2) & 7);
                            let offset = if offset_width == 0 { 8 } else { number(&mut position, offset_width)? };
                            let package = if self.slots >= 2 { number(&mut position, 2)? as u16 } else { 0 };
                            let pages = if compressed && size > PAGE {
                                (0..size.div_ceil(PAGE)).map(|_| number(&mut position, 2).map(|page| page as usize)).collect::<anyhow::Result<_>>()?
                            } else {
                                Vec::new()
                            };
                            number(&mut position, 4)?;
                            chunks.push(Chunk { flags, size, stored, offset, package, pages });
                        }
                        if wanted.contains(&path.as_str()) {
                            found.insert(path, chunks);
                            if found.len() == wanted.len() {
                                return Ok(found);
                            }
                        }
                        break;
                    }
                    0 => bail!("unexpected zero in the SDF name tree"),
                    _ => {
                        let next = number(&mut position, 4)? as usize;
                        ensure!(next > position && next < tree.len(), "invalid SDF branch");
                        stack.push((next, path.clone()));
                    }
                }
            }
        }
        let absent: Vec<_> = wanted.iter().filter(|path| !found.contains_key(**path)).collect();
        bail!("the game packages lack {absent:?}")
    }

    fn package(&self, id: u16) -> anyhow::Result<PathBuf> {
        let prefix = format!("{}-{}-{id:04}", self.name, char::from(b'A' + (id / 1000) as u8));
        for entry in fs::read_dir(&self.directory)? {
            let file = entry?.file_name();
            let Some(file) = file.to_str() else { continue };
            if let Some(rest) = file.strip_prefix(&prefix).and_then(|rest| rest.strip_suffix(".sdfdata")) {
                if rest.is_empty() || rest.starts_with('-') {
                    return Ok(self.directory.join(file));
                }
            }
        }
        bail!("game package {prefix} is missing")
    }

    fn read(&self, chunks: &[Chunk]) -> anyhow::Result<Vec<u8>> {
        let mut output = Vec::new();
        for chunk in chunks {
            ensure!(output.len() + chunk.size <= MAX_FONT, "a font in the game packages is too large");
            let mut file = fs::File::open(self.package(chunk.package)?)?;
            let mut header = [0u8; 8];
            file.read_exact(&mut header)?;
            ensure!(&header[..4] == b"BERG" && u32::from_le_bytes(header[4..].try_into()?) == VERSION, "invalid game package header");
            file.seek(SeekFrom::Start(chunk.offset))?;
            if chunk.flags & 32 == 0 {
                let start = output.len();
                output.resize(start + chunk.size, 0);
                file.read_exact(&mut output[start..])?;
                continue;
            }
            let mut remaining = chunk.size;
            for page in 0..chunk.pages.len().max(1) {
                let raw = remaining.min(PAGE);
                let stored = match chunk.pages.get(page) { Some(0) => raw, Some(&size) => size, None => chunk.stored };
                ensure!(stored <= MAX_FONT, "invalid compressed font page");
                let mut data = vec![0u8; stored];
                file.read_exact(&mut data)?;
                if stored == raw {
                    output.extend_from_slice(&data);
                } else {
                    if chunk.flags & 64 != 0 {
                        transform(&mut data);
                    }
                    if chunk.flags & 128 == 0 {
                        output.extend(inflate(&data, raw)?);
                    } else {
                        let start = output.len();
                        output.resize(start + raw, 0);
                        let decoded = oozextract::Extractor::new().read_from_slice(&data, &mut output[start..])
                            .map_err(|_| anyhow::anyhow!("invalid Oodle page in the game packages"))?;
                        ensure!(decoded == raw, "an Oodle page has the wrong size");
                    }
                }
                remaining -= raw;
            }
        }
        Ok(output)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_prefix_transform_is_its_own_inverse() {
        let original: Vec<u8> = (0..300u32).map(|value| value as u8).collect();
        let mut data = original.clone();
        transform(&mut data);
        assert_ne!(data[..256], original[..256]);
        assert_eq!(data[256..], original[256..]);
        transform(&mut data);
        assert_eq!(data, original);
    }

    #[test]
    fn cached_fonts_need_no_game_packages() {
        let cache = std::env::temp_dir().join(format!("battlecat-fonts-{}", std::process::id()));
        fs::create_dir_all(&cache).unwrap();
        for path in FONTS {
            fs::write(cache.join(file_name(path)), b"font").unwrap();
        }
        assert_eq!(prepare(Path::new("Z:/missing-game"), &cache).unwrap(), cache);
        fs::remove_dir_all(&cache).unwrap();
    }
}
