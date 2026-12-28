// A song seen whole: how loud it is from its start to its end, and how deep and how high. Eight parts of it are decoded at the same
// time, so that a song of four minutes is there within a few frames of the screen. Kept in the cache, in three kilobytes.
#include "core.h"

#include <math.h>
#include <stdlib.h>

enum {
  KNOWN = 32,        // those lately asked about
  PARTS = 8,
  AGAIN_MS = 2048,   // one that isn't here yet is looked for again after that
  LONGEST = 3600000, // ms: nobody looks at more than an hour as a line
};

typedef struct {
  StreamId id;
  const StreamShape *shape;  // held, or NULL
  uint64_t asked;            // in ticks
  bool looking;
  bool never;                // it can't be listened to
} Known;

struct StreamShapes {
  pthread_mutex_t lock;
  AZA_LIST(Known) songs;     // the last asked about last
  _Atomic uint64_t generation;
};

StreamShapes *stream_shapes_new(void) {
  StreamShapes *shapes = AZA_NEW(StreamShapes);
  pthread_mutex_init(&shapes->lock, NULL);
  return shapes;
}

void stream_shapes_free(StreamShapes *shapes) {
  for (size_t i = 0; i < shapes->songs.count; i++) aza_snap_drop(shapes->songs.items[i].shape);
  free(shapes->songs.items);
  pthread_mutex_destroy(&shapes->lock);
  free(shapes);
}

uint64_t stream_shapes_generation(const StreamShapes *shapes) {
  return atomic_load(&shapes->generation);
}

// ---- listening --------------------------------------------------------------------------------------

typedef struct { double all, deep, high; } Power;

typedef struct {
  StreamCore *core;
  const StreamTrack *track;
  AzaCancel *cancel;
  uint32_t from, to;         // steps
  Power *power;              // of all steps
  uint32_t *frames;
  bool good;
} Part;

static void listen(void *context) {
  Part *part = context;
  StreamOpened opened = {.gain = stream_gain_none};
  AzaError error = {0};
  if (!stream_open_song(part->core, part->track, &opened, part->cancel, &error)) return;
  StreamDecoder *decoder = stream_decoder_open(opened.bytes, opened.extension, &error);
  if (!decoder) return;
  double per_step = (double)part->track->duration_ms / (double)(STREAM_SHAPE * 1000) * stream_decoder_rate(decoder);
  uint64_t frame = (uint64_t)(part->from * per_step), end = (uint64_t)(part->to * per_step);
  uint32_t channels = stream_decoder_channels(decoder);
  float rate = (float)stream_decoder_rate(decoder), low = 1 - expf(-2 * (float)M_PI * 180 / rate * 2), high = 1 - expf(-2 * (float)M_PI * 3500 / rate * 2);
  float deep = 0, mid = 0;
  bool good = frame == 0 || stream_decoder_seek_frame(decoder, frame, &error);
  size_t count = 0;
  const float *samples;
  while (good && frame < end && !aza_cancelled(part->cancel) && (samples = stream_decoder_next(decoder, &count, &error))) {
    // Every other frame is enough to know how loud it is.
    for (size_t i = frame & 1; i < count;) {
      uint32_t step = (uint32_t)((double)(frame + i) / per_step);
      if (step >= part->to) break;
      if (step < part->from) step = part->from;               // rounding: the step before is somebody else's
      uint64_t until = (uint64_t)((step + 1) * per_step);
      size_t stop = until - frame < count ? (size_t)(until - frame) : count;
      if (stop <= i) stop = i + 1;
      float all = 0, d = 0, h = 0;
      uint32_t n = 0;
      for (; i < stop; i += 2, n++) {
        float x = channels > 1 ? (samples[i * channels] + samples[i * channels + 1]) * 0.5f : samples[i * channels];
        deep += (x - deep) * low;
        mid += (x - mid) * high;
        all += x * x;
        d += deep * deep;
        h += (x - mid) * (x - mid);
      }
      part->power[step].all += (double)all;
      part->power[step].deep += (double)d;
      part->power[step].high += (double)h;
      part->frames[step] += n;
    }
    frame += count;
  }
  part->good = good && (error.problem == AZA_OK) && !aza_cancelled(part->cancel);
  stream_decoder_close(decoder);
}

static uint8_t byte(double x) { return (uint8_t)lround(fmax(0, fmin(1, x)) * 255); }

