// What's asked, and what's answered. An ask waits until the library is open, runs on the pool (or among the edits,
// one after the other), and then waits for `stream_deliver`. One lock, held for a push or a pop.
#include "core.h"

#include <stdio.h>
#include <stdlib.h>

typedef enum { MESSAGE, OPEN_URL, SIGNED_OUT } EventKind;

typedef struct Event {
  EventKind kind;
  char *text;
} Event;

struct StreamDelivery {
  pthread_mutex_t lock;
  pthread_cond_t quiet;  // no `wake` is under way
  bool open;             // the library is
  bool closed;           // nothing is told any more
  AzaError failed;       // why the library isn't
  uint64_t tickets;
  StreamAsk *live;       // all there are that somebody waits for
  StreamAsk *waiting;    // for the library, the first asked first
  StreamAsk *lanes[STREAM_LANES];  // the same, for those before them
  bool busy[STREAM_LANES];
  uint32_t topics;
  bool woken;
  uint32_t waking;
  struct {
    StreamAsk *first;    // answered
    AZA_LIST(Event) events;
  } out;
};

StreamDelivery *stream_delivery_new(void) {
  StreamDelivery *made = AZA_NEW(StreamDelivery);
  pthread_mutex_init(&made->lock, NULL);
  pthread_cond_init(&made->quiet, NULL);
  return made;
}

// ---- errors ---------------------------------------------------------------------------------------

enum { NOT_SIGNED_IN = -1, OTHER_ACCOUNT = -2 };  // `status` of an AZA_FAILED

bool stream_fail_signed_out(AzaError *error) {
  return aza_failed_with(error, (AzaError){.problem = AZA_FAILED, .status = NOT_SIGNED_IN, .message = "Not signed in to Spotify"});
}

bool stream_is_signed_out(const AzaError *error) {
  return error->problem == AZA_FAILED && error->status == NOT_SIGNED_IN;
}

bool stream_fail_other_account(AzaError *error) {
  return aza_failed_with(error, (AzaError){.problem = AZA_FAILED, .status = OTHER_ACCOUNT, .message = "Another account"});
}

bool stream_fail_not_found(AzaError *error) {
  return aza_fail(error, AZA_MISSING, "Not found");
}

StreamError stream_answer_of(AzaError *error) {
  if (stream_is_signed_out(error)) return STREAM_NOT_SIGNED_IN;
  if (error->problem == AZA_FAILED && error->status == OTHER_ACCOUNT) return STREAM_OTHER_ACCOUNT;
  // What the network says of it is for the log, with its addresses.
  if (error->problem == AZA_NO_NETWORK) snprintf(error->message, sizeof error->message, "No connection");
  return stream_error_of(error);
}

// ---- waking the app -------------------------------------------------------------------------------

// With the lock held; lets go of it. The app is woken once until it asks what there is.
static void unlock_and_wake(StreamCore *core) {
  StreamDelivery *d = core->delivery;
  bool wake = !d->closed && !d->woken && core->listener.wake;
  d->woken = true;
  d->waking += wake;
  pthread_mutex_unlock(&d->lock);
  if (!wake) return;
  core->listener.wake(core->listener.context);
  pthread_mutex_lock(&d->lock);
  if (--d->waking == 0) pthread_cond_broadcast(&d->quiet);
  pthread_mutex_unlock(&d->lock);
}

void stream_tell(StreamCore *core, StreamTopic topic) {
  StreamDelivery *d = core->delivery;
  pthread_mutex_lock(&d->lock);
  d->topics |= 1u << topic;
  unlock_and_wake(core);
}

static void put_event(StreamCore *core, Event event) {
  StreamDelivery *d = core->delivery;
  pthread_mutex_lock(&d->lock);
  AZA_PUSH(&d->out.events, event);
  unlock_and_wake(core);
}

void stream_say(StreamCore *core, const char *format, ...) {
  AzaBuf text = {0};
  va_list args;
  va_start(args, format);
  aza_add_vformat(&text, format, args);
  va_end(args);
  put_event(core, (Event){.kind = MESSAGE, .text = text.at});
}

