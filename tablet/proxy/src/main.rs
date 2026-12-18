//! Runs on the tablet. The tablet's programs have reMarkable's server names built in, so those
//! names are pointed at this proxy (hosts file plus our own certificate authority), and it forwards
//! each request to your server with the Host header changed to your server's name.
//! Responses pass through untouched, including the notification WebSocket.

mod http;
mod update;
mod watch;

use std::net::SocketAddr;
use std::sync::Arc;
use std::time::Duration;
use tokio::io::{AsyncRead, AsyncWrite, AsyncWriteExt, BufReader};
use tokio::net::{TcpListener, TcpStream};
use tokio_rustls::rustls::pki_types::pem::PemObject;
use tokio_rustls::rustls::pki_types::{CertificateDer, PrivateKeyDer, ServerName};
use tokio_rustls::rustls::{ClientConfig, RootCertStore, ServerConfig};
use tokio_rustls::{TlsAcceptor, TlsConnector};

const USAGE: &str = "usage: rml-proxy --cert <chain.pem> --key <key.pem> --upstream <https://host[:port]>
  [--listen 127.0.0.1:443]
  [--upstream-ca <ca.pem>]   also trust this authority for the upstream (testing)
  [--sync-on-save <folder>]  ask the tablet to sync whenever a page in this library is saved
  [--updates <folder>]       keep what is installed in this folder up to date from the upstream
An http:// upstream is accepted only on this machine (for example through ssh -R).";

trait Stream: AsyncRead + AsyncWrite + Unpin + Send {}
impl<T: AsyncRead + AsyncWrite + Unpin + Send> Stream for T {}

struct Upstream {
    /// Value of the Host header: the host, with the port if it is not the default one.
    authority: String,
    host: String,
    port: u16,
    tls: Option<(TlsConnector, ServerName<'static>)>,
}

impl Upstream {
    fn new(url: &str, extra_ca: Option<&str>) -> Result<Upstream, String> {
        let (secure, rest) = match url.split_once("://") {
            Some(("https", rest)) => (true, rest),
            Some(("http", rest)) => (false, rest),
            _ => return Err("the upstream must start with https:// or http://".into()),
        };
        let authority = rest.trim_end_matches('/').to_string();
        let default_port = if secure { 443 } else { 80 };
        let (host, port) = match authority.rsplit_once(':') {
            Some((host, port)) => (host, port.parse().map_err(|_| "bad upstream port")?),
            None => (authority.as_str(), default_port),
        };
        let host = host.to_string();
        if host.is_empty() || host.contains('/') {
            return Err("the upstream is a host name, without a path".into());
        }
        // A redirected name would send the proxy back to itself.
        if host.ends_with(".remarkable.com") {
            return Err("the upstream cannot be a reMarkable name".into());
        }
        let tls = if secure {
            let mut roots = RootCertStore::empty();
            roots.extend(webpki_roots::TLS_SERVER_ROOTS.iter().cloned());
            if let Some(file) = extra_ca {
                for cert in CertificateDer::pem_file_iter(file).map_err(|e| format!("{file}: {e}"))? {
                    roots.add(cert.map_err(|e| format!("{file}: {e}"))?).map_err(|e| format!("{file}: {e}"))?;
                }
            }
            let config = ClientConfig::builder().with_root_certificates(roots).with_no_client_auth();
            let name = ServerName::try_from(host.clone()).map_err(|_| "bad upstream host name")?;
            Some((TlsConnector::from(Arc::new(config)), name))
        } else {
            if host != "127.0.0.1" && host != "localhost" {
                return Err("without TLS the upstream must be on this machine".into());
            }
            None
        };
        Ok(Upstream { authority, host, port, tls })
    }

