// One ranked list from every service. How well a result matches, each rule only ordering what the one before it
// left tied, with the words typed counting wherever they are, in its name or in who it's by:
//
//   words      how many of the words typed it has (the last one may be unfinished)
//   typos      fewer: one is allowed in a word of 5 letters, two from 9
//   proximity  the words next to each other and in order, as typed
//   exact      words typed in full
#include "names.h"

#include <stdlib.h>

typedef struct {
  size_t words;
  size_t typos;
  size_t proximity;
  size_t exact;
} Rules;

// How one word typed was found.
typedef struct {
  bool found;
  bool exact;
  size_t typos;
  size_t at;  // among the name's words and then who it's by
} Hit;

// A word with every way to type it: "K.ONE" is "kone", "k" or "one".
typedef struct {
  AzaStr *forms;
  size_t count;
} Word;
typedef AZA_LIST(Word) WordList;

// ---- words ----------------------------------------------------------------------------------------

static bool splits_word(uint32_t c) {
  return c == '.' || c == '\'' || c == 0x2019;
}

static void take_forms(AzaArena *arena, const StreamTexts *parts, WordList *out) {
  if (!parts->count) return;
  Word word = {.forms = AZA_PUTS(arena, AzaStr, parts->count + 1)};
  if (parts->count > 1) {
    AzaBuf whole = {0};
    for (size_t i = 0; i < parts->count; i++) aza_add(&whole, parts->items[i]);
    word.forms[word.count++] = aza_put_str(arena, aza_all(&whole));
    aza_free(&whole);
  }
  for (size_t i = 0; i < parts->count; i++) word.forms[word.count++] = parts->items[i];
  AZA_PUSH(out, word);
}

static void words_in(AzaArena *arena, AzaStr s, WordList *out) {
  AzaStr rest = stream_lowered(arena, s);
  StreamTexts parts = {0};
  AzaBuf part = {0};
  for (bool more = true; more;) {
    more = rest.length > 0;
    uint32_t c = more ? aza_take_char(&rest) : ' ';
    if (aza_is_alphanumeric(c)) {
      aza_add_char(&part, c);
      continue;
    }
    if (part.length) {
      AzaBuf folded = {0};
      stream_add_folded(&folded, aza_all(&part));
      AZA_PUSH(&parts, aza_put_str(arena, aza_all(&folded)));
      aza_free(&folded);
      aza_clear(&part);
    }
    if (splits_word(c)) continue;
    take_forms(arena, &parts, out);
    parts.count = 0;
  }
  free(parts.items);
  aza_free(&part);
}

// "Song · K.ONE, GROOVEBABY" is by "K.ONE, GROOVEBABY".
static AzaStr who_by(AzaStr subtitle) {
  static const char *const LABELS[] = {"Song", "Album", "Single", "EP", "Playlist", "Podcast", "Artist", "Compilation"};
  ptrdiff_t dot = aza_find(subtitle, AZA_STR(" · "));
  AzaStr label = dot < 0 ? subtitle : aza_upto(subtitle, (size_t)dot);
  for (size_t i = 0; i < sizeof LABELS / sizeof *LABELS; i++) {
    if (!aza_same(label, aza_str(LABELS[i]))) continue;
    return dot < 0 ? AZA_STR("") : aza_from(subtitle, (size_t)dot + strlen(" · "));
  }
  return subtitle;
}

// ---- how well it matches --------------------------------------------------------------------------

typedef struct {
  uint32_t *chars;
  size_t count;
} Chars;

static Chars chars_of(AzaStr s) {
  Chars chars = {.chars = AZA_ARRAY(uint32_t, s.length + 1)};
  while (s.length) chars.chars[chars.count++] = aza_take_char(&s);
  return chars;
}

static size_t least(size_t a, size_t b) {
  return a < b ? a : b;
}

// Letters put in, left out, changed or swapped with the one beside them.
static size_t distance(const Chars *a, const Chars *b) {
  size_t width = b->count + 1;
  size_t *rows = AZA_ARRAY(size_t, width * 3);
  size_t *before = rows;
  size_t *last = rows + width;
  size_t *now = rows + width * 2;
  for (size_t k = 0; k < width; k++) last[k] = k;
  for (size_t i = 1; i <= a->count; i++) {
    now[0] = i;
    for (size_t k = 1; k < width; k++) {
      bool same = a->chars[i - 1] == b->chars[k - 1];
      now[k] = least(least(last[k] + 1, now[k - 1] + 1), last[k - 1] + !same);
      bool swapped = i > 1 && k > 1 && !same && a->chars[i - 1] == b->chars[k - 2] && a->chars[i - 2] == b->chars[k - 1];
      if (swapped) now[k] = least(now[k], before[k - 2] + 1);
    }
    size_t *free_row = before;
    before = last;
    last = now;
    now = free_row;
  }
  size_t typos = last[b->count];
  free(rows);
  return typos;
}

static size_t typos_allowed(size_t letters) {
  if (letters < 5) return 0;
  return letters < 9 ? 1 : 2;
}

static bool form_is(AzaStr typed, AzaStr form, bool typing, Hit *hit) {
  *hit = (Hit){.found = true};
  if (aza_same(typed, form)) {
    hit->exact = true;
    return true;
  }
  if (typing && aza_starts(form, typed)) return true;
  Chars a = chars_of(typed);
  Chars b = chars_of(form);
  size_t allowed = typos_allowed(a.count);
  size_t apart = a.count > b.count ? a.count - b.count : b.count - a.count;
  hit->typos = apart <= allowed && allowed ? distance(&a, &b) : allowed + 1;
  free(a.chars);
  free(b.chars);
  return hit->typos <= allowed;
}

