// The settings, as rows for aza's menu. Each page is made again whenever something in it may have changed.
#include "app.h"

static UiMe me;
static char me_name[128], me_handle[128], me_id[128];
static char client[256], key[256], secret[256], name[256], link[1024];
static StreamId renaming;
static bool with_songs, naming;
static StreamList songs_for;
static uint32_t copies;                                       // where else the new playlist is to be kept: bits, 1 << StreamSource
static AzRow rows[256];
static int count;
static bool dirty = true;
static char open_pages[8][64];
static int open_n;

void ui_me(UiMe m) {
  bool other = m.picture_version != me.picture_version || m.picture != me.picture;
  me = m;
  snprintf(me_name, sizeof me_name, "%s", m.name ? m.name : "");
  snprintf(me_handle, sizeof me_handle, "%s%s", m.handle && *m.handle ? "@" : "", m.handle ? m.handle : "");
  snprintf(me_id, sizeof me_id, "%s", m.id ? m.id : "");
  if (other) cover_again("me");
  dirty = true;
}

// ---- rows

static AzRow *row(AzRowKind kind, const char *id, const char *title) {
  AzRow *r = rows + (count < 256 ? count++ : 255);
  *r = (AzRow){.kind = kind, .id = id, .title = title, .value = "", .detail = "", .art = ""};
  return r;
}
static void gap(void) { row(AZ_ROW_HEAD, "", ""); }
static void action(const char *id, const char *title, bool red) { row(AZ_ROW_ACTION, id, title)->red = red; }
static void value(const char *title, const char *v) { row(AZ_ROW_VALUE, title, title)->value = v; }
static void toggle(const char *id, const char *title, bool now, AzIcon icon) {
  AzRow *r = row(AZ_ROW_TOGGLE, id, title);
  r->on = now;
  r->icon = icon;
}
static void page(const char *id, const char *title, const char *v, AzIcon icon) {
  AzRow *r = row(AZ_ROW_PAGE, id, title);
  r->value = v ? v : "";
  r->icon = icon;
}
static AzRow *field(const char *id, const char *title, const char *v, bool hidden) {
  AzRow *r = row(hidden ? AZ_ROW_SECRET : AZ_ROW_TEXT, id, title);
  r->value = v;
  return r;
}
static void sure(const char *id, const char *title, bool can) { row(AZ_ROW_ACTION, id, title)->off = !can; }

static void size_text(char out[32], uint64_t bytes) {
  double b = (double)bytes;
  if (b >= 1e9) snprintf(out, 32, "%.1f GB", b / 1e9);
  else snprintf(out, 32, "%.0f MB", b / 1e6);
}
static const char *last_part(const char *path) {
  const char *s = path ? strrchr(path, '/') : NULL;
  return s ? s + 1 : path ? path : "";
}

static void first_page(const StreamAccount *a, const StreamPreferences *p, const StreamFiles *f, const StreamFolders *d) {
  static char sent[80], used[80], n[16];
  char x[32], y[32];
  AzRow *who = row(AZ_ROW_PROFILE, "account", me.signed_in && *me_name ? me_name : me.asking ? "Signing in" : "Sign in with aza");
  who->value = me.signed_in ? me_handle : "Your library on every device";
  who->art = me.picture ? "me" : "";
  gap();
  page("Spotify", "Spotify", p->services_off & 1 << STREAM_SPOTIFY ? "Off" : a->spotify_web ? a->spotify_user : "", AZ_SPOTIFY);
  page("SoundCloud", "SoundCloud", p->services_off & 1 << STREAM_SOUNDCLOUD ? "Off" : a->soundcloud_user, AZ_SOUNDCLOUD);
  page("Last.fm", "Last.fm", a->lastfm_user, AZ_LASTFM);
  gap();
  toggle("loudness", "Normalise loudness", p->normalization, AZ_LOUD);
  toggle("autoplay", "Autoplay similar songs", p->autoplay, AZ_REPEAT);
  toggle("mixing", "Mix songs together", p->mixing, AZ_MIX);
  toggle("colours", "Moving colours", preference_on(on.wide ? "visualizerMac" : "visualizer", !on.wide), AZ_WAVE);
  gap();
  if (on.wide && d) {
    snprintf(n, sizeof n, "%u", d->music_count);
    page("Music folders", "Music folders", d->music_count ? n : "", AZ_FOLDER);
    page("Downloads", "Downloads", last_part(d->downloads), AZ_SAVE);
  }
  page("name", "New playlist", "", AZ_PLUS);
  page("import", "Import playlist", "", AZ_LINK);
  if (!f || (!f->used && !f->songs && !f->to_send && !f->problem && !f->full)) return;
  gap();
  if (f->to_send && !f->full) {
    size_text(x, f->used);
    size_text(y, f->used + f->bytes_to_send);
    snprintf(sent, sizeof sent, "%s of %s", x, y);
    AzRow *r = row(AZ_ROW_PROGRESS, "sending", "Uploading");
    r->value = sent;
    r->progress = (float)((double)f->used / (double)(f->used + f->bytes_to_send));
  }
  if (f->used || f->songs) {
    size_text(x, f->used);
    if (f->songs) snprintf(used, sizeof used, "%u %s · %s", f->songs, f->songs == 1 ? "song" : "songs", x);
    else snprintf(used, sizeof used, "%s", x);
    value(f->songs ? "Your files" : "Account storage", used);
  }
  if (f->problem) value("Sync", f->problem);
  else if (f->full) value("Sync", "Account full");
  else if (f->scanning) {
    static char seen[48];
    snprintf(seen, sizeof seen, "%u of %u", f->scanned, f->to_scan);
    value("Reading your folders", seen);
  }
  if (f->lost_count) {
    static char lost[512];
    snprintf(lost, sizeof lost, "%u %s", f->lost_count, f->lost_count == 1 ? "song wasn’t sent, its file is gone: " : "songs weren’t sent, their files are gone: ");
    for (uint32_t i = 0; i < f->lost_count && i < 8; i++) snprintf(lost + strlen(lost), sizeof lost - strlen(lost), "%s%s", i ? ", " : "", f->lost[i]);
    row(AZ_ROW_NOTE, "", lost);
  }
}