void stream_show_page(StreamCore *core, const char *url) {
  put_event(core, (Event){.kind = OPEN_URL, .text = aza_text(aza_str(url))});
}

void stream_tell_signed_out(StreamCore *core) {
  put_event(core, (Event){.kind = SIGNED_OUT});
}

char *stream_secret(StreamCore *core, const char *key) {
  return core->listener.secret ? core->listener.secret(core->listener.context, key) : NULL;
}

void stream_set_secret(StreamCore *core, const char *key, const char *value) {
  if (core->listener.set_secret) core->listener.set_secret(core->listener.context, key, value);
}

// ---- asks -----------------------------------------------------------------------------------------

StreamAsk *stream_ask_new(StreamCore *core, StreamDone done, void *context, size_t with) {
  StreamAsk *ask = AZA_NEW(StreamAsk);
  ask->core = core;
  ask->done = done;
  ask->context = context;
  ask->answer.message = "";
  ask->cancel = aza_cancel_new(core->life);
  ask->with = with ? aza_put(&ask->arena, with) : NULL;
  return ask;
}

static void ask_free(StreamAsk *ask) {
  aza_cancel_drop(ask->cancel);
  aza_arena_free(&ask->arena);
  free(ask);
}

static void append(StreamAsk **list, StreamAsk *ask) {
  ask->next = NULL;
  while (*list) list = &(*list)->next;
  *list = ask;
}

static void forget(StreamDelivery *d, StreamAsk *ask) {
  for (StreamAsk **at = &d->live; *at; at = &(*at)->next_live) {
    if (*at != ask) continue;
    *at = ask->next_live;
    return;
  }
}

// Its answer waits to be told; or without anybody to tell, what went wrong does.
static void finish(StreamAsk *ask, bool good, AzaError *error) {
  StreamCore *core = ask->core;
  StreamDelivery *d = core->delivery;
  if (!good) {
    ask->answer.error = stream_answer_of(error);
    ask->answer.message = aza_put_text(&ask->arena, aza_str(error->message));
    if (ask->quiet) aza_log("something asked for failed (%d, %d)", error->problem, error->status);
  }
  bool calls_off = error->problem == AZA_CANCELLED;
  if (!ask->done && !good && !ask->quiet && !calls_off) stream_say(core, "%s", ask->answer.message);
  pthread_mutex_lock(&d->lock);
  if (ask->done && !ask->gone && !d->closed) {
    append(&d->out.first, ask);
    unlock_and_wake(core);
    return;
  }
  forget(d, ask);
  pthread_mutex_unlock(&d->lock);
  ask_free(ask);
}

static void run_ask(void *context) {
  StreamAsk *ask = context;
  AzaError error = {0};
  // An edit is written though the app is closing.
  bool off = ask->lane ? ask->gone : aza_cancelled(ask->cancel);
  bool good = !off || aza_fail(&error, AZA_CANCELLED, "called off");
  if (good) good = ask->work(ask, &error);
  finish(ask, good, &error);
}

static void run_lane(StreamCore *core, StreamLane lane) {
  StreamDelivery *d = core->delivery;
  for (;;) {
    pthread_mutex_lock(&d->lock);
    StreamAsk *ask = d->lanes[lane];
    if (ask) d->lanes[lane] = ask->next;
    d->busy[lane] = ask != NULL;
    pthread_mutex_unlock(&d->lock);
    if (!ask) return;
    run_ask(ask);
  }
}

static void run_edits(void *context) {
  run_lane(context, STREAM_EDITS);
}

static void run_accounts(void *context) {
  run_lane(context, STREAM_ACCOUNTS);
}

static void start_lane(StreamCore *core, StreamLane lane) {
  AzaWork run = lane == STREAM_EDITS ? run_edits : run_accounts;
  if (!aza_run(core->pool, run, core)) run(core);
}

static void refuse(StreamAsk *ask) {
  AzaError error = {.problem = AZA_CANCELLED, .message = "closing"};
  finish(ask, false, &error);
}

