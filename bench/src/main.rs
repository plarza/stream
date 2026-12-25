#[cfg(target_os = "macos")]
#[path = "scenes.rs"]
mod scenes;

#[cfg(target_os = "macos")]
mod after {
    use std::path::{Path, PathBuf};
    use std::sync::{Arc, LazyLock};

    use stream_core::*;

    static RT: LazyLock<tokio::runtime::Runtime> = LazyLock::new(|| tokio::runtime::Builder::new_multi_thread().enable_all().build().unwrap());

    struct Nobody;

    impl Listener for Nobody {
        fn player_changed(&self, _: PlayerState) {}
        fn account_changed(&self, _: AccountState) {}
        fn downloads_changed(&self, _: DownloadStatus) {}
        fn files_changed(&self) {}
        fn signed_out(&self) {}
        fn settings_changed(&self) {}
        fn message(&self, text: String) {
            eprintln!("{text}");
        }
        fn open_url(&self, _: String) {}
        fn secret(&self, _: String) -> Option<String> {
            None
        }
        fn set_secret(&self, _: String, _: Option<String>) {}
    }

    pub struct After {
        core: Arc<StreamCore>,
        sound: Arc<Sound>,
    }

    impl crate::scenes::App for After {
        fn open(at: &Path) -> Arc<Self> {
            let nowhere = || "http://127.0.0.1:9".to_owned();
            let names = ["spotify-accounts", "spotify", "soundcloud", "soundcloud-api", "lyrics", "lastfm", "old-node"];
            let config = Config {
                data: at.join("data").display().to_string(),
                cache: at.join("cache").display().to_string(),
                instead: names.into_iter().map(|n| (n.to_owned(), nowhere())).collect(),
                ..Config::default()
            };
            let core = RT.block_on(StreamCore::open(config, Arc::new(Nobody))).unwrap();
            RT.block_on(core.clone().start());
            let sound = core.sound();
            sound.set_device(48_000, 0);
            Arc::new(After { core, sound })
        }
        fn folders(&self, all: &[PathBuf]) {
            RT.block_on(self.core.clone().set_music_folders(all.iter().map(|p| p.display().to_string()).collect()));
        }
        fn songs(&self) -> usize {
            self.core.listed(SongList::Uploads, SongOrder::default()).len()
        }
        fn scanning(&self) -> bool {
            RT.block_on(self.core.files_status()).scanning
        }
        fn rescan(&self) {
            RT.block_on(self.core.clone().scan());
        }
        fn play(&self, from: usize) {
            let key = self.core.listed(SongList::Uploads, SongOrder::default())[from].0.clone();
            RT.block_on(self.core.clone().play(SongList::Uploads, SongOrder::default(), Some(key), None, false)).unwrap();
        }
        fn toggle(&self) {
            self.core.toggle();
        }
        fn position(&self) -> u32 {
            self.core.position_ms()
        }
        fn find(&self, words: &str) -> usize {
            RT.block_on(self.core.search_library(words.into(), SearchFilter::All)).len()
        }
        fn render(&self, left: &mut [f32], right: &mut [f32]) -> usize {
            // SAFETY: what `Sound` says these are, and both slices are as long.
            unsafe {
                let f: extern "C" fn(*const (), *mut f32, *mut f32, u32) -> u32 = std::mem::transmute(self.sound.render() as usize);
                f(self.sound.address() as usize as *const (), left.as_mut_ptr(), right.as_mut_ptr(), left.len() as u32) as usize
            }
        }
    }
}

fn main() {
    #[cfg(target_os = "macos")]
    scenes::run::<after::After>("after");
}
