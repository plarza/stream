//! Stream's server, at stream.aza.network: only what a Mac needs to sign in with aza, whose phone does the
//! approving. Music goes to the person's own aza account, encrypted; nothing of it comes here, so there is nothing
//! to sign in to and nothing kept on a disk.
//!
//! `STREAM_LISTEN` (127.0.0.1:8080), `STREAM_METRICS` (off).

use std::process::ExitCode;

use aza_server::{App, Relay, Routes, Service, Up};

async fn open(up: Up) -> aza_server::Result<Routes> {
    let app = App::new("stream.aza.network", "Stream").apple(&["H5A6B4L9W8.network.aza.stream"]);
    // All of it is for someone who isn't signed in yet.
    Ok(Routes::public(Relay::new(&up, app).routes()))
}

fn main() -> ExitCode {
    match Service::from_env("stream", "STREAM") {
        Ok(service) => service.run(open),
        Err(e) => {
            aza_server::error!("{e}");
            ExitCode::FAILURE
        }
    }
}

#[cfg(test)]
mod tests {
    use tokio::io::{AsyncReadExt, AsyncWriteExt};
    use tokio::net::TcpStream;

    use super::*;

    async fn ask(at: std::net::SocketAddr, method: &str, path: &str, body: &str) -> String {
        let mut s = TcpStream::connect(at).await.unwrap();
        let head = format!("{method} {path} HTTP/1.1\r\nHost: x\r\nConnection: close\r\nContent-Type: application/json\r\nContent-Length: {}\r\n\r\n", body.len());
        s.write_all((head + body).as_bytes()).await.unwrap();
        let mut out = vec![];
        s.read_to_end(&mut out).await.unwrap();
        String::from_utf8_lossy(&out).into_owned()
    }

    #[tokio::test(flavor = "multi_thread")]
    async fn it_hands_a_mac_its_sign_in_and_nothing_else() {
        let up = Service::new("stream").listen("127.0.0.1:0".parse().unwrap()).start(open).await.unwrap();
        let at = up.addr;
        for (method, path, status) in [
            ("GET", "/healthz", "200"),
            ("GET", "/aza", "200"),
            ("GET", "/.well-known/aza/app", "200"),
            ("GET", "/.well-known/apple-app-site-association", "200"),
            ("GET", "/.well-known/aza/request/none", "404"),
            ("GET", "/", "404"),
            ("GET", "/v1/challenge", "404"),
            ("GET", "/v1/files", "404"),
            ("GET", "/metrics", "404"),
            ("POST", "/aza/request", "4"),
            ("POST", "/aza", "4"),
        ] {
            let got = ask(at, method, path, "").await;
            assert!(got.starts_with(&format!("HTTP/1.1 {status}")), "{method} {path}: {got}");
        }
        assert!(ask(at, "GET", "/.well-known/apple-app-site-association", "").await.contains("H5A6B4L9W8.network.aza.stream"));
        up.stop().await;
    }
}
