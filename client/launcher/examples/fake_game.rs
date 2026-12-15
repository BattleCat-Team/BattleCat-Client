#![windows_subsystem = "windows"]
//! Stands in for XDefiant.exe in the launcher tests: records the environment the launcher passes
//! and exits with code 37.

fn main() {
    let directory = std::env::current_exe().expect("own path").parent().expect("own folder").to_path_buf();
    let lines: String = std::env::vars()
        .filter(|(key, _)| key.starts_with("BATTLECAT_") || key.starts_with("SSL_CERT_"))
        .map(|(key, value)| format!("{key}={value}\n"))
        .collect();
    std::fs::write(directory.join("child-session.txt"), lines).expect("session file");
    std::process::exit(37);
}
