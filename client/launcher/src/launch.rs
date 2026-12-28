#[cfg(windows)]
mod platform {
    use std::ffi::OsStr;
    use std::os::windows::ffi::OsStrExt;
    use std::time::Duration;

    use anyhow::{Context, bail};
    use windows::Win32::Foundation::{CloseHandle, HANDLE, PAPCFUNC, STILL_ACTIVE, WAIT_OBJECT_0};
    use windows::Win32::System::Diagnostics::Debug::WriteProcessMemory;
    use windows::Win32::System::LibraryLoader::{GetModuleHandleW, GetProcAddress};
    use windows::Win32::System::Memory::{MEM_COMMIT, MEM_RELEASE, MEM_RESERVE, PAGE_READWRITE, VirtualAllocEx, VirtualFreeEx};
    use windows::Win32::System::Threading::{
        CREATE_SUSPENDED, CREATE_UNICODE_ENVIRONMENT, CreateEventW, CreateProcessW, GetExitCodeProcess, INFINITE, PROCESS_INFORMATION,
        QueueUserAPC, ResumeThread, STARTUPINFOW, TerminateProcess, WaitForMultipleObjects, WaitForSingleObject,
    };
    use windows::core::{PCWSTR, PWSTR, s, w};
    use zeroize::Zeroize;

    use crate::game::Installation;

    const READY_TIMEOUT: Duration = Duration::from_secs(120);

    pub struct Game {
        process: HANDLE,
        ready: HANDLE,
        pub id: u32,
    }

    unsafe impl Send for Game {}

    impl Drop for Game {
        fn drop(&mut self) {
            unsafe {
                let _ = CloseHandle(self.process);
                let _ = CloseHandle(self.ready);
            }
        }
    }

    pub fn start(installation: &Installation, variables: &[(String, String)]) -> anyhow::Result<Game> {
        let arguments: Vec<String> = std::env::var("BATTLECAT_DEBUG_GAME_ARGS")
            .ok().map(|text| serde_json::from_str(&text)).transpose().context("Invalid debug game arguments")?.unwrap_or_default();
        let event_name = format!("Local\\BattleCat-Ready-{}-{}", std::process::id(), unsafe {
            windows::Win32::System::SystemInformation::GetTickCount64() });
        let ready = unsafe { CreateEventW(None, true, false, PCWSTR(wide(&event_name).as_ptr())) }.context("Cannot prepare the game start.")?;
        let mut variables = variables.to_vec();
        variables.push(("BATTLECAT_ROUTING_READY".into(), event_name));
        let mut environment = environment_block(&variables);
        let mut command_line = wide(std::iter::once(installation.executable.to_string_lossy().into_owned())
            .chain(arguments).map(|arg| quote_argument(&arg)).collect::<Vec<_>>().join(" "));
        let startup = STARTUPINFOW { cb: size_of::<STARTUPINFOW>() as u32, ..Default::default() };
        let mut process = PROCESS_INFORMATION::default();
        let created = unsafe {
            CreateProcessW(PCWSTR(wide(installation.executable.as_os_str()).as_ptr()), Some(PWSTR(command_line.as_mut_ptr())), None, None,
                false, CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT, Some(environment.as_ptr().cast()),
                PCWSTR(wide(installation.directory.as_os_str()).as_ptr()), &startup, &mut process)
        };
        environment.zeroize();
        if let Err(error) = created {
            unsafe { let _ = CloseHandle(ready); }
            crate::log::write(format!("Game start failed: {error}"));
            bail!("{}", explain_start_error(&error));
        }
        let game = Game { process: process.hProcess, ready, id: process.dwProcessId };
        let queued = queue_library(process.hProcess, process.hThread, &installation.core);
        unsafe {
            if queued.is_ok() { ResumeThread(process.hThread); } else { let _ = TerminateProcess(process.hProcess, 1); }
            let _ = CloseHandle(process.hThread);
        }
        queued.map(|_| game)
    }