static void spotify_page(const StreamAccount *a, const StreamPreferences *p) {
  bool signing = a->sign_in == STREAM_SIGN_IN_APPROVING || a->sign_in == STREAM_SIGN_IN_CONNECTING;
  gap();
  if (a->spotify_web) {
    toggle("spotify", "Use Spotify", !(p->services_off & 1 << STREAM_SPOTIFY), 0);
    value("Account", a->spotify_user ? a->spotify_user : "");
    if (a->spotify_premium || a->spotify_free) value("Plan", a->spotify_premium ? "Premium" : "Free");
    value("Playback", a->spotify_playback ? "Connected" : a->spotify_free ? "Needs Premium" : "Not connected");
  } else field("client", "Client ID", client, false)->off = signing;
  gap();
  if (signing) {
    row(AZ_ROW_VALUE, "signing", a->sign_in == STREAM_SIGN_IN_CONNECTING ? "Connecting" : a->sign_in_step == 2 ? "Approve playback" : "Approve your library")->busy = true;
    action("spotify.cancel", "Cancel", false);
  } else if (!a->spotify_web || !a->spotify_playback) sure("spotify.signin", a->spotify_web ? "Connect playback" : "Sign in", a->spotify_web || *client);
  else action("spotify.refresh", "Refresh library", false);
  if (a->sign_in == STREAM_SIGN_IN_FAILED && a->sign_in_problem) row(AZ_ROW_NOTE, "", a->sign_in_problem);
  if (a->spotify_web && !signing) {
    gap();
    action("spotify.signout", "Sign out", true);
  }
}

static void kept_on(const StreamAccount *a) {
  gap();
  toggle("copy.spotify", "Also keep on Spotify", a->spotify_web && copies >> STREAM_SPOTIFY & 1, 0);
  rows[count - 1].off = !a->spotify_web;
  toggle("copy.soundcloud", "Also keep on SoundCloud", a->soundcloud_user && copies >> STREAM_SOUNDCLOUD & 1, 0);
  rows[count - 1].off = !a->soundcloud_user;
}

