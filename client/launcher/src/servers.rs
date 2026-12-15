use std::sync::{Arc, Mutex};
use std::time::Duration;

use anyhow::{Context, bail, ensure};
use serde::{Deserialize, Serialize};
use url::{Host, Url};

use crate::trust::{self, Identity, Observed};

/// The native proxy-list destination advertised by the server.
#[derive(Debug, Clone, Deserialize)]
#[serde(try_from = "String")]
pub struct ProxyEndpoint {
    pub host: String,
    pub port: u16,
}

impl TryFrom<String> for ProxyEndpoint {
    type Error = anyhow::Error;

    fn try_from(value: String) -> anyhow::Result<Self> {
        let (host, port) = value.rsplit_once(':').context("The server sent an invalid proxy-list address.")?;
        ensure!(!host.is_empty() && host.len() <= 253 && host.as_bytes()[0].is_ascii_alphanumeric()
            && host.bytes().all(|c| c.is_ascii_alphanumeric() || matches!(c, b'.' | b'-')),
            "The server sent an invalid proxy-list hostname.");
        ensure!(!port.is_empty() && port.bytes().all(|c| c.is_ascii_digit()), "The server sent an invalid proxy-list port.");
        let port: u16 = port.parse().context("The server sent an invalid proxy-list port.")?;
        ensure!(port != 0, "The server sent an invalid proxy-list port.");
        Ok(Self { host: host.to_owned(), port })
    }
}

/// A backend the player can connect to.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Server {
    pub name: String,
    /// `https://host[:port]`; it also identifies the server in the list.
    pub address: String,
    /// How the server proved itself on first contact; later connections require the same.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub identity: Option<Identity>,
}

impl Server {
    pub fn local() -> Self {
        Self { name: "Local server".into(), address: "https://127.0.0.1".into(), identity: None }
    }

    pub fn new(name: &str, address: &str) -> anyhow::Result<Self> {
        let name = name.trim();
        ensure!(!name.is_empty() && name.chars().count() <= 40 && !name.chars().any(char::is_control), "Enter a server name of up to 40 characters.");
        Ok(Self { name: name.into(), address: origin(address)?, identity: None })
    }

    pub fn endpoint(&self) -> (String, u16) {
        let url = Url::parse(&self.address).expect("validated address");
        (url.host_str().expect("validated host").trim_matches(['[', ']']).to_owned(), url.port_or_known_default().expect("https port"))
    }

    /// A client that accepts only this server's known identity, and what its handshakes showed.
    pub fn client(&self) -> anyhow::Result<(reqwest::Client, Arc<Mutex<Observed>>)> {
        let observed = Arc::new(Mutex::new(Observed::default()));
        let client = reqwest::Client::builder()
            .use_preconfigured_tls(trust::config(self.identity.clone(), observed.clone())?)
            .https_only(true)
            .redirect(reqwest::redirect::Policy::none())
            .connect_timeout(Duration::from_secs(8))
            .timeout(Duration::from_secs(30))
            .user_agent(concat!("BattleCatLauncher/", env!("CARGO_PKG_VERSION")))
            .build()
            .context("Cannot prepare a secure connection.")?;
        Ok((client, observed))
    }
}

/// The address reduced to `https://host[:port]`; paths, credentials and queries are refused.
pub fn origin(address: &str) -> anyhow::Result<String> {
    let address = address.trim();
    let url = Url::parse(if address.contains("://") { address.to_owned() } else { format!("https://{address}") }.as_str())
        .ok().context("Enter the server address, for example play.example.com or 203.0.113.5.")?;
    if url.scheme() != "https" { bail!("Servers are reached over HTTPS only."); }
    ensure!(url.username().is_empty() && url.password().is_none() && url.query().is_none() && url.fragment().is_none()
        && matches!(url.path(), "" | "/"), "Enter only the server address, without a path.");
    let host = match url.host().context("Enter the server address.")? {
        Host::Domain(domain) => domain.to_ascii_lowercase(),
        Host::Ipv4(address) => address.to_string(),
        Host::Ipv6(address) => format!("[{address}]"),
    };
    Ok(match url.port() {
        Some(port) => format!("https://{host}:{port}"),
        None => format!("https://{host}"),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn advertised_proxy_destinations_are_safe_native_arguments() {
        let proxy = ProxyEndpoint::try_from("203.0.113.5:12001".to_owned()).unwrap();
        assert_eq!((proxy.host.as_str(), proxy.port), ("203.0.113.5", 12001));
        assert!(ProxyEndpoint::try_from("play.example.com:11001".to_owned()).is_ok());
        for address in ["", "localhost", "localhost:0", "localhost:65536", "localhost:+11001",
            "localhost:11001/path", "localhost -connect_local:11001", "localhost\":11001", "user@localhost:11001"] {
            assert!(ProxyEndpoint::try_from(address.to_owned()).is_err(), "{address}");
        }
    }

    #[test]
    fn addresses_become_https_origins() {
        assert_eq!(origin("Play.Example.com").unwrap(), "https://play.example.com");
        assert_eq!(origin("https://203.0.113.5:8443/").unwrap(), "https://203.0.113.5:8443");
        assert_eq!(origin("[::1]:443").unwrap(), "https://[::1]");
        for refused in ["http://example.com", "https://user@example.com", "https://example.com/api", "https://example.com/?a=1", ""] {
            assert!(origin(refused).is_err(), "{refused}");
        }
    }

    #[test]
    fn the_endpoint_names_host_and_port() {
        assert_eq!(Server::local().endpoint(), ("127.0.0.1".into(), 443));
        let server = Server::new("Friends", "[::1]:8443").unwrap();
        assert_eq!(server.endpoint(), ("::1".into(), 8443));
    }
}