    impl Game {
        pub fn wait_ready(&self) -> anyhow::Result<()> {
            let handles = [self.ready, self.process];
            let result = unsafe { WaitForMultipleObjects(&handles, false, READY_TIMEOUT.as_millis() as u32) };
            if result == WAIT_OBJECT_0 {
                return Ok(());
            }
            if let Some(code) = self.exit_code() {
                crate::log::write(format!("Game exited during startup (code {code:#x})"));
                bail!("{}", explain_startup_exit(code));
            }
            unsafe { let _ = TerminateProcess(self.process, 1); }
            crate::log::write("Game did not connect within two minutes and was closed");
            bail!("The game did not connect within 2 minutes (BattleCat.dll may be blocked by antivirus). Check your antivirus exclusions and logs.");
        }

        pub fn wait_exit(&self) -> u32 {
            unsafe { WaitForSingleObject(self.process, INFINITE) };
            self.exit_code().unwrap_or_default()
        }

        fn exit_code(&self) -> Option<u32> {
            let mut code = 0u32;
            unsafe { GetExitCodeProcess(self.process, &mut code) }.ok()?;
            (code != STILL_ACTIVE.0 as u32).then_some(code)
        }
    }

    fn queue_library(process: HANDLE, thread: HANDLE, library: &std::path::Path) -> anyhow::Result<()> {
        let path = wide(library.as_os_str());
        let bytes = path.len() * size_of::<u16>();
        unsafe {
            let remote = VirtualAllocEx(process, None, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if remote.is_null() {
                let err = std::io::Error::last_os_error();
                crate::log::write(format!("VirtualAllocEx failed: {err}"));
                bail!("Cannot inject BattleCat.dll (VirtualAllocEx failed: {err}). Antivirus may be blocking the launcher.");
            }
            let load = GetProcAddress(GetModuleHandleW(w!("kernel32.dll"))?, s!("LoadLibraryW")).context("Cannot resolve LoadLibraryW.")?;
            let routine: PAPCFUNC = std::mem::transmute(load);
            if WriteProcessMemory(process, remote, path.as_ptr().cast(), bytes, None).is_err() || QueueUserAPC(routine, thread, remote as usize) == 0 {
                let err = std::io::Error::last_os_error();
                let _ = VirtualFreeEx(process, remote, 0, MEM_RELEASE);
                crate::log::write(format!("DLL injection failed: {err}"));
                bail!("Cannot inject BattleCat.dll ({err}). Antivirus may be blocking the launcher.");
            }
        }
        Ok(())
    }

    fn explain_start_error(error: &windows::core::Error) -> String {
        let raw = error.code().0 as u32 & 0xFFFF;
        match raw {
            5 => "Access denied starting XDefiant.exe (error 5). Check antivirus exclusions or run as administrator.".into(),
            225 => "Windows Defender / antivirus blocked XDefiant.exe (error 225). Add the game folder to your antivirus exclusions.".into(),
            740 => "XDefiant.exe requires administrator privileges (error 740). Disable 'Run as administrator' on XDefiant.exe or run the launcher as administrator.".into(),
            193 => "XDefiant.exe is corrupted or not a valid 64-bit executable (error 193).".into(),
            _ => format!("Could not start XDefiant.exe ({error})."),
        }
    }

    fn explain_startup_exit(code: u32) -> String {
        match code {
            0xC000_0135 => "Game closed while starting: a required DLL is missing (0xC0000135). Install the Microsoft Visual C++ 2015-2022 x64 Redistributable and check antivirus quarantine.".into(),
            0xC000_007B => "Game closed while starting: invalid/corrupted DLL architecture (0xC000007B). Reinstall Visual C++ x64 Redistributable and DirectX.".into(),
            0xC000_0142 => "Game closed while starting: DLL failed to initialize (0xC0000142). Antivirus may be blocking inject/BattleCat.dll.".into(),
            0xC000_0005 => "Game crashed while starting: access violation (0xC0000005). Check the logs folder (often corrupted/missing game files, overlays, or GPU drivers).".into(),
            0xC000_001D => "Game crashed while starting: unsupported CPU instruction (0xC000001D). Your CPU may lack required AVX2 support.".into(),
            0 => "Game exited immediately during startup (code 0x0). Make sure antivirus did not quarantine inject/BattleCat.dll or upc_r2_loader64.dll.".into(),
            _ => format!("Game closed while starting (exit code {code:#x}). Check the game logs folder or launcher.log."),
        }
    }

    pub(super) fn environment_block(variables: &[(String, String)]) -> Vec<u16> {
        let mut entries: Vec<(String, String)> = std::env::vars_os()
            .filter_map(|(key, value)| Some((key.into_string().ok()?, value.into_string().ok()?)))
            .filter(|(key, _)| {
                let key = key.to_ascii_uppercase();
                !key.starts_with("BATTLECAT_") || key.starts_with("BATTLECAT_DEBUG_")
            })
            .filter(|(key, _)| !variables.iter().any(|(name, _)| name.eq_ignore_ascii_case(key)))
            .collect();
        entries.extend(variables.iter().cloned());
        entries.sort_by_key(|(key, _)| key.to_ascii_uppercase());
        let mut block = Vec::new();
        for (key, value) in &entries {
            block.extend(OsStr::new(&format!("{key}={value}")).encode_wide());
            block.push(0);
        }
        block.push(0);
        block
    }

    pub(super) fn quote_argument(arg: &str) -> String {
        let mut result = String::from("\"");
        let mut slashes = 0;
        for ch in arg.chars() {
            if ch == '\\' { slashes += 1; continue; }
            result.extend(std::iter::repeat_n('\\', slashes * if ch == '"' { 2 } else { 1 }));
            if ch == '"' { result.push('\\'); }
            result.push(ch);
            slashes = 0;
        }
        result.extend(std::iter::repeat_n('\\', slashes * 2));
        result.push('"');
        result
    }

    fn wide(text: impl AsRef<OsStr>) -> Vec<u16> {
        text.as_ref().encode_wide().chain(Some(0)).collect()
    }
}

#[cfg(not(windows))]
mod platform {
    use std::fs;
    use std::path::{Path, PathBuf};
    use std::process::{Child, Command, Stdio};
    use std::sync::Mutex;
    use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