static void make(const char *p) {
  const StreamAccount *a = stream_account(core);
  const StreamPreferences *prefs = stream_preferences(core);
  const StreamFiles *files = stream_files(core);
  const StreamFolders *folders = stream_folders(core);
  static StreamAccount no_account;
  static StreamPreferences no_preferences;
  const StreamAccount *acc = a ? a : &no_account;
  const StreamPreferences *pr = prefs ? prefs : &no_preferences;
  static char paths[128][512], ids[128][520];
  const char *home = getenv("HOME");
  count = 0;
  if (!*p) first_page(acc, pr, files, folders);
  else if (!strcmp(p, "account")) {
    gap();
    if (me.signed_in) {
      value("Name", me_name);
      value("Handle", me_handle);
      if (*me_id) value("ID", me_id);
      gap();
      action("signout", "Sign out", true);
    } else {
      action("signin", "Sign in with aza", false);
      rows[count - 1].busy = me.asking;
    }
  } else if (!strcmp(p, "Spotify")) spotify_page(acc, pr);
  else if (!strcmp(p, "SoundCloud")) {
    gap();
    toggle("soundcloud", "Use SoundCloud", !(pr->services_off & 1 << STREAM_SOUNDCLOUD), 0);
    if (acc->soundcloud_user) value("Account", acc->soundcloud_user);
    gap();
    if (acc->soundcloud_user) action("soundcloud.signout", "Sign out", true);
    else action("soundcloud.signin", "Sign in", false);
  } else if (!strcmp(p, "Last.fm")) {
    gap();
    if (acc->lastfm_user) {
      toggle("scrobble", "Scrobble", pr->scrobbling, 0);
      value("Account", acc->lastfm_user);
      gap();
      action("lastfm.signout", "Sign out", true);
    } else {
      if (!acc->lastfm_key) {
        field("key", "API key", key, false);
        field("secret", "Shared secret", secret, true);
        gap();
      }
      sure("lastfm.signin", "Sign in", acc->lastfm_key || (*key && *secret));
    }
  } else if (!strcmp(p, "Music folders") && folders) {
    gap();
    for (uint32_t i = 0; i < folders->music_count && i < 128; i++) {
      const char *path = folders->music[i];
      size_t n = home ? strlen(home) : 0;
      if (n && !strncmp(path, home, n)) snprintf(paths[i], sizeof *paths, "~%s", path + n);
      else snprintf(paths[i], sizeof *paths, "%s", path);
      snprintf(ids[i], sizeof *ids, "folder %u", i);
      action(ids[i], paths[i], true);
    }
    gap();
    action("folders.add", "Add folder", false);
  } else if (!strcmp(p, "Downloads") && folders) {
    gap();
    value("Folder", last_part(folders->downloads));
    action("downloads.move", "Change folder", false);
    action("downloads.show", "Show in Finder", false);
  } else if (!strcmp(p, "name")) {
    gap();
    field("name", "Name", name, false);
    if (!renaming) kept_on(acc);
    gap();
    sure("name.done", renaming ? "Rename" : "Create", *name);
  } else if (!strcmp(p, "import")) {
    gap();
    field("link", "Link", link, false);
    kept_on(acc);
    gap();
    sure("bring", "Import", *link);
  }
  az_menu_rows(p, rows, count);
  stream_release(a);
  stream_release(prefs);
  stream_release(files);
  stream_release(folders);
}

static void did(const char *page, const char *row, bool on_, const char *text);
static void opened(const char *p) {
  for (int i = 0; i < open_n; i++)
    if (!strcmp(open_pages[i], p)) {
      make(p);
      return;
    }
  if (open_n == 8) {
    memmove(open_pages, open_pages + 1, sizeof open_pages - sizeof *open_pages);
    open_n--;
  }
  snprintf(open_pages[open_n++], sizeof *open_pages, "%s", p);
  if (!strcmp(p, "import") && !*link) host.wish(UI_LINK, NULL);   // one just copied is most likely the one
  if (!strcmp(p, "name") && !naming) {                        // from the menu: a new one, with nothing in it
    renaming = 0;
    with_songs = false;
    *name = 0;
  }
  naming = false;
  if (!strcmp(p, "Spotify") && !*client) {
    const StreamAccount *a = stream_account(core);
    if (a && a->spotify_client_id) snprintf(client, sizeof client, "%s", a->spotify_client_id);
    stream_release(a);
  }
  make(p);
}

// ---- what is done in them

static void use(StreamSource s, bool now) {
  const StreamPreferences *p = stream_preferences(core);
  if (!p) return;
  StreamPreferences q = *p;
  q.services_off = now ? q.services_off & ~(1u << s) : q.services_off | 1u << s;
  stream_set_preferences(core, &q);
  stream_release(p);
}
static void made(void *context, const StreamAnswer *a) {
  (void)context;
  if (a->error) say(a->message);
  else if (a->item) open_thing(a->item);
}