static bool hear_all(StreamCore *core, const StreamTrack *track, AzaCancel *cancel, StreamShape *shape) {
  static const size_t SIZE = STREAM_SHAPE;
  Power *power = AZA_ARRAY(Power, SIZE);
  uint32_t *frames = AZA_ARRAY(uint32_t, SIZE);
  Part parts[PARTS];
  AzaWork work[PARTS];
  void *contexts[PARTS];
  for (uint32_t i = 0; i < PARTS; i++) {
    parts[i] = (Part){.core = core, .track = track, .cancel = cancel, .from = i * STREAM_SHAPE / PARTS, .to = (i + 1) * STREAM_SHAPE / PARTS, .power = power, .frames = frames};
    work[i] = listen;
    contexts[i] = &parts[i];
  }
  aza_together(core->pool, work, contexts, PARTS);
  bool good = true;
  double most = 0;
  for (size_t i = 0; i < PARTS; i++) good = good && parts[i].good;
  for (size_t i = 0; i < SIZE; i++) {
    if (frames[i]) power[i].all /= frames[i], power[i].deep /= frames[i], power[i].high /= frames[i];
    most = fmax(most, power[i].all);
  }
  for (size_t i = 0; good && i < SIZE; i++) {
    double all = power[i].all;
    // Its loudest is 1, and 36 dB below that is nothing.
    shape->loud[i] = most > 1e-9 ? byte(pow(fmax(0, 1 + 10 * log10(all / most + 1e-12) / 36), 1.6)) : 0;
    shape->deep[i] = all > 1e-9 ? byte(sqrt(power[i].deep / all)) : 0;
    shape->high[i] = all > 1e-9 ? byte(sqrt(power[i].high / all) * 1.6) : 0;
  }
  free(power);
  free(frames);
  return good;
}

// ---- kept -------------------------------------------------------------------------------------------

// By its text, and how long it is: a file that was changed is another song.
static void name_of(StreamCore *core, const StreamTrack *track, AzaBuf *path) {
  uint64_t h = 0xcbf29ce484222325;
  for (const char *t = stream_text(track->id); *t; t++) h = (h ^ (uint8_t)*t) * 0x100000001b3;
  aza_add_format(path, "%s/shapes/%016llx-%x.shape", core->config.cache, h, track->duration_ms);
}

static Known *known_of(StreamShapes *shapes, StreamId id) {
  for (size_t i = shapes->songs.count; i-- > 0;) {
    if (shapes->songs.items[i].id == id) return &shapes->songs.items[i];
  }
  return NULL;
}

static bool look(StreamAsk *ask, AzaError *error) {
  (void)error;
  StreamCore *core = ask->core;
  StreamShapes *shapes = core->shapes;
  const StreamTrack *track = STREAM_WITH(StreamTrack, ask);
  AzaBuf path = {0}, kept = {0};
  name_of(core, track, &path);
  StreamShape *shape = NULL;
  bool never = false;
  if (aza_read_file(&kept, path.at, NULL) && kept.length == sizeof *shape) {
    shape = aza_snap_new(sizeof *shape, NULL);
    memcpy(shape, kept.at, sizeof *shape);
  } else if (stream_song_is_here(core, track)) {
    shape = aza_snap_new(sizeof *shape, NULL);
    if (hear_all(core, track, ask->cancel, shape)) {
      AzaBuf folder = {0};
      aza_add_format(&folder, "%s/shapes", core->config.cache);
      if (aza_make_folders(folder.at, NULL)) aza_write_file(path.at, (AzaStr){(const char *)shape, sizeof *shape}, NULL);
      stream_trim(folder.at, 1 << 24);
      aza_free(&folder);
    } else {
      never = !aza_cancelled(ask->cancel);
      aza_snap_drop(shape);
      shape = NULL;
    }
  }
  aza_free(&kept);
  aza_free(&path);
  pthread_mutex_lock(&shapes->lock);
  Known *known = known_of(shapes, track->id);
  if (known) known->looking = false, known->never = never;
  const StreamShape *before = shape;
  if (known && shape) before = known->shape, known->shape = shape;
  pthread_mutex_unlock(&shapes->lock);
  aza_snap_drop(before);
  if (!shape) return true;
  atomic_fetch_add(&shapes->generation, 1);
  stream_tell(core, STREAM_SHAPES);
  return true;
}

const StreamShape *stream_shape(StreamCore *core, const StreamTrack *track) {
  if (!track->duration_ms || track->duration_ms > LONGEST) return NULL;
  StreamShapes *shapes = core->shapes;
  uint64_t now = aza_ticks_ms();
  pthread_mutex_lock(&shapes->lock);
  Known *known = known_of(shapes, track->id);
  if (!known) {
    for (size_t i = 0; i < shapes->songs.count && shapes->songs.count >= KNOWN; i++) {
      if (shapes->songs.items[i].looking) continue;
      aza_snap_drop(shapes->songs.items[i].shape);
      shapes->songs.count--;
      memmove(shapes->songs.items + i, shapes->songs.items + i + 1, (shapes->songs.count - i) * sizeof *shapes->songs.items);
      break;
    }
    AZA_PUSH(&shapes->songs, ((Known){.id = track->id}));
    known = &shapes->songs.items[shapes->songs.count - 1];
  }
  bool start = !known->shape && !known->looking && !known->never && (!known->asked || now - known->asked >= AGAIN_MS);
  if (start) known->looking = true, known->asked = now;
  const StreamShape *shape = aza_snap_hold(known->shape);
  pthread_mutex_unlock(&shapes->lock);
  if (start) {
    StreamAsk *ask = stream_ask_new(core, NULL, NULL, sizeof(StreamTrack));
    *STREAM_WITH(StreamTrack, ask) = stream_put_track(&ask->arena, track);
    ask->quiet = true;
    stream_ask_go(ask, look);
  }
  return shape;
}