    use anyhow::{Context, bail, ensure};

    use crate::game::{Installation, launcher_directory};

    const READY_TIMEOUT: Duration = Duration::from_secs(120);

    pub struct Game {
        child: Mutex<Child>,
        ready_file: PathBuf,
        pub id: u32,
    }

    impl Drop for Game {
        fn drop(&mut self) {
            let _ = fs::remove_file(&self.ready_file);
        }
    }

    pub fn start(installation: &Installation, variables: &[(String, String)]) -> anyhow::Result<Game> {
        let arguments: Vec<String> = std::env::var("BATTLECAT_DEBUG_GAME_ARGS")
            .ok()
            .map(|text| serde_json::from_str(&text))
            .transpose()
            .context("Invalid debug game arguments")?
            .unwrap_or_default();

        let helper_dir = find_helpers_dir(installation)?;
        let injector = helper_dir.join("battlecat-inject.exe");
        ensure!(
            injector.is_file(),
            "Missing battlecat-inject.exe in {}. Run linux/build.sh first.",
            helper_dir.display()
        );

        let prefix = proton_prefix();
        let proton = find_proton();
        prepare_prefix(&prefix, proton.as_deref(), &helper_dir)?;

        let stamp = SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_nanos();
        let ready_file = std::env::temp_dir().join(format!("battlecat-ready-{}-{stamp}", std::process::id()));
        let _ = fs::remove_file(&ready_file);
        let wine_ready_file = format!("Z:{}", ready_file.to_string_lossy().replace('/', "\\"));

        let mut command = Command::new("umu-run");
        command
            .arg(&injector)
            .args(&arguments)
            .current_dir(&installation.directory)
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::inherit());

