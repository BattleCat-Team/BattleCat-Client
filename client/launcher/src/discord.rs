use std::io::{Read, Write};
use std::net::{SocketAddr, TcpListener};
use std::time::{Duration, Instant};

use anyhow::{Context, anyhow, bail, ensure};
use url::Url;

use crate::backend::DiscordStart;

const CALLBACK_TIMEOUT: Duration = Duration::from_secs(300);
const MAX_REQUEST_BYTES: usize = 8192;

const SUCCESS_HTML: &str = concat!(
    "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\"><title>BattleCat</title></head>",
    "<body style=\"font-family:system-ui,sans-serif;background:#111214;color:#ececee;display:grid;place-items:center;height:100vh;margin:0\">",
    "<div style=\"text-align:center\"><h2>Signed in to BattleCat</h2>",
    "<p style=\"color:#8b8e95\">You can close this tab and return to the launcher.</p></div></body></html>"
);

const ERROR_HTML: &str = concat!(
    "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\"><title>BattleCat</title></head>",
    "<body style=\"font-family:system-ui,sans-serif;background:#111214;color:#ececee;display:grid;place-items:center;height:100vh;margin:0\">",
    "<div style=\"text-align:center\"><h2>Discord sign-in cancelled</h2>",
    "<p style=\"color:#8b8e95\">You can close this tab and try again in the launcher.</p></div></body></html>"
);

/// Validates the server's Discord OAuth start payload and returns the loopback bind address and path.
fn validate_start(start: &DiscordStart) -> anyhow::Result<(SocketAddr, String)> {
    ensure!(!start.state.is_empty() && start.state.len() <= 256, "The server sent an invalid Discord sign-in state.");
    ensure!(start.authorize_url.len() <= 2048, "The server sent an invalid Discord sign-in link.");
    let authorize = Url::parse(&start.authorize_url).context("The server sent an invalid Discord sign-in link.")?;
    ensure!(
        authorize.scheme() == "https"
            && matches!(authorize.host_str(), Some("discord.com" | "ptb.discord.com" | "canary.discord.com"))
            && authorize.username().is_empty()
            && authorize.password().is_none(),
        "The server sent an untrusted Discord sign-in link."
    );
    let redirect = Url::parse(&start.redirect_uri).context("The server sent an invalid Discord redirect address.")?;
    ensure!(
        redirect.scheme() == "http" && redirect.host_str() == Some("127.0.0.1"),
        "This server uses a Discord redirect address that the launcher does not support."
    );
    let port = redirect.port().filter(|&port| port != 0).context("The server sent an invalid Discord redirect port.")?;
    let path = if redirect.path().is_empty() { "/".to_owned() } else { redirect.path().to_owned() };
    Ok((SocketAddr::from(([127, 0, 0, 1], port)), path))
}

/// Runs the Discord OAuth loopback flow: binds the local callback port, opens the browser, and
/// waits for Discord to redirect back with `(code, state)`.
pub fn authorize(start: &DiscordStart) -> anyhow::Result<(String, String)> {
    let (bind_addr, expected_path) = validate_start(start)?;
    let listener = TcpListener::bind(bind_addr)
        .with_context(|| format!("Could not listen on {bind_addr} for the Discord sign-in callback."))?;
    listener.set_nonblocking(true).context("Could not prepare the Discord sign-in listener.")?;
    open_browser(&start.authorize_url)?;

    let deadline = Instant::now() + CALLBACK_TIMEOUT;
    loop {
        match listener.accept() {
            Ok((mut stream, _)) => {
                let _ = stream.set_nonblocking(false);
                let _ = stream.set_read_timeout(Some(Duration::from_secs(5)));
                let _ = stream.set_write_timeout(Some(Duration::from_secs(5)));
                let mut buffer = [0u8; MAX_REQUEST_BYTES];
                let read = match stream.read(&mut buffer) {
                    Ok(n) if n > 0 => n,
                    _ => continue,
                };
                match parse_callback_request(&buffer[..read], &expected_path, &start.state) {
                    CallbackOutcome::Ignore => {
                        write_http(&mut stream, "404 Not Found", "Not found");
                    }
                    CallbackOutcome::Success { code, state } => {
                        write_http(&mut stream, "200 OK", SUCCESS_HTML);
                        return Ok((code, state));
                    }
                    CallbackOutcome::Error(message) => {
                        write_http(&mut stream, "400 Bad Request", ERROR_HTML);
                        return Err(anyhow!(message));
                    }
                }
            }
            Err(error) if error.kind() == std::io::ErrorKind::WouldBlock => {
                if Instant::now() >= deadline {
                    bail!("Discord sign-in timed out. Please try again.");
                }
                std::thread::sleep(Duration::from_millis(50));
            }
            Err(error) => return Err(error).context("The Discord sign-in listener failed."),
        }
    }
}

enum CallbackOutcome {
    Ignore,
    Success { code: String, state: String },
    Error(String),
}

