// A device on this core and one on the Rust core, signed in to one account at a real aza node: what each does, the other
// shows. devices.sh runs it; without the programs it needs it passes over all of it.
#include "core/fake.c"
//
#include "core/device.c"

#include "account/testing.h"

#define APP "stream.aza.network"

static AzaWorld world;
static AzaBuf heard;

static void sign_in(Device *d) {
  AzaClient *client = aza_world_client(&world, 0, APP);
  FINE(d, stream_connect(d->core, client, got_it, &got));
  aza_client_drop(client);
}

static AzaWorld new_rust(const char *music) {
  static int clients;
  AzaWorld device = {0};
  CHECK(aza_world_ask(&world, &heard, "client 0 " APP));
  CHECK(aza_world_ask(&world, &heard, "save %d", clients++));
  char folder[] = "/tmp/stream-rust-XXXXXX";
  mkdtemp(folder);
  strlcpy(device.folder, folder, sizeof device.folder);
  char *program = getenv("DEVICE_ORACLE");
  char *words[] = {program, folder, heard.at, (char *)music, NULL};
  int in[2], out[2];
  CHECK(pipe(in) == 0 && pipe(out) == 0);
  posix_spawn_file_actions_t files;
  posix_spawn_file_actions_init(&files);
  posix_spawn_file_actions_adddup2(&files, in[0], 0);
  posix_spawn_file_actions_adddup2(&files, out[1], 1);
  posix_spawn_file_actions_addinherit_np(&files, 2);
  posix_spawnattr_t how;
  posix_spawnattr_init(&how);
  posix_spawnattr_setflags(&how, POSIX_SPAWN_CLOEXEC_DEFAULT);
  extern char **environ;
  CHECK(posix_spawn(&device.process, program, &files, &how, words, environ) == 0);
  posix_spawn_file_actions_destroy(&files);
  posix_spawnattr_destroy(&how);
  close(in[0]);
  close(out[1]);
  device.to = fdopen(in[1], "w");
  device.from = fdopen(out[0], "r");
  return device;
}

// Asks the Rust device until it answers so, while this one goes on.
static void rust_says(Device *d, AzaWorld *rust, const char *asked, const char *want) {
  for (uint64_t end = aza_ticks_ms() + 16384; aza_ticks_ms() < end;) {
    aza_world_ask(rust, &heard, "%s", asked);
    if (strcmp(heard.at, want) == 0) break;
    pump(d);
    aza_sleep(NULL, 32);
  }
  CHECK_STR(aza_all(&heard), want);
}

#define TELL(rust, ...) CHECK(aza_world_ask(rust, &heard, __VA_ARGS__))
#define ALL "Dew|Kettle|Last Exit|Loose Song|Neon Lights|Overpass|Sunrise|Tunnel"

static StreamId playlist(Device *d, const char *name) {
  return item_named(d, STREAM_PLAYLISTS, name).id;
}

static bool all_sent(Device *d, void *context) {
  (void)context;
  return is_sent(d);
}

static void this_ones_library_on_a_rust_phone(void) {
  Device *mac = device_mac();
  sign_in(mac);
  AzaWorld phone = new_rust(NULL);
  rust_says(mac, &phone, "songs", ALL);
  // A playlist, a pin and a switch go one way, and what the other does to them comes back.
  StreamList some = these(mac, "Tunnel|Dew");
  FINE(mac, stream_create_playlist(mac->core, "Mine", 0, &some, got_it, &got));
  rust_says(mac, &phone, "in\tMine", "Tunnel|Dew");
  TELL(&phone, "add\tMine\tKettle");
  TELL(&phone, "pin\tMine");
  TELL(&phone, "scrobbling\toff");
  SONGS(mac, stream_songs_of(playlist(mac, "Mine")), "Tunnel|Dew|Kettle");
  PINS(mac, "Mine");
  TELL(&phone, "make\tTheirs\tSunrise|Overpass");
  SHELF(mac, STREAM_PLAYLISTS, "Theirs|Mine");
  StreamId key = row_key(mac, stream_songs_of(playlist(mac, "Mine")), 0);
  stream_remove_songs(mac->core, playlist(mac, "Mine"), &key, 1);
  rust_says(mac, &phone, "in\tMine", "Dew|Kettle");
  rust_says(mac, &phone, "scrobbles", "false");
  stream_delete_playlist(mac->core, playlist(mac, "Theirs"));
  rust_says(mac, &phone, "playlists", "Mine");
  // The songs themselves, through the node.
  CHECK(until(mac, 32, "the files to be sent", all_sent, NULL));
  TELL(&phone, "download");
  rust_says(mac, &phone, "downloaded", "8");
  fclose(phone.to);
  waitpid(phone.process, NULL, 0);
  aza_remove_tree(phone.folder);
  device_free(mac);
}

static void a_rust_macs_library_on_this_phone(void) {
  char music[1024];
  CHECK(realpath("../tests/library/Music", music) != NULL);
  AzaWorld mac = new_rust(music);
  Device *phone = device_phone();
  sign_in(phone);
  SONGS(phone, (StreamList){.kind = STREAM_UPLOADS}, ALL);
  // What the first pair left in the account is there too.
  SONGS(phone, stream_songs_of(playlist(phone, "Mine")), "Dew|Kettle");
  PINS(phone, "Mine");
  rust_says(phone, &mac, "sent", "true");
  // Heard from the node, to its last frame, and in the other's history.
  Ear ear = ear_on(phone, 44100);
  play(phone, these(phone, "Tunnel"), 0);
  ear_hear_out(&ear);
  CHECK_INT(ear.count, 6 * 44100);
  CHECK_STR(aza_str(said(phone, 0)), "");
  ear_free(&ear);
  rust_says(phone, &mac, "plays", "Tunnel");
  fclose(mac.to);
  waitpid(mac.process, NULL, 0);
  aza_remove_tree(mac.folder);
  device_free(phone);
}

int main(void) {
  if (!getenv("DEVICE_ORACLE") || !aza_world_start(&world)) {
    printf("0 checks, passed over: devices.sh runs it\n");
    return 0;
  }
  CHECK(aza_world_ask(&world, &heard, "node "));
  CHECK(aza_world_ask(&world, &heard, "person %s", heard.at));
  RUN(this_ones_library_on_a_rust_phone);
  RUN(a_rust_macs_library_on_this_phone);
  aza_world_end(&world);
  aza_free(&heard);
  return DONE();
}