        for (key, _) in std::env::vars() {
            let upper = key.to_ascii_uppercase();
            if upper.starts_with("BATTLECAT_") && !upper.starts_with("BATTLECAT_DEBUG_") {
                command.env_remove(&key);
            }
        }
        for (key, value) in variables {
            command.env(key, value);
        }
        command.env("BATTLECAT_READY_FILE", &wine_ready_file);
        command.env("GAMEID", std::env::var("GAMEID").unwrap_or_else(|_| "umu-battlecat".into()));
        command.env("WINEPREFIX", &prefix);
        if let Some(proton) = &proton {
            command.env("PROTONPATH", proton);
        }

        let child = command
            .spawn()
            .context("Could not start umu-run. Install umu-launcher and ensure it is in PATH.")?;
        let id = child.id();
        Ok(Game { child: Mutex::new(child), ready_file, id })
    }

    impl Game {
        pub fn wait_ready(&self) -> anyhow::Result<()> {
            let deadline = Instant::now() + READY_TIMEOUT;
            loop {
                if self.ready_file.is_file() {
                    let _ = fs::remove_file(&self.ready_file);
                    return Ok(());
                }
                if let Some(status) = self.child.lock().unwrap().try_wait().ok().flatten() {
                    let code = status.code().unwrap_or(1);
                    crate::log::write(format!("Game did not become ready under Proton (exit {code})"));
                    bail!("The game closed while starting.");
                }
                if Instant::now() >= deadline {
                    let _ = self.child.lock().unwrap().kill();
                    crate::log::write("Game did not connect within two minutes and was closed");
                    bail!("The game did not connect in time. Please try again.");
                }
                std::thread::sleep(Duration::from_millis(100));
            }
        }

        pub fn wait_exit(&self) -> u32 {
            self.child
                .lock()
                .unwrap()
                .wait()
                .ok()
                .and_then(|status| status.code())
                .map(|code| code as u32)
                .unwrap_or_default()
        }
    }

    fn find_helpers_dir(installation: &Installation) -> anyhow::Result<PathBuf> {
        let mut candidates = Vec::new();
        if let Some(dir) = std::env::var_os("BATTLECAT_LINUX_HELPERS").filter(|v| !v.is_empty()) {
            candidates.push(PathBuf::from(dir));
        }
        candidates.push(installation.directory.join("inject"));
        let launcher_dir = launcher_directory();
        candidates.push(launcher_dir.clone());
        if let Some(parent) = launcher_dir.parent() {
            candidates.push(parent.join("linux"));
            if let Some(grand) = parent.parent() {
                candidates.push(grand.join("linux"));
            }
        }
        candidates.push(Path::new(env!("CARGO_MANIFEST_DIR")).join("../../build/linux"));

        for dir in candidates {
            if dir.join("battlecat-inject.exe").is_file() {
                return Ok(dir);
            }
        }
        bail!("Linux Proton helpers (battlecat-inject.exe) were not found. Run linux/build.sh or set BATTLECAT_LINUX_HELPERS.")
    }

    fn proton_prefix() -> PathBuf {
        if let Some(prefix) = std::env::var_os("BATTLECAT_PREFIX").filter(|v| !v.is_empty()) {
            return PathBuf::from(prefix);
        }
        let data_home = std::env::var_os("XDG_DATA_HOME")
            .filter(|v| !v.is_empty())
            .map(PathBuf::from)
            .unwrap_or_else(|| PathBuf::from(std::env::var_os("HOME").expect("Unix sets HOME")).join(".local/share"));
        data_home.join("umu").join("battlecat")
    }

