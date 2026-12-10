/* The kanban command-line tool for agents and people:

     kanban add "mui in C +modules !2"        -> todo/mui-in-c.txt
     kanban pick mui-in-c @agent              -> in_progress/, or taken
     kanban move mui-in-c waiting
     kanban log mui-in-c "switch ported"
     kanban done mui-in-c
     kanban list [column] [--json]
     kanban archive [days]

   Output goes into a text buffer so every host prints it the same way. */

#include "kanban.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { EXIT_DONE = 0, EXIT_REFUSED = 1, EXIT_FAILED = 2 };

static void put(KanbanText *out, const char *format, ...) {
  va_list args;
  va_start(args, format);
  va_list copy;
  va_copy(copy, args);
  int needed = vsnprintf(NULL, 0, format, copy);
  va_end(copy);
  if (needed < 0) {
    va_end(args);
    return;
  }
  size_t wanted = out->length + (size_t)needed + 1;
  if (wanted > out->capacity) {
    size_t capacity = out->capacity ? out->capacity : 256;
    while (capacity < wanted) {
      capacity *= 2;
    }
    char *grown = realloc(out->data, capacity);
    if (!grown) {
      va_end(args);
      return;
    }
    out->data = grown;
    out->capacity = capacity;
  }
  vsnprintf(out->data + out->length, (size_t)needed + 1, format, args);
  out->length += (size_t)needed;
  va_end(args);
}

void kanban_text_free(KanbanText *text) {
  free(text->data);
  memset(text, 0, sizeof *text);
}

static void put_json_string(KanbanText *out, const char *text) {
  if (!text) {
    put(out, "null");
    return;
  }
  put(out, "\"");
  for (const unsigned char *at = (const unsigned char *)text; *at; at++) {
    if (*at == '"' || *at == '\\') {
      put(out, "\\%c", *at);
    } else if (*at == '\n') {
      put(out, "\\n");
    } else if (*at == '\t') {
      put(out, "\\t");
    } else if (*at < 0x20) {
      put(out, "\\u%04x", *at);
    } else {
      put(out, "%c", *at);
    }
  }
  put(out, "\"");
}

static void usage(KanbanText *out) {
  put(out, "usage: kanban add TITLE-LINE\n"
           "       kanban pick ID @AGENT\n"
           "       kanban move ID COLUMN\n"
           "       kanban log ID TEXT\n"
           "       kanban done ID\n"
           "       kanban list [COLUMN] [--json]\n"
           "       kanban archive [DAYS]\n");
}

/* Joins ARGS[from..count) with single spaces. */
static char *join_words(size_t count, char *const *args, size_t from) {
  size_t bytes = 1;
  for (size_t i = from; i < count; i++) {
    bytes += strlen(args[i]) + 1;
  }
  char *text = malloc(bytes);
  if (!text) {
    return NULL;
  }
  text[0] = 0;
  for (size_t i = from; i < count; i++) {
    if (i > from) {
      strcat(text, " ");
    }
    strcat(text, args[i]);
  }
  return text;
}

static void card_line(KanbanText *out, const KanbanCard *card) {
  put(out, "  %.*s  %s", (int)(strlen(card->id) - 4), card->id,
      card->title ? card->title : "");
  if (card->project) {
    put(out, " +%s", card->project);
  }
  if (card->agent) {
    put(out, " @%s", card->agent);
  }
  for (size_t i = 0; i < card->tag_count; i++) {
    put(out, " #%s", card->tags[i]);
  }
  if (card->priority) {
    put(out, " !%d", card->priority);
  }
  if (card->due) {
    put(out, " due:%s", card->due);
  }
  if (card->checklist_total) {
    put(out, " [%d/%d]", card->checklist_done, card->checklist_total);
  }
  put(out, "\n");
}

static void card_json(KanbanText *out, const KanbanCard *card) {
  put(out, "{\"id\":");
  put_json_string(out, card->id);
  put(out, ",\"column\":");
  put_json_string(out, card->column);
  put(out, ",\"title\":");
  put_json_string(out, card->title ? card->title : "");
  put(out, ",\"project\":");
  put_json_string(out, card->project);
  put(out, ",\"agent\":");
  put_json_string(out, card->agent);
  put(out, ",\"tags\":[");
  for (size_t i = 0; i < card->tag_count; i++) {
    put(out, i ? "," : "");
    put_json_string(out, card->tags[i]);
  }
  put(out, "],\"priority\":%d,\"due\":", card->priority);
  put_json_string(out, card->due);
  put(out, ",\"checklist\":[%d,%d]}", card->checklist_done, card->checklist_total);
}

