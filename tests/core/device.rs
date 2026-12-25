use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::{Arc, LazyLock, Mutex};
use std::time::{Duration, Instant};

use aza_sync::fake::Node;
use stream_core::*;

use crate::fake::Fake;
use crate::session::{Line, Spotify};

static RT: LazyLock<tokio::runtime::Runtime> = LazyLock::new(|| tokio::runtime::Builder::new_multi_thread().enable_all().build().unwrap());

/// Waits for something the core does.
pub fn wait<F: Future>(f: F) -> F::Output {
    RT.block_on(f)
}

/// Waits until `f` is true; panics with `what` after `secs`.
#[track_caller]
pub fn until(secs: u64, what: &str, mut f: impl FnMut() -> bool) {
    let end = Instant::now() + Duration::from_secs(secs);
    while !f() {
        assert!(Instant::now() < end, "timed out after {secs} s waiting for {what}");
        std::thread::sleep(Duration::from_millis(4));
    }
}

#[derive(Default)]
pub struct Events {
    secrets: Mutex<HashMap<String, String>>,
    pub messages: Mutex<Vec<String>>,
    pub links: Mutex<Vec<String>>,
}

impl Events {
    pub fn set(&self, key: &str, value: &str) {
        self.secrets.lock().unwrap().insert(key.into(), value.into());
    }
    pub fn said(&self) -> Vec<String> {
        self.messages.lock().unwrap().clone()
    }
}

impl Listener for Events {
    fn player_changed(&self, _: PlayerState) {}
    fn account_changed(&self, _: AccountState) {}
    fn downloads_changed(&self, _: DownloadStatus) {}
    fn files_changed(&self) {}
    fn signed_out(&self) {}
    fn settings_changed(&self) {}
    fn message(&self, text: String) {
        self.messages.lock().unwrap().push(text);
    }
    fn open_url(&self, url: String) {
        self.links.lock().unwrap().push(url);
    }
    fn secret(&self, key: String) -> Option<String> {
        self.secrets.lock().unwrap().get(&key).cloned()
    }
    fn set_secret(&self, key: String, value: Option<String>) {
        let mut s = self.secrets.lock().unwrap();
        match value {
            Some(v) => s.insert(key, v),
            None => s.remove(&key),
        };
    }
}

/// One device running Stream.
pub struct Device {
    pub core: Arc<StreamCore>,
    pub events: Arc<Events>,
    pub spotify: Arc<Spotify>,
    pub dir: Arc<tempfile::TempDir>,
    config: Config,
}

pub fn library() -> String {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../tests/library/Music").canonicalize().unwrap().display().to_string()
}

pub struct Setup<'a> {
    pub phone: bool,
    pub fake: Option<&'a Fake>,
    /// Signed in to Spotify's account, and for playback.
    pub spotify: bool,
    /// The Stream node of before, where a real one runs.
    pub old_node: Option<String>,
    /// Before the core first opens.
    pub before: &'a dyn Fn(&Path, &Events),
}

impl Default for Setup<'_> {
    fn default() -> Self {
        Setup { phone: false, fake: None, spotify: false, old_node: None, before: &|_, _| {} }
    }
}

