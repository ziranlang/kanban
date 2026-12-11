/* Kanban natives for Ziran. All board and card knowledge lives in kanban.c and
   command.c; these bindings only move values between the runtime and that
   core. Watching keeps one inotify handle per board on Linux and Android;
   other hosts, such as the browser, report watching as unsupported. */

#include "zx/heap.h"

#include "kanban.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(__linux__) && !defined(__EMSCRIPTEN__)
#include <poll.h>
#include <sys/inotify.h>
#include <unistd.h>
#define KANBAN_HAS_INOTIFY 1
#endif

#define KANBAN_WATCH_SLOTS 8
#define KANBAN_WATCH_COLUMNS 64
#define KANBAN_COMMAND_WORDS 256

static ZxValue text_value(ZxRuntime *r, const char *text) {
  return text ? zx_utf8(r, text) : zx_null();
}

static ZxValue object_of(ZxRuntime *r, const char *const *keys, const ZxValue *values,
                         size_t count) {
  ZxValue names[16];
  for (size_t i = 0; i < count; i++) {
    names[i] = zx_utf8(r, keys[i]);
  }
  return zx_object(r, names, values, count);
}

static ZxValue text_list(ZxRuntime *r, char *const *items, size_t count) {
  ZxValue list = zx_heap_value(r, ZX_ARRAY, count);
  for (size_t i = 0; i < count; i++) {
    list.heap->items[i] = zx_utf8(r, items[i]);
  }
  return list;
}

static const char *const card_fields[] = {
    "id",  "column", "title", "project", "agent", "tags",          "priority",
    "due", "fields", "body",  "log",     "mtime", "checklistDone", "checklistTotal"};
#define CARD_FIELDS (sizeof card_fields / sizeof card_fields[0])

static void card_keys(ZxRuntime *r, ZxValue keys[CARD_FIELDS]) {
  for (size_t i = 0; i < CARD_FIELDS; i++) {
    keys[i] = zx_utf8(r, card_fields[i]);
  }
}

static ZxValue card_object(ZxRuntime *r, const KanbanCard *card,
                           const ZxValue keys[CARD_FIELDS]) {
  ZxValue local_keys[8] = {{0}}, local_values[8] = {{0}};
  size_t field_count = card->field_count;
  ZxValue *field_keys = local_keys, *field_values = local_values;
  if (field_count > sizeof local_keys / sizeof local_keys[0]) {
    field_keys = calloc(field_count, sizeof *field_keys);
    field_values = calloc(field_count, sizeof *field_values);
    if (!field_keys || !field_values) {
      field_count = 0;
    }
  }
  for (size_t i = 0; i < field_count; i++) {
    field_keys[i] = zx_utf8(r, card->field_keys[i]);
    field_values[i] = zx_utf8(r, card->field_values[i]);
  }
  ZxValue fields = zx_object(r, field_keys, field_values, field_count);
  if (field_keys != local_keys) {
    free(field_keys);
    free(field_values);
  }
  ZxValue items[] = {
      zx_utf8(r, card->id),
      zx_utf8(r, card->column),
      zx_utf8(r, card->title ? card->title : ""),
      text_value(r, card->project),
      text_value(r, card->agent),
      text_list(r, card->tags, card->tag_count),
      zx_number(card->priority),
      text_value(r, card->due),
      fields,
      zx_utf8(r, card->body ? card->body : ""),
      text_list(r, card->log, card->log_count),
      zx_number((double)card->mtime_ms),
      zx_number(card->checklist_done),
      zx_number(card->checklist_total),
  };
  return zx_object(r, keys, items, CARD_FIELDS);
}

static ZxValue column_cards(ZxRuntime *r, const char *dir, const char *column,
                            const ZxValue keys[CARD_FIELDS]) {
  KanbanCard *cards = NULL;
  size_t count = 0;
  kanban_read_column(dir, column, &cards, &count);
  ZxValue list = zx_heap_value(r, ZX_ARRAY, count);
  for (size_t i = 0; i < count; i++) {
    list.heap->items[i] = card_object(r, &cards[i], keys);
  }
  kanban_free_cards(cards, count);
  return list;
}

