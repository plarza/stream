//! Songs as files: those kept on this device, those that were streamed, and those arriving from
//! your account while they play.

use std::collections::HashMap;
use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom};
use std::os::unix::fs::FileExt;
use std::path::{Component, Path, PathBuf};
use std::sync::{Arc, Condvar, Mutex, MutexGuard, RwLock};
use std::time::Duration;

use anyhow::{Context, Result, bail};
use sha2::{Digest, Sha256};
use symphonia::core::io::MediaSource;
use tokio::runtime::Handle;

use crate::library::Library;
use crate::old_node::OldNode;
use crate::player::Unreachable;
use crate::types::hex;

/// Songs streamed and not downloaded are kept up to this much, the last played longest.
pub const CACHE: u64 = 1 << 31;
/// What your account's node hands out at once.
const PIECE: usize = 1 << 22;
/// Without a byte for this long, the way to a song is broken.
const SILENCE: Duration = Duration::from_secs(32);

fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|e| e.into_inner())
}

/// Runs something on the runtime and waits here for it, as long as `still` holds.
pub fn wait<T: Send + 'static>(rt: &Handle, f: impl Future<Output = T> + Send + 'static, still: &dyn Fn() -> bool) -> Option<T> {
    let (tell, told) = std::sync::mpsc::sync_channel(1);
    let task = rt.spawn(async move { drop(tell.send(f.await)) });
    loop {
        match told.recv_timeout(Duration::from_millis(64)) {
            Ok(v) => return Some(v),
            Err(std::sync::mpsc::RecvTimeoutError::Disconnected) => return None,
            Err(_) if !still() => {
                task.abort();
                return None;
            }
            Err(_) => {}
        }
    }
}

pub fn hash_file(path: &Path) -> io::Result<String> {
    let (mut f, mut h, mut buf) = (File::open(path)?, Sha256::new(), vec![0; 1 << 20]);
    loop {
        match f.read(&mut buf)? {
            0 => return Ok(hex(&h.finalize())),
            n => h.update(&buf[..n]),
        }
    }
}

fn ending(rel: &str) -> String {
    Path::new(rel).extension().and_then(|e| e.to_str()).map_or("audio".into(), str::to_ascii_lowercase)
}

fn part_of(path: &Path) -> PathBuf {
    let mut name = path.file_name().unwrap_or_default().to_os_string();
    name.push(".part");
    path.with_file_name(name)
}

/// Moves a file, by copying where it's to another disk.
fn move_file(from: &Path, to: &Path) -> Result<()> {
    if let Some(dir) = to.parent() {
        std::fs::create_dir_all(dir).with_context(|| format!("couldn't make {}", dir.display()))?;
    }
    if std::fs::rename(from, to).is_ok() {
        return Ok(());
    }
    let part = part_of(to);
    let copied = std::fs::copy(from, &part).and_then(|_| std::fs::rename(&part, to));
    if let Err(e) = copied {
        let _ = std::fs::remove_file(part);
        return Err(anyhow::Error::new(e).context("couldn't move the file"));
    }
    let _ = std::fs::remove_file(from);
    Ok(())
}

/// Removes the folders `name` was in under `root` that are empty now but for Finder's own file.
fn prune(root: &Path, name: &Path) {
    for dir in name.ancestors().skip(1).take_while(|d| !d.as_os_str().is_empty()) {
        let dir = root.join(dir);
        if std::fs::read_dir(&dir).is_ok_and(|mut d| d.all(|e| e.is_ok_and(|e| e.file_name() == ".DS_Store"))) {
            let _ = std::fs::remove_file(dir.join(".DS_Store"));
        }
        if std::fs::remove_dir(&dir).is_err() {
            break;
        }
    }
}

/// Keeps a folder's files under `most` bytes, dropping those used longest ago.
pub fn trim(dir: &Path, most: u64) {
    let Ok(all) = std::fs::read_dir(dir) else { return };
    let mut files: Vec<_> = all
        .filter_map(Result::ok)
        .filter(|e| e.path().extension().is_some_and(|x| x != "part"))
        .filter_map(|e| e.metadata().ok().and_then(|m| Some((m.modified().ok()?, m.len(), e.path()))))
        .collect();
    let mut total: u64 = files.iter().map(|f| f.1).sum();
    files.sort();
    for (_, len, path) in files {
        if total <= most {
            break;
        }
        if std::fs::remove_file(path).is_ok() {
            total -= len;
        }
    }
}

/// Opens a file that's kept while it's used.
pub fn open_used(path: &Path) -> io::Result<File> {
    let f = File::open(path)?;
    let _ = f.set_modified(std::time::SystemTime::now());
    Ok(f)
}

