use std::sync::{Arc, Mutex};

use base64::Engine;
use rustls::client::WebPkiServerVerifier;
use rustls::client::danger::{HandshakeSignatureValid, ServerCertVerified, ServerCertVerifier};
use rustls::crypto::{CryptoProvider, verify_tls12_signature, verify_tls13_signature};
use rustls::pki_types::{CertificateDer, ServerName, UnixTime};
use rustls::{DigitallySignedStruct, Error, RootCertStore, SignatureScheme};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};

/// How a server proves it is the one the player added.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", tag = "kind", content = "key")]
pub enum Identity {
    /// A certificate Windows trusts for the server's address.
    Public,
    /// The key the server showed on first contact, as curl pins it: `sha256//` and the base64
    /// SHA-256 of its SubjectPublicKeyInfo. Servers without a domain sign their own certificates.
    Key(String),
}

/// What a connection's handshake showed.
#[derive(Debug, Default)]
pub struct Observed {
    pub identity: Option<Identity>,
    /// The server no longer shows the identity it had.
    pub changed: bool,
}

#[derive(Debug)]
struct Verifier {
    known: Option<Identity>,
    public: Arc<WebPkiServerVerifier>,
    provider: Arc<CryptoProvider>,
    observed: Arc<Mutex<Observed>>,
}

impl ServerCertVerifier for Verifier {
    fn verify_server_cert(&self, end_entity: &CertificateDer<'_>, intermediates: &[CertificateDer<'_>], server_name: &ServerName<'_>,
        ocsp: &[u8], now: UnixTime) -> Result<ServerCertVerified, Error> {
        let public = self.public.verify_server_cert(end_entity, intermediates, server_name, ocsp, now);
        let shown = match (&self.known, public) {
            (Some(Identity::Public) | None, Ok(_)) => Identity::Public,
            (None, Err(_)) => Identity::Key(key_pin(end_entity)?),
            (Some(Identity::Key(pinned)), _) if key_pin(end_entity)? == *pinned => Identity::Key(pinned.clone()),
            (Some(_), _) => {
                self.observed.lock().unwrap().changed = true;
                return Err(Error::General("the server's identity changed".into()));
            }
        };
        self.observed.lock().unwrap().identity = Some(shown);
        Ok(ServerCertVerified::assertion())
    }

    fn verify_tls12_signature(&self, message: &[u8], certificate: &CertificateDer<'_>, signature: &DigitallySignedStruct)
        -> Result<HandshakeSignatureValid, Error> {
        verify_tls12_signature(message, certificate, signature, &self.provider.signature_verification_algorithms)
    }

    fn verify_tls13_signature(&self, message: &[u8], certificate: &CertificateDer<'_>, signature: &DigitallySignedStruct)
        -> Result<HandshakeSignatureValid, Error> {
        verify_tls13_signature(message, certificate, signature, &self.provider.signature_verification_algorithms)
    }

    fn supported_verify_schemes(&self) -> Vec<SignatureScheme> {
        self.provider.signature_verification_algorithms.supported_schemes()
    }
}

/// TLS settings that accept the server only with its known identity; a server seen for the first
/// time is accepted with the identity it shows, which `observed` reports.
pub fn config(known: Option<Identity>, observed: Arc<Mutex<Observed>>) -> anyhow::Result<rustls::ClientConfig> {
    let provider = Arc::new(rustls::crypto::ring::default_provider());
    let mut roots = RootCertStore::empty();
    roots.add_parsable_certificates(rustls_native_certs::load_native_certs().certs);
    let public = WebPkiServerVerifier::builder_with_provider(Arc::new(roots), provider.clone()).build()?;
    let verifier = Verifier { known, public, provider: provider.clone(), observed };
    Ok(rustls::ClientConfig::builder_with_provider(provider)
        .with_safe_default_protocol_versions()?
        .dangerous()
        .with_custom_certificate_verifier(Arc::new(verifier))
        .with_no_client_auth())
}

fn key_pin(certificate: &CertificateDer<'_>) -> Result<String, Error> {
    let certificate = rustls_webpki::EndEntityCert::try_from(certificate).map_err(|_| Error::General("invalid server certificate".into()))?;
    let digest = Sha256::digest(certificate.subject_public_key_info().as_ref());
    Ok(format!("sha256//{}", base64::engine::general_purpose::STANDARD.encode(digest)))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_pin_is_the_one_curl_checks() {
        // The expected value is OpenSSL's SHA-256 of the certificate's SubjectPublicKeyInfo.
        let pem = include_bytes!("../test/server-certificate.pem");
        let certificate = rustls::pki_types::pem::PemObject::from_pem_slice(pem).unwrap();
        assert_eq!(key_pin(&certificate).unwrap(), "sha256//zz/Qe2ZUNpfFeavUL6YxBQschfazoAiLod1hx2brXA4=");
    }
}