static ZxValue method_load(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                           size_t count) {
  (void)fn;
  char *dir = zx_check_string(r, args, count, 0, NULL, "kanban.load");
  struct stat info;
  KanbanBoard board;
  if (stat(dir, &info) != 0 || !S_ISDIR(info.st_mode) ||
      kanban_read_board(dir, &board) != KANBAN_OK) {
    free(dir);
    return zx_null();
  }
  ZxValue keys[CARD_FIELDS];
  card_keys(r, keys);
  ZxValue *columns = malloc((board.column_count + 1) * sizeof(ZxValue));
  size_t used = columns ? board.column_count : 0;
  for (size_t i = 0; i < used; i++) {
    static const char *const names[] = {"dir", "label", "cards"};
    ZxValue items[] = {
        zx_utf8(r, board.columns[i].dir),
        zx_utf8(r, board.columns[i].label),
        column_cards(r, dir, board.columns[i].dir, keys),
    };
    columns[i] = object_of(r, names, items, 3);
  }
  static const char *const names[] = {"dir", "title", "profile", "columns"};
  ZxValue items[] = {
      zx_utf8(r, dir),
      zx_utf8(r, board.title),
      text_value(r, board.profile),
      zx_array(r, columns, used),
  };
  free(columns);
  kanban_free_board(&board);
  free(dir);
  return object_of(r, names, items, 4);
}

static ZxValue method_create(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                             size_t count) {
  (void)fn;
  char *dir = zx_check_string(r, args, count, 0, NULL, "kanban.create");
  char *title = zx_check_string(r, args, count, 1, NULL, "kanban.create");
  int result = kanban_create_board(dir, title);
  free(dir);
  free(title);
  return zx_number(result);
}

static ZxValue method_card(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                           size_t count) {
  (void)fn;
  char *dir = zx_check_string(r, args, count, 0, NULL, "kanban.card");
  char *column = zx_check_string(r, args, count, 1, NULL, "kanban.card");
  char *id = zx_check_string(r, args, count, 2, NULL, "kanban.card");
  KanbanCard card;
  ZxValue result = zx_null();
  if (kanban_read_card(dir, column, id, &card) == KANBAN_OK) {
    static const char *const names[] = {"card", "raw"};
    ZxValue keys[CARD_FIELDS];
    card_keys(r, keys);
    ZxValue items[] = {card_object(r, &card, keys), zx_utf8(r, card.raw)};
    result = object_of(r, names, items, 2);
    kanban_free_card(&card);
  }
  free(dir);
  free(column);
  free(id);
  return result;
}

static ZxValue method_find(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                           size_t count) {
  (void)fn;
  char *dir = zx_check_string(r, args, count, 0, NULL, "kanban.find");
  char *name = zx_check_string(r, args, count, 1, NULL, "kanban.find");
  char *id = kanban_card_id(name);
  char *column = id ? kanban_find_card(dir, id) : NULL;
  ZxValue result = zx_null();
  if (column) {
    static const char *const names[] = {"id", "column"};
    ZxValue items[] = {zx_utf8(r, id), zx_utf8(r, column)};
    result = object_of(r, names, items, 2);
  }
  free(column);
  free(id);
  free(name);
  free(dir);
  return result;
}

static ZxValue method_pick(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                           size_t count) {
  (void)fn;
  char *dir = zx_check_string(r, args, count, 0, NULL, "kanban.pick");
  char *id = zx_check_string(r, args, count, 1, NULL, "kanban.pick");
  char *from = zx_check_string(r, args, count, 2, NULL, "kanban.pick");
  char *to = zx_check_string(r, args, count, 3, NULL, "kanban.pick");
  char *agent = zx_check_string(r, args, count, 4, NULL, "kanban.pick");
  char *picked = NULL;
  int status = kanban_pick(dir, id, from, to, agent, NULL, &picked);
  static const char *const names[] = {"status", "id"};
  ZxValue items[] = {zx_number(status), text_value(r, picked)};
  free(picked);
  free(dir);
  free(id);
  free(from);
  free(to);
  free(agent);
  return object_of(r, names, items, 2);
}

static ZxValue method_move(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                           size_t count) {
  (void)fn;
  char *dir = zx_check_string(r, args, count, 0, NULL, "kanban.move");
  char *id = zx_check_string(r, args, count, 1, NULL, "kanban.move");
  char *from = zx_check_string(r, args, count, 2, NULL, "kanban.move");
  char *to = zx_check_string(r, args, count, 3, NULL, "kanban.move");
  char *moved = kanban_move_card(dir, id, from, to);
  ZxValue result = text_value(r, moved);
  free(moved);
  free(dir);
  free(id);
  free(from);
  free(to);
  return result;
}

