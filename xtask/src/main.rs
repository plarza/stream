use aza_build::{App, Apple};

fn main() -> std::process::ExitCode {
    App { package: "stream-library", apple: Some(Apple { out: "Apple", ..Apple::default() }), web: None }.run()
}