static StreamTicket go(StreamAsk *ask, StreamAskWork work) {
  StreamCore *core = ask->core;
  StreamDelivery *d = core->delivery;
  ask->work = work;
  pthread_mutex_lock(&d->lock);
  StreamTicket ticket = ask->ticket = ++d->tickets;
  ask->next_live = d->live;
  d->live = ask;
  bool failed = d->failed.problem != AZA_OK;
  bool wait = !d->open && !failed;
  StreamLane lane = !wait && !failed ? (StreamLane)ask->lane : 0;
  bool start = lane && !d->busy[lane];
  AzaError why = d->failed;
  if (wait) append(&d->waiting, ask);
  if (lane) append(&d->lanes[lane], ask);
  if (start) d->busy[lane] = true;
  pthread_mutex_unlock(&d->lock);
  if (failed) finish(ask, false, &why);
  else if (start) start_lane(core, lane);
  else if (!wait && !lane && !aza_run(core->pool, run_ask, ask)) refuse(ask);
  return ticket;
}

StreamTicket stream_ask_go(StreamAsk *ask, StreamAskWork work) {
  return go(ask, work);
}

StreamTicket stream_ask_in(StreamLane lane, StreamAsk *ask, StreamAskWork work) {
  ask->lane = lane;
  return go(ask, work);
}

void stream_ask_end(StreamAsk *ask, bool good, AzaError *error) {
  finish(ask, good, error);
}

void stream_go(StreamCore *core, StreamAskWork work) {
  StreamAsk *ask = stream_ask_new(core, NULL, NULL, 0);
  ask->quiet = true;
  go(ask, work);
}

static void stop(StreamCore *core, StreamTicket ticket, bool gone) {
  StreamDelivery *d = core->delivery;
  AzaCancel *cancel = NULL;
  if (!ticket) return;
  pthread_mutex_lock(&d->lock);
  for (StreamAsk *ask = d->live; ask; ask = ask->next_live) {
    if (ask->ticket != ticket) continue;
    if (gone) ask->gone = true;
    cancel = aza_cancel_hold(ask->cancel);
    break;
  }
  pthread_mutex_unlock(&d->lock);
  aza_cancel(cancel);
  aza_cancel_drop(cancel);
}

void stream_cancel(StreamCore *core, StreamTicket ticket) {
  stop(core, ticket, true);
}

void stream_call_off(StreamCore *core, StreamTicket ticket) {
  stop(core, ticket, false);
}

// ---- opening and closing --------------------------------------------------------------------------

void stream_delivery_begin(StreamCore *core, const AzaError *error) {
  StreamDelivery *d = core->delivery;
  pthread_mutex_lock(&d->lock);
  StreamAsk *waiting = d->waiting;
  d->waiting = NULL;
  // Those in order go first in their own queue, before any asked from now on.
  StreamAsk *others = NULL;
  while (waiting) {
    StreamAsk *ask = waiting;
    waiting = ask->next;
    append(ask->lane && !error ? &d->lanes[ask->lane] : &others, ask);
  }
  bool start[STREAM_LANES] = {0};
  for (int lane = STREAM_EDITS; lane < STREAM_LANES; lane++) {
    start[lane] = d->lanes[lane] && !d->busy[lane];
    if (start[lane]) d->busy[lane] = true;
  }
  if (error) d->failed = *error;
  d->open = !error;
  pthread_mutex_unlock(&d->lock);
  for (int lane = STREAM_EDITS; lane < STREAM_LANES; lane++) {
    if (start[lane]) start_lane(core, (StreamLane)lane);
  }
  while (others) {
    StreamAsk *ask = others;
    others = ask->next;
    AzaError why = error ? *error : (AzaError){0};
    if (error) finish(ask, false, &why);
    else if (!aza_run(core->pool, run_ask, ask)) refuse(ask);
  }
}

void stream_delivery_close(StreamCore *core) {
  StreamDelivery *d = core->delivery;
  pthread_mutex_lock(&d->lock);
  d->closed = true;
  while (d->waking) pthread_cond_wait(&d->quiet, &d->lock);
  pthread_mutex_unlock(&d->lock);
}