impl Device {
    pub fn new(s: Setup<'_>) -> Device {
        let dir = Arc::new(tempfile::tempdir().unwrap());
        let events = Arc::new(Events::default());
        // Without a stand-in nothing listens: what reaches for the network fails fast.
        let at = |path: &str| s.fake.map_or("http://127.0.0.1:9".to_string(), |f| format!("{}{path}", f.url));
        let places = [
            ("spotify-accounts", "/spotify-accounts"),
            ("spotify", "/spotify"),
            ("soundcloud", "/sc-web"),
            ("soundcloud-api", "/sc-api"),
            ("lyrics", "/lyrics"),
            ("lastfm", "/lastfm"),
            ("old-node", "/node"),
        ];
        let mut instead: std::collections::HashMap<String, String> = places.iter().map(|(k, p)| (k.to_string(), at(p))).collect();
        instead.extend(s.old_node.clone().map(|n| ("old-node".to_string(), n)));
        let config = Config {
            data: dir.path().join("data").display().to_string(),
            cache: dir.path().join("cache").display().to_string(),
            downloads: None,
            old_music: Some(dir.path().join("Documents/Music").display().to_string()),
            phone: s.phone,
            instead,
        };
        if s.spotify {
            events.set("spotify.web", r#"{"access_token":"token","refresh_token":null,"expires_at":4000000000}"#);
            events.set("spotify.playback", "saved");
        }
        std::fs::create_dir_all(dir.path().join("data")).unwrap();
        (s.before)(dir.path(), &events);
        let spotify = Arc::new(Spotify::default());
        let core = wait(StreamCore::with(config.clone(), events.clone(), Arc::new(Line(spotify.clone())))).unwrap();
        if s.spotify {
            wait(core.clone().set_spotify_client_id("fakeclientid".into()));
        }
        wait(async { core.begin() });
        Device { core, events, spotify, dir, config }
    }

    /// A Mac with the test library as its music folder.
    pub fn mac() -> Device {
        let d = Device::new(Setup::default());
        d.scan();
        d
    }

    pub fn phone() -> Device {
        Device::new(Setup { phone: true, ..Default::default() })
    }

    /// A Mac with the test library, signed in to the invented Spotify and able to reach SoundCloud.
    pub fn online(fake: &Fake) -> Device {
        let d = Device::new(Setup { fake: Some(fake), spotify: true, ..Default::default() });
        until(8, "Spotify to sign in", || d.core.account().spotify_user.is_some() && d.core.is_connected());
        d.scan();
        d
    }

    pub fn scan(&self) {
        wait(self.core.clone().set_music_folders(vec![library()]));
        until(16, "the library to be scanned", || !self.status().scanning && self.songs(SongList::Uploads).len() == 8);
    }

    /// The app is gone and started again.
    pub fn again(self) -> Device {
        let (events, spotify, dir, config) = (self.events.clone(), self.spotify.clone(), self.dir.clone(), self.config.clone());
        wait(self.core.leave());
        drop(self);
        let core = wait(StreamCore::with(config.clone(), events.clone(), Arc::new(Line(spotify.clone())))).unwrap();
        wait(async { core.begin() });
        Device { core, events, spotify, dir, config }
    }

    /// Signs in to an account's journal.
    pub fn join(&self, node: &Node, id: u8) {
        let log = node.client(id);
        wait(async { self.core.follow("me".into(), log) });
    }

    pub fn status(&self) -> FilesStatus {
        wait(self.core.files_status())
    }

    pub fn songs(&self, list: SongList) -> Vec<Track> {
        self.core.listed(list, SongOrder::default()).into_iter().map(|(_, t)| t).collect()
    }

    pub fn keys(&self, list: SongList) -> Vec<String> {
        self.core.listed(list, SongOrder::default()).into_iter().map(|(k, _)| k).collect()
    }

    pub fn titles(&self, list: SongList) -> Vec<String> {
        self.songs(list).into_iter().map(|t| t.title).collect()
    }

    pub fn of(id: &str) -> SongList {
        SongList::Of { id: id.into() }
    }

    pub fn shelf(&self, shelf: Shelf) -> Vec<Item> {
        self.core.covers(shelf, "")
    }

    pub fn names(&self, shelf: Shelf) -> Vec<String> {
        self.shelf(shelf).into_iter().map(|i| i.title).collect()
    }

    #[track_caller]
    pub fn item(&self, shelf: Shelf, title: &str) -> Item {
        self.shelf(shelf).into_iter().find(|i| i.title == title).unwrap_or_else(|| panic!("no {title:?} in {:?}", self.names(shelf)))
    }

    #[track_caller]
    pub fn song(&self, title: &str) -> Track {
        self.songs(SongList::Uploads).into_iter().find(|t| t.title == title).unwrap_or_else(|| panic!("no song {title:?}"))
    }

    pub fn home(&self) -> Home {
        let feed = wait(self.core.clone().home());
        wait(feed.next()).unwrap().unwrap()
    }

    pub fn pins(&self) -> Vec<String> {
        self.home().pins.into_iter().map(|p| p.title).collect()
    }

    pub fn page(&self, id: &str) -> Option<Page> {
        let feed = wait(self.core.clone().page(id.into()));
        wait(async { tokio::time::timeout(Duration::from_millis(500), feed.next()).await.ok()?.unwrap() })
    }

    pub fn play(&self, list: SongList, key: Option<String>) {
        wait(self.core.clone().play(list, SongOrder::default(), key, None, false)).unwrap();
    }

    pub fn playing(&self) -> String {
        self.core.state().track.map(|t| t.title).unwrap_or_default()
    }

    pub fn downloads(&self) -> PathBuf {
        PathBuf::from(wait(self.core.folders()).downloads)
    }
}

/// The audio device: takes sound out as fast as it comes, and keeps it.
pub struct Ear {
    sound: Arc<Sound>,
    pub left: Vec<f32>,
}

impl Ear {
    pub fn on(d: &Device, rate: u32) -> Ear {
        let sound = d.core.sound();
        sound.set_device(rate, 0);
        Ear { sound, left: vec![] }
    }

    /// Takes up to `frames`, as the device does; answers how many were real.
    pub fn pull(&mut self, frames: usize) -> usize {
        type Render = unsafe extern "C" fn(*const std::ffi::c_void, *mut f32, *mut f32, u32) -> u32;
        // SAFETY: what `Sound` says of itself.
        let render: Render = unsafe { std::mem::transmute(self.sound.render() as usize) };
        let (mut l, mut r) = (vec![0f32; frames], vec![0f32; frames]);
        let n = unsafe { render(self.sound.address() as usize as *const _, l.as_mut_ptr(), r.as_mut_ptr(), frames as u32) } as usize;
        self.left.extend(&l[..n]);
        n
    }

    /// Hears so many frames, waiting for them.
    #[track_caller]
    pub fn hear(&mut self, frames: usize) {
        let (mut got, end) = (0, Instant::now() + Duration::from_secs(16));
        while got < frames {
            assert!(Instant::now() < end, "the sound stopped after {got} of {frames} frames");
            let n = self.pull((frames - got).min(512));
            got += n;
            if n == 0 {
                std::thread::sleep(Duration::from_millis(1));
            }
        }
    }

    /// Hears all there is until the player stops.
    pub fn hear_out(&mut self, d: &Device) {
        until(32, "the queue to end", || {
            while self.pull(512) > 0 {}
            d.core.state().status == PlaybackStatus::Stopped
        });
    }

    pub fn missed(&self) -> u64 {
        self.sound.missed()
    }
}