fn parse_callback_request(request: &[u8], expected_path: &str, expected_state: &str) -> CallbackOutcome {
    let Ok(text) = std::str::from_utf8(request) else { return CallbackOutcome::Ignore };
    let Some(first_line) = text.lines().next() else { return CallbackOutcome::Ignore };
    let mut parts = first_line.split_whitespace();
    let (Some(method), Some(target)) = (parts.next(), parts.next()) else { return CallbackOutcome::Ignore };
    if method != "GET" || !target.starts_with('/') {
        return CallbackOutcome::Ignore;
    }
    let Ok(url) = Url::parse(&format!("http://127.0.0.1{target}")) else { return CallbackOutcome::Ignore };
    if url.path() != expected_path {
        return CallbackOutcome::Ignore;
    }
    let mut code = None;
    let mut state = None;
    let mut error = None;
    for (key, value) in url.query_pairs() {
        match key.as_ref() {
            "code" => code = Some(value.into_owned()),
            "state" => state = Some(value.into_owned()),
            "error" => error = Some(value.into_owned()),
            _ => {}
        }
    }
    if let Some(error) = error {
        let message = if error == "access_denied" {
            "Discord sign-in was cancelled."
        } else {
            "Discord refused the sign-in request."
        };
        return CallbackOutcome::Error(message.to_owned());
    }
    match (code, state) {
        (Some(code), Some(state)) if !code.is_empty() && state == expected_state => {
            CallbackOutcome::Success { code, state }
        }
        _ => CallbackOutcome::Error("Discord returned an invalid sign-in response. Please try again.".to_owned()),
    }
}

fn write_http(stream: &mut impl Write, status: &str, body: &str) {
    let response = format!(
        "HTTP/1.1 {status}\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: {}\r\nConnection: close\r\nCache-Control: no-store\r\n\r\n{body}",
        body.len()
    );
    let _ = stream.write_all(response.as_bytes());
    let _ = stream.flush();
}

#[cfg(windows)]
fn open_browser(url: &str) -> anyhow::Result<()> {
    use std::ffi::OsStr;
    use std::os::windows::ffi::OsStrExt;
    use windows::Win32::UI::Shell::ShellExecuteW;
    use windows::Win32::UI::WindowsAndMessaging::SW_SHOWNORMAL;
    use windows::core::{PCWSTR, w};

    let wide: Vec<u16> = OsStr::new(url).encode_wide().chain(Some(0)).collect();
    let result = unsafe { ShellExecuteW(None, w!("open"), PCWSTR(wide.as_ptr()), None, None, SW_SHOWNORMAL) };
    ensure!((result.0 as isize) > 32, "Could not open your web browser for Discord sign-in.");
    Ok(())
}

#[cfg(not(windows))]
fn open_browser(url: &str) -> anyhow::Result<()> {
    std::process::Command::new("xdg-open")
        .arg(url)
        .stdin(std::process::Stdio::null())
        .stdout(std::process::Stdio::null())
        .stderr(std::process::Stdio::null())
        .spawn()
        .context("Could not open your web browser for Discord sign-in (xdg-open failed).")?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn validates_discord_start_urls() {
        let valid = DiscordStart {
            authorize_url: "https://discord.com/oauth2/authorize?client_id=123&state=abc".into(),
            state: "abc".into(),
            redirect_uri: "http://127.0.0.1:48291/callback".into(),
        };
        let (addr, path) = validate_start(&valid).unwrap();
        assert_eq!(addr, SocketAddr::from(([127, 0, 0, 1], 48291)));
        assert_eq!(path, "/callback");

        let bad_host = DiscordStart { authorize_url: "https://evil.example/oauth2".into(), ..valid.clone() };
        assert!(validate_start(&bad_host).is_err());

        let bad_redirect = DiscordStart { redirect_uri: "http://example.com:48291/callback".into(), ..valid };
        assert!(validate_start(&bad_redirect).is_err());
    }

    #[test]
    fn parses_callback_requests_and_rejects_mismatched_state() {
        let ok = parse_callback_request(
            b"GET /callback?code=xyz123&state=good HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n",
            "/callback",
            "good",
        );
        assert!(matches!(ok, CallbackOutcome::Success { code, state } if code == "xyz123" && state == "good"));

        let favicon = parse_callback_request(b"GET /favicon.ico HTTP/1.1\r\n\r\n", "/callback", "good");
        assert!(matches!(favicon, CallbackOutcome::Ignore));

        let denied = parse_callback_request(
            b"GET /callback?error=access_denied&state=good HTTP/1.1\r\n\r\n",
            "/callback",
            "good",
        );
        assert!(matches!(denied, CallbackOutcome::Error(_)));

        let bad_state = parse_callback_request(
            b"GET /callback?code=xyz&state=wrong HTTP/1.1\r\n\r\n",
            "/callback",
            "good",
        );
        assert!(matches!(bad_state, CallbackOutcome::Error(_)));
    }
}