void stream_delivery_free(StreamDelivery *d) {
  while (d->out.first) {
    StreamAsk *ask = d->out.first;
    d->out.first = ask->next;
    ask_free(ask);
  }
  for (size_t i = 0; i < d->out.events.count; i++) free(d->out.events.items[i].text);
  free(d->out.events.items);
  pthread_mutex_destroy(&d->lock);
  pthread_cond_destroy(&d->quiet);
  free(d);
}

// ---- telling the app ------------------------------------------------------------------------------

static void tell_event(const StreamListener *listener, const Event *event) {
  switch (event->kind) {
    case MESSAGE:
      if (listener->message) listener->message(listener->context, event->text);
      return;
    case OPEN_URL:
      if (listener->open_url) listener->open_url(listener->context, event->text);
      return;
    case SIGNED_OUT:
      if (listener->signed_out) listener->signed_out(listener->context);
      return;
  }
}

// The next answer that somebody still waits for.
static StreamAsk *take_answer(StreamDelivery *d) {
  pthread_mutex_lock(&d->lock);
  StreamAsk *ask = d->out.first;
  if (ask) {
    d->out.first = ask->next;
    forget(d, ask);
  }
  pthread_mutex_unlock(&d->lock);
  return ask;
}

void stream_deliver(StreamCore *core) {
  StreamDelivery *d = core->delivery;
  pthread_mutex_lock(&d->lock);
  d->woken = false;
  uint32_t topics = d->topics;
  d->topics = 0;
  size_t answers = 0;
  for (StreamAsk *ask = d->out.first; ask; ask = ask->next) answers++;
  AZA_LIST(Event) events = {0};
  events.items = d->out.events.items;
  events.count = d->out.events.count;
  d->out.events.items = NULL;
  d->out.events.count = d->out.events.room = 0;
  pthread_mutex_unlock(&d->lock);

  if (topics && core->listener.changed) core->listener.changed(core->listener.context, topics);
  for (size_t i = 0; i < events.count; i++) {
    tell_event(&core->listener, &events.items[i]);
    free(events.items[i].text);
  }
  free(events.items);
  // One at a time: what's called may call another off. Not those that come meanwhile, which wake again.
  while (answers-- > 0) {
    StreamAsk *ask = take_answer(d);
    if (!ask) return;
    if (!ask->gone) ask->done(ask->context, &ask->answer);
    ask_free(ask);
  }
}

// ---- once and again -------------------------------------------------------------------------------

void stream_again_init(StreamAgain *again, StreamCore *core, uint32_t least_ms, void (*work)(StreamCore *core)) {
  again->core = core;
  again->work = work;
  again->least_ms = least_ms;
  pthread_mutex_init(&again->lock, NULL);
}

static void run_again(void *context);

// With the lock held.
static void schedule(StreamAgain *again) {
  uint64_t now = aza_ticks_ms();
  uint64_t at = again->ended ? again->ended + again->least_ms : 0;
  again->running = at > now ? aza_run_later(again->core->pool, (uint32_t)(at - now), run_again, again) : aza_run(again->core->pool, run_again, again);
}

static void run_again(void *context) {
  StreamAgain *again = context;
  pthread_mutex_lock(&again->lock);
  again->raised = false;
  pthread_mutex_unlock(&again->lock);
  if (!aza_cancelled(again->core->life)) again->work(again->core);
  pthread_mutex_lock(&again->lock);
  again->ended = aza_ticks_ms();
  if (again->raised) schedule(again);
  else again->running = false;
  pthread_mutex_unlock(&again->lock);
}

void stream_again_raise(void *context) {
  StreamAgain *again = context;
  pthread_mutex_lock(&again->lock);
  again->raised = true;
  if (!again->running) schedule(again);
  pthread_mutex_unlock(&again->lock);
}

static void time_is_up(void *context) {
  AzaCancel *cancel = context;
  aza_cancel(cancel);
  aza_cancel_drop(cancel);
}

AzaCancel *stream_timed(StreamCore *core, AzaCancel *parent, uint32_t ms) {
  AzaCancel *cancel = aza_cancel_new(parent);
  if (!aza_run_later(core->pool, ms, time_is_up, aza_cancel_hold(cancel))) time_is_up(cancel);
  return cancel;
}