static int list_board(const char *dir, const char *only, int as_json, KanbanText *out) {
  KanbanBoard board;
  if (kanban_read_board(dir, &board) != KANBAN_OK) {
    put(out, "kanban: cannot read %s\n", dir);
    return EXIT_FAILED;
  }
  if (only && !kanban_board_column(&board, only)) {
    put(out, "kanban: no column %s\n", only);
    kanban_free_board(&board);
    return EXIT_FAILED;
  }
  int first = 1;
  if (as_json) {
    put(out, "[");
  } else {
    put(out, "%s - %s\n", board.title, dir);
  }
  for (size_t i = 0; i < board.column_count; i++) {
    const KanbanColumn *column = &board.columns[i];
    if (only && strcmp(column->dir, only)) {
      continue;
    }
    KanbanCard *cards = NULL;
    size_t count = 0;
    kanban_read_column(dir, column->dir, &cards, &count);
    if (!as_json) {
      put(out, "== %s (%zu", column->label, count);
      if (column->limit) {
        put(out, "/%d%s", column->limit,
            count > (size_t)column->limit ? ", over limit" : "");
      }
      put(out, ")\n");
    }
    for (size_t k = 0; k < count; k++) {
      if (as_json) {
        put(out, first ? "" : ",");
        card_json(out, &cards[k]);
        first = 0;
      } else {
        card_line(out, &cards[k]);
      }
    }
    kanban_free_cards(cards, count);
  }
  if (as_json) {
    put(out, "]\n");
  }
  kanban_free_board(&board);
  return EXIT_DONE;
}

/* Resolves a card name to its id and column, reporting a missing card. */
static int locate(const char *dir, const char *name, char **id, char **column,
                  KanbanText *out) {
  *id = kanban_card_id(name);
  *column = *id ? kanban_find_card(dir, *id) : NULL;
  if (!*column) {
    put(out, "kanban: no card %s\n", name);
    free(*id);
    *id = NULL;
    return EXIT_FAILED;
  }
  return EXIT_DONE;
}

static int log_line(const char *dir, const char *column, const char *id,
                    const char *who, const char *text) {
  char stamp[32];
  kanban_time_text(stamp);
  size_t bytes = strlen(stamp) + strlen(who) + strlen(text) + 8;
  char *line = malloc(bytes);
  if (!line) {
    return KANBAN_ERROR;
  }
  snprintf(line, bytes, "%s %s: %s", stamp, who, text);
  int result = kanban_append_log(dir, column, id, line);
  free(line);
  return result;
}

/* The card's @agent, or "owner" for a card nobody claimed. */
static char *card_agent(const char *dir, const char *column, const char *id) {
  KanbanCard card;
  char *agent = NULL;
  if (kanban_read_card(dir, column, id, &card) == KANBAN_OK) {
    agent = card.agent;
    card.agent = NULL;
    kanban_free_card(&card);
  }
  if (!agent) {
    agent = malloc(6);
    if (agent) {
      strcpy(agent, "owner");
    }
  }
  return agent;
}

static int command_add(const char *dir, size_t count, char *const *args,
                       KanbanText *out) {
  char *title = join_words(count, args, 1);
  if (!title || !*title) {
    free(title);
    usage(out);
    return EXIT_FAILED;
  }
  char *id = kanban_add_card(dir, "todo", title, NULL);
  free(title);
  if (!id) {
    put(out, "kanban: add failed\n");
    return EXIT_FAILED;
  }
  put(out, "todo/%s\n", id);
  free(id);
  return EXIT_DONE;
}

static int command_pick(const char *dir, size_t count, char *const *args,
                        KanbanText *out) {
  if (count != 3 || args[2][0] != '@' || !args[2][1]) {
    usage(out);
    return EXIT_FAILED;
  }
  char *id = kanban_card_id(args[1]);
  char *picked = NULL;
  int result =
      id ? kanban_pick(dir, id, "todo", "in_progress", args[2] + 1, NULL, &picked)
         : KANBAN_ERROR;
  int status = EXIT_DONE;
  if (result == KANBAN_OK) {
    put(out, "in_progress/%s\n", picked);
  } else if (result == KANBAN_TAKEN) {
    put(out, "taken: %s is no longer in todo/\n", args[1]);
    status = EXIT_REFUSED;
  } else if (result == KANBAN_FULL) {
    put(out, "full: in_progress is at its limit\n");
    status = EXIT_REFUSED;
  } else {
    put(out, "kanban: pick failed\n");
    status = EXIT_FAILED;
  }
  free(picked);
  free(id);
  return status;
}