static ZxValue method_add(ZxRuntime *r, ZxValue fn, const ZxValue *args, size_t count) {
  (void)fn;
  char *dir = zx_check_string(r, args, count, 0, NULL, "kanban.add");
  char *column = zx_check_string(r, args, count, 1, NULL, "kanban.add");
  char *title = zx_check_string(r, args, count, 2, NULL, "kanban.add");
  char *body = count > 3 && args[3].type == ZX_STRING
                   ? zx_check_string(r, args, count, 3, NULL, "kanban.add")
                   : NULL;
  char *id = kanban_add_card(dir, column, title, body);
  ZxValue result = text_value(r, id);
  free(id);
  free(dir);
  free(column);
  free(title);
  free(body);
  return result;
}

static ZxValue method_log(ZxRuntime *r, ZxValue fn, const ZxValue *args, size_t count) {
  (void)fn;
  char *dir = zx_check_string(r, args, count, 0, NULL, "kanban.log");
  char *column = zx_check_string(r, args, count, 1, NULL, "kanban.log");
  char *id = zx_check_string(r, args, count, 2, NULL, "kanban.log");
  char *who = zx_check_string(r, args, count, 3, NULL, "kanban.log");
  char *text = zx_check_string(r, args, count, 4, NULL, "kanban.log");
  char stamp[32];
  kanban_time_text(stamp);
  size_t bytes = strlen(stamp) + strlen(who) + strlen(text) + 8;
  char *line = malloc(bytes);
  int result = KANBAN_ERROR;
  if (line) {
    snprintf(line, bytes, "%s %s: %s", stamp, who, text);
    result = kanban_append_log(dir, column, id, line);
  }
  free(line);
  free(dir);
  free(column);
  free(id);
  free(who);
  free(text);
  return zx_number(result);
}

static ZxValue method_set_body(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                               size_t count) {
  (void)fn;
  char *dir = zx_check_string(r, args, count, 0, NULL, "kanban.setBody");
  char *column = zx_check_string(r, args, count, 1, NULL, "kanban.setBody");
  char *id = zx_check_string(r, args, count, 2, NULL, "kanban.setBody");
  char *body = zx_check_string(r, args, count, 3, NULL, "kanban.setBody");
  int result = kanban_set_body(dir, column, id, body);
  free(dir);
  free(column);
  free(id);
  free(body);
  return zx_number(result);
}

static ZxValue method_set_title(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                size_t count) {
  (void)fn;
  char *dir = zx_check_string(r, args, count, 0, NULL, "kanban.setTitle");
  char *column = zx_check_string(r, args, count, 1, NULL, "kanban.setTitle");
  char *id = zx_check_string(r, args, count, 2, NULL, "kanban.setTitle");
  char *title = zx_check_string(r, args, count, 3, NULL, "kanban.setTitle");
  char *changed = kanban_set_title(dir, column, id, title);
  ZxValue result = text_value(r, changed);
  free(changed);
  free(dir);
  free(column);
  free(id);
  free(title);
  return result;
}

static ZxValue method_remove(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                             size_t count) {
  (void)fn;
  char *dir = zx_check_string(r, args, count, 0, NULL, "kanban.remove");
  char *column = zx_check_string(r, args, count, 1, NULL, "kanban.remove");
  char *id = zx_check_string(r, args, count, 2, NULL, "kanban.remove");
  int result = kanban_remove_card(dir, column, id);
  free(dir);
  free(column);
  free(id);
  return zx_number(result);
}

static ZxValue method_archive(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                              size_t count) {
  (void)fn;
  char *dir = zx_check_string(r, args, count, 0, NULL, "kanban.archive");
  int days = (int)zx_check_number(args, count, 1, "kanban.archive");
  int result = kanban_archive(dir, days);
  free(dir);
  return zx_number(result);
}