static void did(const char *p, const char *id, bool now, const char *text) {
  (void)p;
  (void)text;
  const StreamPreferences *before = stream_preferences(core);
  StreamPreferences q = before ? *before : (StreamPreferences){};
#define IS(s) !strcmp(id, s)
  if (IS("loudness")) {
    q.normalization = now;
    stream_set_preferences(core, &q);
  } else if (IS("mixing")) {
    q.mixing = now;
    stream_set_preferences(core, &q);
  } else if (IS("autoplay")) {
    q.autoplay = now;
    stream_set_preferences(core, &q);
  } else if (IS("colours")) stream_set_app_preference(core, on.wide ? "visualizerMac" : "visualizer", now ? "true" : "false");
  else if (IS("copy.spotify") || IS("copy.soundcloud")) {
    uint32_t bit = 1u << (IS("copy.spotify") ? STREAM_SPOTIFY : STREAM_SOUNDCLOUD);
    copies = now ? copies | bit : copies & ~bit;
  } else if (IS("scrobble")) {
    q.scrobbling = now;
    stream_set_preferences(core, &q);
  } else if (IS("signin")) host.wish(UI_SIGN_IN, NULL);
  else if (IS("signout")) {
    host.wish(UI_SIGN_OUT, NULL);
    az_menu_close();
  } else if (IS("spotify")) use(STREAM_SPOTIFY, now);
  else if (IS("soundcloud")) use(STREAM_SOUNDCLOUD, now);
  else if (IS("spotify.signin")) {
    if (*client) stream_set_spotify_client(core, client);
    stream_spotify_sign_in(core, answered, NULL);
  } else if (IS("spotify.cancel")) stream_spotify_cancel(core);
  else if (IS("spotify.refresh")) stream_refresh_library(core, true, answered, NULL);
  else if (IS("spotify.signout")) stream_spotify_sign_out(core);
  else if (IS("soundcloud.signin")) host.wish(UI_SOUNDCLOUD, NULL);
  else if (IS("soundcloud.signout")) stream_soundcloud_sign_out(core);
  else if (IS("lastfm.signin")) {
    if (*key) stream_set_lastfm_key(core, key, secret);
    stream_lastfm_sign_in(core, answered, NULL);
  } else if (IS("lastfm.signout")) stream_lastfm_sign_out(core);
  else if (IS("folders.add")) host.wish(UI_PICK_MUSIC, NULL);
  else if (IS("downloads.move")) host.wish(UI_PICK_DOWNLOADS, NULL);
  else if (IS("downloads.show")) {
    const StreamFolders *f = stream_folders(core);
    if (f) host.wish(UI_SHOW_FILE, f->downloads);
    stream_release(f);
  } else if (!strncmp(id, "folder ", 7)) {
    const StreamFolders *f = stream_folders(core);
    uint32_t out = (uint32_t)atoi(id + 7), n = 0;
    const char *left[128];
    for (uint32_t i = 0; f && i < f->music_count && n < 128; i++)
      if (i != out) left[n++] = f->music[i];
    stream_set_music_folders(core, left, n);
    stream_release(f);
  } else if (IS("name.done")) {
    if (renaming) stream_rename_playlist(core, renaming, name);
    else stream_create_playlist(core, name, copies, with_songs ? &songs_for : NULL, with_songs ? answered : made, NULL);
    az_menu_close();
  } else if (IS("bring")) {
    stream_import_link(core, link, copies, made, NULL);
    *link = 0;
    az_menu_close();
  }
#undef IS
  stream_release(before);
  dirty = true;
}

void settings_typed(const char *id, const char *text, bool done) {
  struct { const char *id; char *to; size_t n; } all[] = {{"client", client, sizeof client}, {"key", key, sizeof key}, {"secret", secret, sizeof secret}, {"name", name, sizeof name}, {"link", link, sizeof link}};
  for (size_t i = 0; i < sizeof all / sizeof *all; i++)
    if (!strcmp(all[i].id, id)) {
      while (*text == ' ') text++;
      snprintf(all[i].to, all[i].n, "%s", text);
    }
  if (done && az_returned && !strcmp(id, "name") && *name) return did("name", "name.done", true, "");
  if (done && az_returned && !strcmp(id, "link") && *link) return did("import", "bring", true, "");
  if (done && !strcmp(id, "client")) stream_set_spotify_client(core, client);
  dirty = true;
}

void settings_link(const char *text) {
  if (!strstr(text, "spotify") && !strstr(text, "soundcloud")) return;
  while (*text == ' ' || *text == '\n') text++;
  snprintf(link, sizeof link, "%s", text);
  link[strcspn(link, " \n\r")] = 0;
  dirty = true;
}
void settings_open(const char *p) {
  az_hand_ends();
  az_type_end();
  az_menu_open("", "Settings");
  if (p && *p) az_menu_open(p, p);
}
void name_playlist(StreamId rename, const StreamList *songs, bool import) {
  az_hand_ends();
  if (import) {
    az_menu_open("import", "Import playlist");
    return;
  }
  renaming = rename;
  with_songs = songs;
  if (songs) songs_for = *songs;
  snprintf(name, sizeof name, "%s", rename ? choices_subject() : "");
  naming = true;
  copies = 0;
  az_menu_open("name", rename ? "Rename" : "New playlist");
  az_type("name", name, false);
}

static int picture(const char *art) { return cover(art, 0).layer; }

void settings_frame(void) {
  az_menu_ask = opened;
  az_menu_accent = WHITE;
  az_menu_did = did;
  az_menu_picture = picture;
  static uint64_t was;
  uint64_t now = stream_generation(core, STREAM_ACCOUNT) + stream_generation(core, STREAM_PREFERENCES) + stream_generation(core, STREAM_FILES) + stream_generation(core, STREAM_FOLDERS);
  if (!az_menu_is_open()) {
    open_n = 0;
    return;
  }
  if (now == was && !dirty) return;
  was = now;
  dirty = false;
  for (int i = 0; i < open_n; i++) make(open_pages[i]);
}