    fn find_proton() -> Option<String> {
        if let Some(proton) = std::env::var("PROTONPATH").ok().filter(|v| !v.is_empty()) {
            return Some(proton);
        }
        let home = PathBuf::from(std::env::var_os("HOME")?);
        let compat = home.join(".local/share/Steam/compatibilitytools.d");
        let mut found: Vec<String> = fs::read_dir(compat)
            .ok()?
            .filter_map(|entry| entry.ok())
            .filter(|entry| entry.path().join("proton").is_file())
            .filter_map(|entry| entry.file_name().into_string().ok())
            .filter(|name| name.starts_with("GE-Proton"))
            .collect();
        found.sort();
        found.pop()
    }

    fn prepare_prefix(prefix: &Path, proton: Option<&str>, helper_dir: &Path) -> anyhow::Result<()> {
        let run_umu = |args: &[&str]| {
            let mut cmd = Command::new("umu-run");
            cmd.args(args)
                .env("GAMEID", std::env::var("GAMEID").unwrap_or_else(|_| "umu-battlecat".into()))
                .env("WINEPREFIX", prefix)
                .stdin(Stdio::null())
                .stdout(Stdio::null())
                .stderr(Stdio::null());
            if let Some(proton) = proton {
                cmd.env("PROTONPATH", proton);
            }
            let _ = cmd.status();
        };

        let system_reg = prefix.join("system.reg");
        if !system_reg.is_file() {
            crate::log::write(format!("Creating Proton prefix at {}", prefix.display()));
            run_umu(&[""]);
        }
        let system32 = prefix.join("drive_c/windows/system32");
        fs::create_dir_all(&system32).context("Cannot prepare the Proton prefix.")?;

        let mut changed = false;
        for name in ["curl.exe", "battlecat-json.dll"] {
            let src = helper_dir.join(name);
            if !src.is_file() {
                continue;
            }
            let dst = system32.join(name);
            let same = fs::read(&src).ok().zip(fs::read(&dst).ok()).is_some_and(|(a, b)| a == b);
            if !same {
                fs::copy(&src, &dst).with_context(|| format!("Cannot copy {name} into the Proton prefix."))?;
                changed = true;
            }
        }
        let reg_text = fs::read_to_string(&system_reg).unwrap_or_default();
        let reg_ok = ["JsonObject", "JsonValue", "JsonArray"].iter().all(|cls| {
            let header = format!("[Software\\\\Microsoft\\\\WindowsRuntime\\\\ActivatableClassId\\\\Windows.Data.Json.{cls}]");
            reg_text
                .split(&header)
                .nth(1)
                .and_then(|section| section.split("\n[").next())
                .is_some_and(|section| section.contains("battlecat-json.dll"))
        });
        if changed || !reg_ok {
            for cls in ["JsonObject", "JsonValue", "JsonArray"] {
                let key = format!("HKLM\\Software\\Microsoft\\WindowsRuntime\\ActivatableClassId\\Windows.Data.Json.{cls}");
                run_umu(&["reg.exe", "add", &key, "/v", "DllPath", "/t", "REG_SZ", "/d", r"C:\windows\system32\battlecat-json.dll", "/f"]);
            }
        }
        Ok(())
    }
}

pub use platform::{Game, start};

#[cfg(all(test, windows))]
mod tests {
    use super::platform::*;

    #[test]
    fn game_arguments_keep_spaces_quotes_and_trailing_backslashes() {
        assert_eq!(quote_argument("-nointro"), "\"-nointro\"");
        assert_eq!(quote_argument("a b"), "\"a b\"");
        assert_eq!(quote_argument("say \"hi\""), "\"say \\\"hi\\\"\"");
        assert_eq!(quote_argument("C:\\game folder\\"), "\"C:\\game folder\\\\\"");
    }

    #[test]
    fn the_environment_replaces_battlecat_values_and_ends_with_two_zeros() {
        let block = environment_block(&[("BATTLECAT_MODE".into(), "open".into())]);
        assert_eq!(&block[block.len() - 2..], &[0, 0]);
        let text = String::from_utf16_lossy(&block);
        assert_eq!(text.matches("BATTLECAT_MODE=open").count(), 1);
    }
}