static int command_move(const char *dir, size_t count, char *const *args,
                        KanbanText *out, const char *to) {
  if (count != (to ? 2u : 3u)) {
    usage(out);
    return EXIT_FAILED;
  }
  if (!to) {
    to = args[2];
  }
  KanbanBoard board;
  if (kanban_read_board(dir, &board) != KANBAN_OK) {
    put(out, "kanban: cannot read %s\n", dir);
    return EXIT_FAILED;
  }
  int known = kanban_board_column(&board, to) != NULL;
  kanban_free_board(&board);
  if (!known) {
    put(out, "kanban: no column %s\n", to);
    return EXIT_FAILED;
  }
  char *id = NULL;
  char *column = NULL;
  if (locate(dir, args[1], &id, &column, out) != EXIT_DONE) {
    return EXIT_FAILED;
  }
  char *moved = kanban_move_card(dir, id, column, to);
  int status = EXIT_DONE;
  if (!moved) {
    put(out, "kanban: move failed\n");
    status = EXIT_FAILED;
  } else if (strcmp(column, to)) {
    /* "moved from X to Y" tells the app where a Waiting card came from. */
    char *who = card_agent(dir, to, moved);
    size_t bytes = strlen(column) + strlen(to) + 16;
    char *what = malloc(bytes);
    int logged = who && what;
    if (logged) {
      snprintf(what, bytes, "moved from %s to %s", column, to);
      logged = log_line(dir, to, moved, who, what) == KANBAN_OK;
    }
    if (logged && !strcmp(to, "done")) {
      logged = log_line(dir, to, moved, who, "done") == KANBAN_OK;
    }
    if (!logged) {
      put(out, "kanban: moved, but the log line failed\n");
      status = EXIT_FAILED;
    }
    free(what);
    free(who);
  }
  if (moved) {
    put(out, "%s/%s\n", to, moved);
  }
  free(moved);
  free(column);
  free(id);
  return status;
}

static int command_log(const char *dir, size_t count, char *const *args,
                       KanbanText *out) {
  if (count < 3) {
    usage(out);
    return EXIT_FAILED;
  }
  char *id = NULL;
  char *column = NULL;
  if (locate(dir, args[1], &id, &column, out) != EXIT_DONE) {
    return EXIT_FAILED;
  }
  char *text = join_words(count, args, 2);
  char *who = card_agent(dir, column, id);
  int ok = text && who && log_line(dir, column, id, who, text) == KANBAN_OK;
  put(out, ok ? "%s/%s\n" : "kanban: log failed\n", column, id);
  free(who);
  free(text);
  free(column);
  free(id);
  return ok ? EXIT_DONE : EXIT_FAILED;
}

static int command_archive(const char *dir, size_t count, char *const *args,
                           KanbanText *out) {
  int days = 30;
  if (count == 2) {
    char *end = NULL;
    long given = strtol(args[1], &end, 10);
    if (!*args[1] || *end || given < 0 || given > 100000) {
      usage(out);
      return EXIT_FAILED;
    }
    days = (int)given;
  } else if (count > 2) {
    usage(out);
    return EXIT_FAILED;
  }
  int moved = kanban_archive(dir, days);
  if (moved < 0) {
    put(out, "kanban: archive failed\n");
    return EXIT_FAILED;
  }
  put(out, "archived %d\n", moved);
  return EXIT_DONE;
}

int kanban_command(const char *dir, size_t count, char *const *args, KanbanText *out) {
  const char *name = count ? args[0] : "";
  if (!strcmp(name, "add")) {
    return command_add(dir, count, args, out);
  }
  if (!strcmp(name, "pick")) {
    return command_pick(dir, count, args, out);
  }
  if (!strcmp(name, "move")) {
    return command_move(dir, count, args, out, NULL);
  }
  if (!strcmp(name, "done")) {
    return command_move(dir, count, args, out, "done");
  }
  if (!strcmp(name, "log")) {
    return command_log(dir, count, args, out);
  }
  if (!strcmp(name, "list")) {
    const char *only = NULL;
    int as_json = 0;
    for (size_t i = 1; i < count; i++) {
      if (!strcmp(args[i], "--json")) {
        as_json = 1;
      } else if (!only) {
        only = args[i];
      } else {
        usage(out);
        return EXIT_FAILED;
      }
    }
    return list_board(dir, only, as_json, out);
  }
  if (!strcmp(name, "archive")) {
    return command_archive(dir, count, args, out);
  }
  usage(out);
  return count && strcmp(name, "help") ? EXIT_FAILED : EXIT_DONE;
}