pub struct Files {
    lib: Arc<Library>,
    rt: Handle,
    /// Downloads, each at the path it had where it came from. `tracks.kept` is its name in here.
    downloads: RwLock<PathBuf>,
    cache: PathBuf,
    coming: Mutex<HashMap<String, Arc<Coming>>>,
    /// Held so that the next song goes on arriving.
    next: Mutex<Option<Hold>>,
    /// Where files are that no device has given to the account yet.
    pub old: RwLock<Option<Arc<OldNode>>>,
}

impl Files {
    pub fn new(lib: Arc<Library>, rt: Handle, downloads: PathBuf, cache: PathBuf) -> Arc<Files> {
        let _ = std::fs::create_dir_all(&cache);
        // What was arriving when the app went is only known in memory: it starts again.
        for e in std::fs::read_dir(&cache).into_iter().flatten().filter_map(Result::ok) {
            if e.path().extension().is_some_and(|x| x == "part") {
                let _ = std::fs::remove_file(e.path());
            }
        }
        Arc::new(Files { lib, rt, downloads: RwLock::new(downloads), cache, coming: Mutex::default(), next: Mutex::default(), old: RwLock::default() })
    }

    // ---- kept here ----------------------------------------------------------------------------

    pub fn downloads(&self) -> PathBuf {
        self.downloads.read().unwrap_or_else(|e| e.into_inner()).clone()
    }

    /// A download's file, while it's there.
    pub fn kept(&self, name: Option<&str>) -> Option<PathBuf> {
        let path = self.downloads().join(name.filter(|n| !n.is_empty())?);
        path.exists().then_some(path)
    }

    /// Moves `file` in among the downloads, at `rel` or the first number of it that's free.
    /// Answers its name.
    pub fn keep(&self, file: &Path, rel: &str) -> Result<String> {
        let dir = self.downloads();
        let plain = Path::new(rel).components().filter_map(|c| if let Component::Normal(s) = c { Some(s) } else { None });
        let mut wanted: PathBuf = plain.collect();
        if wanted.as_os_str().is_empty() {
            wanted = file.file_name().context("a file without a name")?.into();
        }
        let stem = wanted.file_stem().unwrap_or_default().to_string_lossy().into_owned();
        let ext = wanted.extension().map_or(String::new(), |e| format!(".{}", e.to_string_lossy()));
        let mut name = wanted.clone();
        for n in 2.. {
            if !dir.join(&name).exists() {
                break;
            }
            name = wanted.with_file_name(format!("{stem} {n}{ext}"));
        }
        move_file(file, &dir.join(&name))?;
        Ok(name.to_string_lossy().into_owned())
    }

    pub fn drop_kept(&self, name: &str) {
        let dir = self.downloads();
        if !name.is_empty() && std::fs::remove_file(dir.join(name)).is_ok() {
            prune(&dir, Path::new(name));
        }
    }

    /// Moves every download to another folder, where new ones go from now on.
    pub fn move_downloads(&self, to: PathBuf) {
        let from = std::mem::replace(&mut *self.downloads.write().unwrap_or_else(|e| e.into_inner()), to.clone());
        if from == to {
            return;
        }
        let all = self.lib.read(|db| db.query("SELECT id, kept FROM tracks WHERE kept > ''", (), |r| Ok((r.get::<_, String>(0)?, r.get::<_, String>(1)?))));
        for (id, name) in all {
            let file = from.join(&name);
            if !file.exists() {
                continue;
            }
            match self.keep(&file, &name) {
                Ok(new) => {
                    if new != name {
                        self.lib.keep(&id, Some(&new));
                    }
                    prune(&from, Path::new(&name));
                }
                Err(_) => aza_rt::warn!("a download couldn't be moved"),
            }
        }
    }

    // ---- arriving -----------------------------------------------------------------------------

    fn cached(&self, hash: &str, rel: &str) -> PathBuf {
        self.cache.join(format!("{hash}.{}", ending(rel)))
    }

    /// One of your files from another device: what was streamed before, or as it arrives.
    pub fn open(self: &Arc<Self>, hash: &str, rel: &str, size: u64) -> Result<Box<dyn MediaSource>> {
        if let Ok(f) = open_used(&self.cached(hash, rel)) {
            return Ok(Box::new(f));
        }
        let hold = self.fetch(hash, rel, size)?;
        let file = File::open(&hold.0.part)?;
        Ok(Box::new(Reader { file, at: 0, hold }))
    }

    /// The song that's next, so that it's here in time.
    pub fn prepare(self: &Arc<Self>, hash: &str, rel: &str, size: u64) {
        let hold = if self.cached(hash, rel).exists() { None } else { self.fetch(hash, rel, size).ok() };
        *lock(&self.next) = hold;
    }

