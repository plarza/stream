#[path = "../../src/scenes.rs"]
mod scenes;

use std::path::{Path, PathBuf};
use std::sync::Arc;

use stream_core::*;

unsafe extern "C" {
    /// The core's own, by name: it's no part of what Rust sees of it.
    fn stream_core_render(left: *mut f32, right: *mut f32, frames: u32) -> u32;
}

struct Nobody;

impl CoreDelegate for Nobody {
    fn player_changed(&self, _: PlayerState) {}
    fn library_changed(&self) {}
    fn account_changed(&self, _: AccountState) {}
    fn open_url(&self, _: String) {}
    fn secret_get(&self, _: String) -> Option<String> {
        None
    }
    fn secret_set(&self, _: String, _: Option<String>) {}
    fn message(&self, text: String) {
        eprintln!("{text}");
    }
    fn sync_needed(&self) {}
    fn history_changed(&self) {}
    fn settings_changed(&self) {}
    fn downloads_changed(&self) {}
}

struct Before(Arc<StreamCore>);

impl scenes::App for Before {
    fn open(at: &Path) -> Arc<Self> {
        let nowhere = || Some("http://127.0.0.1:9".to_owned());
        let config = CoreConfig {
            data_dir: at.join("data").display().to_string(),
            cache_dir: at.join("cache").display().to_string(),
            music_dir: None,
            downloads_dir: None,
            is_phone: false,
            spotify_accounts_url: nowhere(),
            spotify_api_url: nowhere(),
            lyrics_url: nowhere(),
            soundcloud_url: nowhere(),
            soundcloud_api_url: nowhere(),
        };
        let core = StreamCore::new(config, Arc::new(Nobody)).unwrap();
        core.set_output_rate(48_000);
        Arc::new(Before(core))
    }
    fn folders(&self, all: &[PathBuf]) {
        self.0.clone().set_music_folders(all.iter().map(|p| p.display().to_string()).collect());
    }
    fn songs(&self) -> usize {
        self.0.section_tracks(LibrarySection::Uploads).len()
    }
    fn scanning(&self) -> bool {
        !self.0.scan_progress().finished
    }
    fn rescan(&self) {
        self.0.clone().rescan();
    }
    fn play(&self, from: usize) {
        self.0.play(self.0.section_tracks(LibrarySection::Uploads), from as u32, None, false);
    }
    fn toggle(&self) {
        self.0.toggle();
    }
    fn position(&self) -> u32 {
        self.0.position_ms()
    }
    fn find(&self, words: &str) -> usize {
        self.0.search_library(words.into(), SearchFilter::All).len()
    }
    fn render(&self, left: &mut [f32], right: &mut [f32]) -> usize {
        // SAFETY: both slices are as long.
        unsafe { stream_core_render(left.as_mut_ptr(), right.as_mut_ptr(), left.len() as u32) as usize }
    }
}

fn main() {
    scenes::run::<Before>("before");
}
