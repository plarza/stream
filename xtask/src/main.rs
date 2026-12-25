use aza_build::{App, Apple};

fn main() -> std::process::ExitCode {
    App { package: "stream-library", apple: Some(Apple { out: "Core", ..Apple::default() }), web: None }.run()
}