    /// The whole file, for good: out of the cache, or as soon as it's here.
    pub async fn take(self: &Arc<Self>, hash: &str, rel: &str, size: u64, progress: Arc<dyn Fn(f32) + Send + Sync>) -> Result<PathBuf> {
        let done = self.cached(hash, rel);
        while !done.exists() {
            let hold = self.fetch(hash, rel, size)?;
            loop {
                let more = hold.0.more.notified();
                let (part, ended) = {
                    let g = lock(&hold.0.got);
                    (g.pieces.iter().filter(|p| **p).count() as f32 / g.pieces.len().max(1) as f32, g.ended.clone())
                };
                progress(part);
                match ended {
                    Some(Ended::Whole) => break,
                    Some(Ended::Broken(why)) => return Err(Unreachable(why).into()),
                    Some(Ended::Absent) => bail!(ABSENT),
                    Some(Ended::Damaged) => bail!("the song arrived damaged; try again"),
                    None => more.await,
                }
            }
        }
        progress(1.0);
        Ok(done)
    }

    /// Goes on fetching a file for as long as the answer is held.
    fn fetch(self: &Arc<Self>, hash: &str, rel: &str, size: u64) -> Result<Hold> {
        let mut all = lock(&self.coming);
        let c = match all.get(hash) {
            Some(c) if !matches!(lock(&c.got).ended, Some(Ended::Whole | Ended::Damaged)) => c.clone(),
            _ => {
                trim(&self.cache, CACHE.saturating_sub(size));
                let part = self.cache.join(format!("{hash}.part"));
                File::create(&part)?.set_len(size)?;
                let got = Got { pieces: vec![false; (size as usize).div_ceil(PIECE)], ..Default::default() };
                let c = Arc::new(Coming { hash: hash.into(), part, whole: self.cached(hash, rel), size, got: Mutex::new(got), moved: Condvar::new(), more: Default::default() });
                all.insert(hash.into(), c.clone());
                c
            }
        };
        let hold = Hold::on(&c);
        let start = {
            let mut g = lock(&c.got);
            if matches!(g.ended, Some(Ended::Broken(_) | Ended::Absent)) {
                g.ended = None;
            }
            !std::mem::replace(&mut g.running, true)
        };
        if start {
            let me = self.clone();
            self.rt.spawn(async move {
                let ended = loop {
                    let ended = me.fill(&c).await;
                    // Somebody took hold of it just as it was being let go.
                    if ended.is_some() || lock(&c.got).holds == 0 {
                        break ended;
                    }
                };
                let over = matches!(ended, Some(Ended::Whole | Ended::Damaged));
                {
                    let mut g = lock(&c.got);
                    (g.running, g.ended) = (false, ended.or(Some(Ended::Broken("it was let go".into()))));
                }
                c.tell();
                let mut all = lock(&me.coming);
                if over || lock(&c.got).holds == 0 {
                    // Nobody wants the rest: a song passed by. What came is dropped with it.
                    if !over && all.get(&c.hash).is_some_and(|x| Arc::ptr_eq(x, &c)) {
                        let _ = std::fs::remove_file(&c.part);
                    }
                    all.remove(&c.hash);
                }
            });
        }
        Ok(hold)
    }

    async fn fill(&self, c: &Coming) -> Option<Ended> {
        let out = match File::options().write(true).open(&c.part) {
            Ok(f) => Arc::new(f),
            Err(e) => return Some(Ended::Broken(e.to_string())),
        };
        let mut first = true;
        loop {
            // What's read next, then on to the end, then what was jumped over.
            let (at, n) = {
                let g = lock(&c.got);
                if g.holds == 0 {
                    return None;
                }
                let missing = (g.want..g.pieces.len()).chain(0..g.want).find(|i| !g.pieces[*i]);
                let Some(at) = missing else { break };
                let two = !std::mem::take(&mut first) && g.pieces.get(at + 1) == Some(&false);
                (at, 1 + usize::from(two))
            };
            let bytes = match self.piece(&c.hash, (at * PIECE) as u64, n * PIECE).await {
                Ok(b) => b,
                Err(e) => return Some(e),
            };
            let expected = (n * PIECE).min(c.size as usize - at * PIECE);
            if bytes.len() != expected {
                return Some(Ended::Damaged);
            }
            let f = out.clone();
            let wrote = tokio::task::spawn_blocking(move || f.write_all_at(&bytes, (at * PIECE) as u64)).await;
            if !matches!(wrote, Ok(Ok(()))) {
                return Some(Ended::Broken("the disk is full".into()));
            }
            {
                let mut g = lock(&c.got);
                g.pieces[at..at + n].fill(true);
            }
            c.tell();
        }
        let (part, whole, hash) = (c.part.clone(), c.whole.clone(), c.hash.clone());
        let good = tokio::task::spawn_blocking(move || {
            // Readers keep the file they have open.
            let good = hash_file(&part).is_ok_and(|h| h == hash);
            if good { std::fs::rename(part, whole) } else { std::fs::remove_file(part) }.map(|()| good)
        });
        Some(if matches!(good.await, Ok(Ok(true))) { Ended::Whole } else { Ended::Damaged })
    }

