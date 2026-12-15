use std::collections::BTreeMap;
use std::fs;

use anyhow::Context;
use zeroize::Zeroize;

use crate::backend::Mode;

/// Session tokens by server and profile, protected per OS user.
pub fn key(address: &str, server_id: &str, mode: Mode, player: &str) -> String {
    match mode {
        Mode::Open => format!("{address}|{server_id}|open|{player}"),
        Mode::Accounts => format!("{address}|{server_id}|accounts"),
        Mode::Discord => format!("{address}|{server_id}|discord"),
    }
}

pub fn load(key: &str) -> Option<String> {
    read().remove(key)
}

pub fn save(key: &str, token: &str) -> anyhow::Result<()> {
    let mut tokens = read();
    tokens.insert(key.to_owned(), token.to_owned());
    write(&tokens)
}

pub fn remove(key: &str) {
    let mut tokens = read();
    if tokens.remove(key).is_some() {
        let _ = write(&tokens);
    }
}

#[cfg(windows)]
mod platform {
    use super::*;
    use windows::Win32::Foundation::{HLOCAL, LocalFree};
    use windows::Win32::Security::Cryptography::{
        CRYPT_INTEGER_BLOB, CRYPTPROTECT_UI_FORBIDDEN, CryptProtectData, CryptUnprotectData,
    };
    use windows::core::w;

    fn path() -> std::path::PathBuf {
        crate::settings::directory().join("sessions.bin")
    }

    pub fn read() -> BTreeMap<String, String> {
        let Ok(protected) = fs::read(path()) else { return BTreeMap::new() };
        let Some(mut plain) = unprotect(&protected) else { return BTreeMap::new() };
        let tokens = serde_json::from_slice(&plain).unwrap_or_default();
        plain.zeroize();
        tokens
    }

    pub fn write(tokens: &BTreeMap<String, String>) -> anyhow::Result<()> {
        let mut plain = serde_json::to_vec(tokens)?;
        let protected = protect(&plain);
        plain.zeroize();
        let protected = protected.context("Cannot protect the session on this PC.")?;
        fs::create_dir_all(crate::settings::directory())?;
        let temporary = path().with_extension("bin.tmp");
        fs::write(&temporary, protected)?;
        fs::rename(&temporary, path())?;
        Ok(())
    }

    pub(super) fn protect(plain: &[u8]) -> Option<Vec<u8>> {
        let input = CRYPT_INTEGER_BLOB { cbData: plain.len() as u32, pbData: plain.as_ptr().cast_mut() };
        let mut output = CRYPT_INTEGER_BLOB::default();
        unsafe { CryptProtectData(&input, w!("BattleCat session"), None, None, None, CRYPTPROTECT_UI_FORBIDDEN, &mut output) }.ok()?;
        Some(take(output))
    }

    pub(super) fn unprotect(protected: &[u8]) -> Option<Vec<u8>> {
        let input = CRYPT_INTEGER_BLOB { cbData: protected.len() as u32, pbData: protected.as_ptr().cast_mut() };
        let mut output = CRYPT_INTEGER_BLOB::default();
        unsafe { CryptUnprotectData(&input, None, None, None, None, CRYPTPROTECT_UI_FORBIDDEN, &mut output) }.ok()?;
        Some(take(output))
    }

    fn take(blob: CRYPT_INTEGER_BLOB) -> Vec<u8> {
        let data = unsafe { std::slice::from_raw_parts_mut(blob.pbData, blob.cbData as usize) };
        let bytes = data.to_vec();
        data.zeroize();
        unsafe { LocalFree(Some(HLOCAL(blob.pbData.cast()))) };
        bytes
    }
}

#[cfg(not(windows))]
mod platform {
    use super::*;
    use std::io::Write;
    use std::os::unix::fs::{DirBuilderExt, OpenOptionsExt};

    fn path() -> std::path::PathBuf {
        crate::settings::directory().join("sessions.json")
    }

    pub fn read() -> BTreeMap<String, String> {
        let Ok(mut plain) = fs::read(path()) else { return BTreeMap::new() };
        let tokens = serde_json::from_slice(&plain).unwrap_or_default();
        plain.zeroize();
        tokens
    }

    pub fn write(tokens: &BTreeMap<String, String>) -> anyhow::Result<()> {
        let mut plain = serde_json::to_vec(tokens)?;
        let dir = crate::settings::directory();
        fs::DirBuilder::new().recursive(true).mode(0o700).create(&dir)?;
        let temporary = path().with_extension("json.tmp");
        let write_result = (|| -> std::io::Result<()> {
            let mut file = fs::OpenOptions::new().write(true).create(true).truncate(true).mode(0o600).open(&temporary)?;
            file.write_all(&plain)?;
            file.sync_all()?;
            fs::rename(&temporary, path())
        })();
        plain.zeroize();
        write_result.context("Cannot save the session on this PC.")?;
        Ok(())
    }
}

use platform::{read, write};

#[cfg(test)]
mod tests {
    use super::*;

    #[cfg(windows)]
    #[test]
    fn protected_data_round_trips_for_this_user() {
        let protected = platform::protect(b"token").unwrap();
        assert_ne!(protected, b"token");
        assert_eq!(platform::unprotect(&protected).unwrap(), b"token");
        assert!(platform::unprotect(b"not protected").is_none());
    }

    #[test]
    fn free_profiles_keep_one_session_per_name() {
        assert_ne!(key("https://a", "s", Mode::Open, "One"), key("https://a", "s", Mode::Open, "Two"));
        assert_eq!(key("https://a", "s", Mode::Accounts, "One"), key("https://a", "s", Mode::Accounts, "Two"));
        assert_eq!(key("https://a", "s", Mode::Discord, "One"), key("https://a", "s", Mode::Discord, "Two"));
        assert_ne!(key("https://a", "s", Mode::Accounts, "One"), key("https://a", "s", Mode::Discord, "One"));
    }
}
