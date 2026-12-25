//! What today's apps leave behind, made with the library they use.
//!   then clients <node> <n>          an identity, and n signed-in Stream clients as their Keychains hold them
//!   then approve <node> <aza:…>      an identity approves a request: the return URL
use aza_kit::*;
fn hex(b: &[u8]) -> String { b.iter().map(|x| format!("{x:02x}")).collect() }
#[tokio::main]
async fn main() {
    let a: Vec<String> = std::env::args().collect();
    let me = AzaDevice::create(a[2].clone(), "iPhone".into()).await.unwrap();
    println!("{}", me.identity().await);
    if a[1] == "approve" { return println!("{}", me.approve_url(a[3].clone()).await.unwrap()); }
    for _ in 0..a[3].parse::<u32>().unwrap() {
        let scopes = ["sign-in", "read", "write"].map(String::from).to_vec();
        let c = AzaClient::new("stream.aza.network".into(), scopes, "https://stream.aza.network/aza".into(), None).unwrap();
        c.receive(me.approve_url(c.approve_url().unwrap()).await.unwrap()).await.unwrap();
        println!("{}", hex(&c.save().await));
    }
}