    async fn piece(&self, hash: &str, at: u64, len: usize) -> Result<Vec<u8>, Ended> {
        match tokio::time::timeout(SILENCE, self.lib.sync.read_file(hash, at, len)).await {
            Err(_) => Err(Ended::Broken("your account doesn't answer".into())),
            Ok(Ok(bytes)) => Ok(bytes),
            Ok(Err(aza_sync::Error::NoFile)) => {
                // Lost there, whoever has it sends it again once this is noted; never given, that says nothing.
                let _ = self.lib.sync.unload(hash).await;
                // No updated device has given it to the account yet.
                let old = self.old.read().unwrap_or_else(|e| e.into_inner()).clone();
                let Some(old) = old else { return Err(Ended::Absent) };
                // An answer that isn't one says the node is gone, not that there's no way to it.
                old.read(hash, at, len).await.map_err(|e| if e.downcast_ref::<reqwest::Error>().is_some_and(|e| !e.is_status()) { Ended::Broken("no connection".into()) } else { Ended::Absent })
            }
            Ok(Err(e)) => Err(Ended::Broken(e.to_string())),
        }
    }
}

/// A song on its way: into a file that has its full length from the start, piece by piece.
struct Coming {
    hash: String,
    part: PathBuf,
    whole: PathBuf,
    size: u64,
    got: Mutex<Got>,
    moved: Condvar,
    more: tokio::sync::Notify,
}

#[derive(Default)]
struct Got {
    pieces: Vec<bool>,
    /// The piece read next.
    want: usize,
    holds: usize,
    running: bool,
    ended: Option<Ended>,
}

#[derive(Clone)]
enum Ended {
    Whole,
    /// Why there's no way to the rest. Holding it again tries again.
    Broken(String),
    /// The device that has it hasn't given it to anyone.
    Absent,
    Damaged,
}

const ABSENT: &str = "the device that has this song hasn't sent it yet";

impl Coming {
    fn tell(&self) {
        self.moved.notify_all();
        self.more.notify_waiters();
    }
}

/// While one of these is there, the song goes on arriving.
struct Hold(Arc<Coming>);

impl Hold {
    fn on(c: &Arc<Coming>) -> Hold {
        lock(&c.got).holds += 1;
        Hold(c.clone())
    }
}

impl Drop for Hold {
    fn drop(&mut self) {
        lock(&self.0.got).holds -= 1;
    }
}

struct Reader {
    file: File,
    at: u64,
    hold: Hold,
}

impl Read for Reader {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        let c = &self.hold.0;
        if self.at >= c.size {
            return Ok(0);
        }
        let i = self.at as usize / PIECE;
        let mut g = lock(&c.got);
        g.want = i;
        while !g.pieces[i] {
            match &g.ended {
                Some(Ended::Broken(why)) => return Err(io::Error::other(Unreachable(why.clone()))),
                Some(Ended::Absent) => return Err(io::Error::new(io::ErrorKind::NotFound, ABSENT)),
                Some(_) => return Err(io::Error::other("the song arrived damaged")),
                None => {}
            }
            let (next, late) = c.moved.wait_timeout(g, SILENCE * 2).unwrap_or_else(|e| e.into_inner());
            g = next;
            if late.timed_out() {
                return Err(io::ErrorKind::TimedOut.into());
            }
        }
        drop(g);
        let n = buf.len().min(((i + 1) * PIECE) - self.at as usize);
        let n = self.file.read_at(&mut buf[..n], self.at)?;
        self.at += n as u64;
        Ok(n)
    }
}

impl Seek for Reader {
    fn seek(&mut self, to: SeekFrom) -> io::Result<u64> {
        let at = match to {
            SeekFrom::Start(n) => Some(n),
            SeekFrom::End(n) => self.hold.0.size.checked_add_signed(n),
            SeekFrom::Current(n) => self.at.checked_add_signed(n),
        };
        self.at = at.ok_or(io::ErrorKind::InvalidInput)?;
        Ok(self.at)
    }
}

impl MediaSource for Reader {
    fn is_seekable(&self) -> bool {
        true
    }
    fn byte_len(&self) -> Option<u64> {
        Some(self.hold.0.size)
    }
}