static ZxValue method_command(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                              size_t count) {
  (void)fn;
  char *dir = zx_check_string(r, args, count, 0, NULL, "kanban.command");
  if (count < 2 || args[1].type != ZX_ARRAY) {
    free(dir);
    zx_error("kanban.command needs an argument array");
  }
  size_t first = (size_t)zx_optional_number(args, count, 2, 0, "kanban.command");
  size_t length = args[1].heap->length;
  char *words[KANBAN_COMMAND_WORDS];
  size_t used = 0;
  for (size_t i = first; i < length && used < KANBAN_COMMAND_WORDS; i++) {
    words[used++] = zx_to_utf8(r, args[1].heap->items[i]);
  }
  KanbanText output = {NULL, 0, 0};
  int status = kanban_command(dir, used, words, &output);
  for (size_t i = 0; i < used; i++) {
    free(words[i]);
  }
  free(dir);
  if (output.length && output.data[output.length - 1] == '\n') {
    output.data[--output.length] = 0;
  }
  static const char *const names[] = {"status", "output"};
  ZxValue items[] = {zx_number(status), zx_utf8(r, output.data ? output.data : "")};
  kanban_text_free(&output);
  return object_of(r, names, items, 2);
}

#ifdef KANBAN_HAS_INOTIFY

typedef struct {
  int used;
  int fd;
  int root;
  int woken;
  char *dir;
  int wds[KANBAN_WATCH_COLUMNS];
  char *columns[KANBAN_WATCH_COLUMNS];
  size_t count;
} KanbanWatch;

static KanbanWatch watches[KANBAN_WATCH_SLOTS];

static const unsigned KANBAN_COLUMN_EVENTS = IN_CREATE | IN_DELETE | IN_MOVED_FROM |
                                             IN_MOVED_TO | IN_CLOSE_WRITE |
                                             IN_DELETE_SELF | IN_MOVE_SELF;

static KanbanWatch *watch_at(double handle) {
  int index = (int)handle - 1;
  if (index < 0 || index >= KANBAN_WATCH_SLOTS || !watches[index].used) {
    return NULL;
  }
  return &watches[index];
}

/* Watches every board column folder that exists and is not watched yet. */
static void watch_columns(KanbanWatch *watch) {
  KanbanBoard board;
  if (kanban_read_board(watch->dir, &board) != KANBAN_OK) {
    return;
  }
  for (size_t i = 0; i < board.column_count; i++) {
    const char *name = board.columns[i].dir;
    int known = 0;
    for (size_t k = 0; k < watch->count && !known; k++) {
      known = !strcmp(watch->columns[k], name);
    }
    if (known || watch->count == KANBAN_WATCH_COLUMNS) {
      continue;
    }
    size_t bytes = strlen(watch->dir) + strlen(name) + 2;
    char *folder = malloc(bytes);
    if (!folder) {
      continue;
    }
    snprintf(folder, bytes, "%s/%s", watch->dir, name);
    int wd = inotify_add_watch(watch->fd, folder, KANBAN_COLUMN_EVENTS);
    free(folder);
    if (wd >= 0) {
      watch->wds[watch->count] = wd;
      watch->columns[watch->count] = malloc(strlen(name) + 1);
      if (watch->columns[watch->count]) {
        strcpy(watch->columns[watch->count], name);
        watch->count++;
      }
    }
  }
  kanban_free_board(&board);
}

static ZxValue method_watch(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                            size_t count) {
  (void)fn;
  char *dir = zx_check_string(r, args, count, 0, NULL, "kanban.watch");
  KanbanWatch *watch = NULL;
  int slot = 0;
  for (; slot < KANBAN_WATCH_SLOTS && !watch; slot++) {
    if (!watches[slot].used) {
      watch = &watches[slot];
    }
  }
  int fd = watch ? inotify_init1(IN_NONBLOCK | IN_CLOEXEC) : -1;
  int root = fd >= 0 ? inotify_add_watch(fd, dir,
                                         IN_CREATE | IN_MOVED_TO | IN_CLOSE_WRITE |
                                             IN_DELETE | IN_MOVED_FROM)
                     : -1;
  if (root < 0) {
    if (fd >= 0) {
      close(fd);
    }
    free(dir);
    return zx_number(-1);
  }
  memset(watch, 0, sizeof *watch);
  watch->used = 1;
  /* With a UI host, a change wakes the UI loop for the frame that polls. */
  watch->woken = r->wake && r->wake(r, fd, 1) == 0;
  watch->fd = fd;
  watch->root = root;
  watch->dir = dir;
  watch_columns(watch);
  return zx_number(slot);
}