    async fn connect(&self) -> std::io::Result<Box<dyn Stream>> {
        let attempt = async {
            let tcp = TcpStream::connect((self.host.as_str(), self.port)).await?;
            tcp.set_nodelay(true)?;
            Ok::<Box<dyn Stream>, std::io::Error>(match &self.tls {
                Some((connector, name)) => Box::new(connector.connect(name.clone(), tcp).await?),
                None => Box::new(tcp),
            })
        };
        tokio::time::timeout(Duration::from_secs(30), attempt)
            .await
            .map_err(|_| std::io::Error::new(std::io::ErrorKind::TimedOut, "upstream did not answer"))?
    }
}

fn server_config(cert: &str, key: &str) -> Result<ServerConfig, String> {
    let chain = CertificateDer::pem_file_iter(cert)
        .and_then(|certs| certs.collect::<Result<Vec<_>, _>>())
        .map_err(|e| format!("{cert}: {e}"))?;
    let key = PrivateKeyDer::from_pem_file(key).map_err(|e| format!("{key}: {e}"))?;
    ServerConfig::builder()
        .with_no_client_auth()
        .with_single_cert(chain, key)
        .map_err(|e| e.to_string())
}

/// One connection from a program on the tablet.
async fn serve<S: Stream>(client: S, upstream: &Upstream) -> std::io::Result<()> {
    let (client_read, mut client_write) = tokio::io::split(client);
    let server = match upstream.connect().await {
        Ok(server) => server,
        Err(error) => {
            let _ = client_write
                .write_all(b"HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
                .await;
            let _ = client_write.shutdown().await;
            return Err(error);
        }
    };
    let (mut server_read, mut server_write) = tokio::io::split(server);
    let mut client_read = BufReader::new(client_read);

    let requests = async {
        let result = http::forward_requests(&mut client_read, &mut server_write, &upstream.authority).await;
        let _ = server_write.shutdown().await;
        result
    };
    let responses = async {
        let result = tokio::io::copy(&mut server_read, &mut client_write).await;
        let _ = client_write.shutdown().await;
        result
    };
    tokio::pin!(requests, responses);
    // The connection is over when the server's side is. A client that has finished sending still
    // gets the rest of the answer.
    tokio::select! {
        result = &mut responses => result.map(|_| ()),
        result = &mut requests => {
            result?;
            responses.await.map(|_| ())
        }
    }
}

fn option(args: &[String], name: &str) -> Option<String> {
    args.iter().position(|a| a == name).and_then(|i| args.get(i + 1)).cloned()
}

async fn run(args: Vec<String>) -> Result<(), String> {
    let required = |name: &str| option(&args, name).ok_or_else(|| USAGE.to_string());
    let listen: SocketAddr = option(&args, "--listen")
        .unwrap_or_else(|| "127.0.0.1:443".into())
        .parse()
        .map_err(|_| "--listen needs an address and port")?;
    let config = server_config(&required("--cert")?, &required("--key")?)?;
    let upstream = Arc::new(Upstream::new(&required("--upstream")?, option(&args, "--upstream-ca").as_deref())?);
    let acceptor = TlsAcceptor::from(Arc::new(config));
    let listener = TcpListener::bind(listen).await.map_err(|e| format!("{listen}: {e}"))?;
    eprintln!("listening on {listen}, forwarding to {}", upstream.authority);
    let library = option(&args, "--sync-on-save");
    if let Some(folder) = option(&args, "--updates") {
        update::start(folder.into(), library.as_ref().map(Into::into), upstream.clone());
    }
    if let Some(library) = library {
        watch::start(library.into());
    }

    loop {
        let (tcp, _) = match listener.accept().await {
            Ok(accepted) => accepted,
            Err(error) => {
                eprintln!("accept: {error}");
                tokio::time::sleep(Duration::from_secs(1)).await;
                continue;
            }
        };
        let (acceptor, upstream) = (acceptor.clone(), upstream.clone());
        tokio::spawn(async move {
            let _ = tcp.set_nodelay(true);
            let result = match acceptor.accept(tcp).await {
                Ok(tls) => serve(tls, &upstream).await,
                Err(error) => Err(error),
            };
            if let Err(error) = result {
                // closed without a TLS goodbye is normal for many clients
                if error.kind() != std::io::ErrorKind::UnexpectedEof {
                    eprintln!("connection: {error}");
                }
            }
        });
    }
}

#[tokio::main(flavor = "current_thread")]
async fn main() {
    // an update runs a new program once with this before putting it in place
    if std::env::args().nth(1).as_deref() == Some("--check") {
        return;
    }
    // the one crypto provider that is built in
    let _ = tokio_rustls::rustls::crypto::ring::default_provider().install_default();
    if let Err(message) = run(std::env::args().skip(1).collect()).await {
        eprintln!("{message}");
        std::process::exit(1);
    }
}

#[cfg(test)]
mod tests {
    use super::Upstream;

    #[test]
    fn upstream_addresses() {
        let plain = Upstream::new("https://sync.example.com/", None).unwrap();
        assert_eq!((plain.authority.as_str(), plain.port, plain.tls.is_some()), ("sync.example.com", 443, true));
        let local = Upstream::new("http://127.0.0.1:8484", None).unwrap();
        assert_eq!((local.authority.as_str(), local.port, local.tls.is_some()), ("127.0.0.1:8484", 8484, false));
        for bad in ["sync.example.com", "http://sync.example.com", "https://eu.tectonic.remarkable.com",
                    "https://a.example/path", "https://"] {
            assert!(Upstream::new(bad, None).is_err(), "{bad}");
        }
    }
}