// Whether a word typed is this word of a result. The word still being typed counts from its start.
static Hit word_is(AzaStr typed, const Word *word, bool typing) {
  Hit best = {0};
  for (size_t i = 0; i < word->count; i++) {
    Hit hit;
    if (!form_is(typed, word->forms[i], typing, &hit)) continue;
    if (!best.found || hit.typos < best.typos || (hit.typos == best.typos && best.exact && !hit.exact)) best = hit;
  }
  return best;
}

static Hit find_word(AzaStr typed, const WordList *words, bool typing) {
  Hit best = {0};
  for (size_t at = 0; at < words->count; at++) {
    if (!words->items[at].count) continue;
    Hit hit = word_is(typed, &words->items[at], typing);
    hit.at = at;
    if (!hit.found) continue;
    if (!best.found || hit.typos < best.typos || (hit.typos == best.typos && hit.exact && !best.exact)) best = hit;
  }
  return best;
}

static Rules rules_of(AzaArena *arena, const WordList *asked, const StreamItem *item) {
  Rules rules = {0};
  if (!asked->count) return rules;
  // The name's words, a gap, then who it's by: words either side of the gap aren't together.
  WordList words = {0};
  words_in(arena, aza_str(item->title), &words);
  AZA_PUSH(&words, (Word){0});
  words_in(arena, who_by(aza_str(item->subtitle)), &words);
  Hit last = {0};
  for (size_t i = 0; i < asked->count; i++) {
    Hit hit = find_word(asked->items[i].forms[0], &words, i + 1 == asked->count);
    rules.words += hit.found;
    rules.typos += hit.found ? hit.typos : 0;
    rules.exact += hit.exact;
    rules.proximity += hit.found && last.found && hit.at == last.at + 1;
    last = hit;
  }
  free(words.items);
  return rules;
}

static int compare_rules(const Rules *a, const Rules *b) {
  if (a->words != b->words) return a->words > b->words ? 1 : -1;
  if (a->typos != b->typos) return a->typos < b->typos ? 1 : -1;
  if (a->proximity != b->proximity) return a->proximity > b->proximity ? 1 : -1;
  if (a->exact != b->exact) return a->exact > b->exact ? 1 : -1;
  return 0;
}

// ---- the list -------------------------------------------------------------------------------------

typedef struct {
  Rules rules;
  size_t list;  // the most trusted it's in: lists come in order, so the first
  AZA_LIST(const StreamItem *) copies;
} Found;
typedef AZA_LIST(Found) FoundList;

static bool seen_before(const FoundList *found, StreamId id) {
  for (size_t i = 0; i < found->count; i++) {
    for (size_t k = 0; k < found->items[i].copies.count; k++) {
      if (found->items[i].copies.items[k]->id == id) return true;
    }
  }
  return false;
}

static Found *same_song(const FoundList *found, const StreamItem *item, bool (*same)(void *context, StreamId a, StreamId b), void *context) {
  for (size_t i = 0; same && i < found->count; i++) {
    for (size_t k = 0; k < found->items[i].copies.count; k++) {
      if (same(context, found->items[i].copies.items[k]->id, item->id)) return &found->items[i];
    }
  }
  return NULL;
}

static size_t place_for(const size_t *order, size_t count, const FoundList *found, const Found *new) {
  for (size_t i = count; i > 0; i--) {
    const Found *other = &found->items[order[i - 1]];
    if (other->list == new->list) return i;
    if (other->list < new->list && compare_rules(&other->rules, &new->rules) >= 0) return i;
  }
  return 0;
}

void stream_rank(AzaArena *arena, const char *query, const StreamItemList *lists, size_t count, bool (*same)(void *context, StreamId a, StreamId b), void *context,
                 StreamRankedList *out) {
  AzaArena scratch = {0};
  WordList asked = {0};
  FoundList found = {0};
  words_in(&scratch, aza_str(query), &asked);
  for (size_t list = 0; list < count; list++) {
    for (size_t i = 0; i < lists[list].count; i++) {
      const StreamItem *item = &lists[list].items[i];
      if (seen_before(&found, item->id)) continue;
      Rules rules = rules_of(&scratch, &asked, item);
      Found *known = same_song(&found, item, same, context);
      if (!known) {
        AZA_PUSH(&found, ((Found){.rules = rules, .list = list}));
        known = &found.items[found.count - 1];
      }
      if (compare_rules(&rules, &known->rules) > 0) known->rules = rules;
      AZA_PUSH(&known->copies, item);
    }
  }
  size_t *order = AZA_ARRAY(size_t, found.count + 1);
  for (size_t i = 0; i < found.count; i++) {
    size_t at = place_for(order, i, &found, &found.items[i]);
    memmove(order + at + 1, order + at, (i - at) * sizeof *order);
    order[at] = i;
  }
  for (size_t i = 0; i < found.count; i++) {
    Found *one = &found.items[order[i]];
    StreamRanked ranked = {.copies = AZA_PUTS(arena, const StreamItem *, one->copies.count), .count = one->copies.count};
    memcpy(ranked.copies, one->copies.items, one->copies.count * sizeof *ranked.copies);
    AZA_PUSH(out, ranked);
  }
  for (size_t i = 0; i < found.count; i++) free(found.items[i].copies.items);
  free(order);
  free(found.items);
  free(asked.items);
  aza_arena_free(&scratch);
}