static void note_change(ZxRuntime *r, ZxValue *changed, size_t *count,
                        const char *name) {
  for (size_t i = 0; i < *count; i++) {
    char *seen = zx_to_utf8(r, changed[i]);
    int same = !strcmp(seen, name);
    free(seen);
    if (same) {
      return;
    }
  }
  if (*count < KANBAN_WATCH_COLUMNS + 1) {
    changed[(*count)++] = zx_utf8(r, name);
  }
}

/* Names what changed since the last poll: column folder names, and "board"
   for board.txt or the board folder itself. Waits up to TIMEOUT ms. */
static ZxValue method_poll_watch(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                 size_t count) {
  (void)fn;
  KanbanWatch *watch = watch_at(zx_check_number(args, count, 0, "kanban.pollWatch"));
  double timeout = zx_optional_number(args, count, 1, 0, "kanban.pollWatch");
  if (!watch) {
    return zx_array(r, NULL, 0);
  }
  if (timeout > 0) {
    struct pollfd waiting = {.fd = watch->fd, .events = POLLIN};
    poll(&waiting, 1, timeout > 1000 ? 1000 : (int)timeout);
  }
  ZxValue changed[KANBAN_WATCH_COLUMNS + 1];
  size_t changed_count = 0;
  int rescan = 0;
  char buffer[16384] __attribute__((aligned(__alignof__(struct inotify_event))));
  ssize_t bytes;
  while ((bytes = read(watch->fd, buffer, sizeof buffer)) > 0) {
    for (ssize_t at = 0; at + (ssize_t)sizeof(struct inotify_event) <= bytes;) {
      const struct inotify_event *event = (const struct inotify_event *)(buffer + at);
      if (event->wd == watch->root) {
        note_change(r, changed, &changed_count, "board");
        rescan = 1;
      }
      for (size_t i = 0; i < watch->count; i++) {
        if (watch->wds[i] == event->wd) {
          note_change(r, changed, &changed_count, watch->columns[i]);
          if (event->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_IGNORED)) {
            free(watch->columns[i]);
            watch->wds[i] = watch->wds[watch->count - 1];
            watch->columns[i] = watch->columns[watch->count - 1];
            watch->count--;
            rescan = 1;
          }
          break;
        }
      }
      at += (ssize_t)sizeof(struct inotify_event) + event->len;
    }
  }
  if (rescan) {
    watch_columns(watch);
  }
  return zx_array(r, changed, changed_count);
}

static ZxValue method_unwatch(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                              size_t count) {
  (void)fn;
  KanbanWatch *watch = watch_at(zx_check_number(args, count, 0, "kanban.unwatch"));
  if (watch) {
    for (size_t i = 0; i < watch->count; i++) {
      free(watch->columns[i]);
    }
    if (watch->woken && r->wake) {
      r->wake(r, watch->fd, 0);
    }
    close(watch->fd);
    free(watch->dir);
    memset(watch, 0, sizeof *watch);
  }
  return zx_void();
}

#else

static ZxValue method_watch(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                            size_t count) {
  (void)r;
  (void)fn;
  (void)args;
  (void)count;
  return zx_number(-1);
}

static ZxValue method_poll_watch(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                 size_t count) {
  (void)fn;
  (void)args;
  (void)count;
  return zx_array(r, NULL, 0);
}

static ZxValue method_unwatch(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                              size_t count) {
  (void)r;
  (void)fn;
  (void)args;
  (void)count;
  return zx_void();
}

#endif

void zx_kanban_register(ZxRuntime *r, void *host) {
  (void)host;
  zx_register_native(r, "kanban.load", method_load);
  zx_register_native(r, "kanban.create", method_create);
  zx_register_native(r, "kanban.card", method_card);
  zx_register_native(r, "kanban.find", method_find);
  zx_register_native(r, "kanban.pick", method_pick);
  zx_register_native(r, "kanban.move", method_move);
  zx_register_native(r, "kanban.add", method_add);
  zx_register_native(r, "kanban.log", method_log);
  zx_register_native(r, "kanban.setBody", method_set_body);
  zx_register_native(r, "kanban.setTitle", method_set_title);
  zx_register_native(r, "kanban.remove", method_remove);
  zx_register_native(r, "kanban.archive", method_archive);
  zx_register_native(r, "kanban.command", method_command);
  zx_register_native(r, "kanban.watch", method_watch);
  zx_register_native(r, "kanban.pollWatch", method_poll_watch);
  zx_register_native(r, "kanban.unwatch", method_unwatch);
}
