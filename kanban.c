/* Portable C99 core of the kanban board: a folder of column folders where a
   card is one human-readable text file. Parsing keeps every unknown byte, so
   hand edits and module writes never lose text. Every mutation writes a
   temporary file and renames it over the card, so a reader never sees a
   partial card, and picking a card is a rename, so only one agent wins. */

#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "kanban.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#if defined(__linux__) && !defined(__EMSCRIPTEN__)
#include <sys/syscall.h>
#endif

#ifndef O_BINARY
#define O_BINARY 0
#endif

#define KANBAN_MAX_COLUMNS 64
#define KANBAN_SLUG_BYTES 96
#define KANBAN_RENAME_NOREPLACE 1

static char *join_path(const char *dir, const char *name) {
  size_t bytes = strlen(dir) + 1 + strlen(name) + 1;
  char *path = malloc(bytes);
  if (!path) {
    return NULL;
  }
  snprintf(path, bytes, "%s/%s", dir, name);
  return path;
}

static char *card_path(const char *dir, const char *column, const char *id) {
  size_t dir_bytes = strlen(dir);
  size_t column_bytes = strlen(column);
  size_t id_bytes = strlen(id) + 1;
  char *path = malloc(dir_bytes + 1 + column_bytes + 1 + id_bytes);
  if (!path) {
    return NULL;
  }
  memcpy(path, dir, dir_bytes);
  path[dir_bytes] = '/';
  char *name = path + dir_bytes + 1;
  memcpy(name, column, column_bytes);
  name[column_bytes] = '/';
  memcpy(name + column_bytes + 1, id, id_bytes);
  return path;
}

static char *copy_text(const char *text) {
  if (!text) {
    return NULL;
  }
  size_t bytes = strlen(text) + 1;
  char *copy = malloc(bytes);
  if (copy) {
    memcpy(copy, text, bytes);
  }
  return copy;
}

static char *copy_bytes(const char *start, size_t bytes) {
  char *copy = malloc(bytes + 1);
  if (copy) {
    memcpy(copy, start, bytes);
    copy[bytes] = 0;
  }
  return copy;
}

static int ends_with_txt(const char *name) {
  size_t bytes = strlen(name);
  return bytes > 4 && !strcmp(name + bytes - 4, ".txt");
}

/* ---- Files ---- */

static int read_file(const char *path, char **out) {
  *out = NULL;
  int file = open(path, O_RDONLY | O_BINARY);
  if (file < 0) {
    return KANBAN_ERROR;
  }
  size_t used = 0, capacity = 8192;
  char *text = malloc(capacity);
  while (text) {
    ssize_t count = read(file, text + used, capacity - used - 1);
    if (count == 0) {
      text[used] = 0;
      *out = text;
      close(file);
      return KANBAN_OK;
    }
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    used += (size_t)count;
    if (capacity - used == 1) {
      if (capacity > SIZE_MAX / 2) {
        break;
      }
      char *grown = realloc(text, capacity * 2);
      if (!grown) {
        break;
      }
      text = grown;
      capacity *= 2;
    }
  }
  close(file);
  free(text);
  return KANBAN_ERROR;
}

static int write_file_atomic(const char *path, const char *data) {
  size_t bytes = strlen(path) + 32;
  char *temporary = malloc(bytes);
  if (!temporary) {
    return KANBAN_ERROR;
  }
  snprintf(temporary, bytes, "%s.%ld.tmp", path, (long)getpid());
  int file = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | O_BINARY, 0666);
  if (file < 0) {
    free(temporary);
    return KANBAN_ERROR;
  }
  size_t length = strlen(data);
  size_t written = 0;
  while (written < length) {
    ssize_t count = write(file, data + written, length - written);
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      break;
    }
    written += (size_t)count;
  }
  int failed = close(file) != 0 || written != length;
  if (failed || rename(temporary, path) != 0) {
    unlink(temporary);
    free(temporary);
    return KANBAN_ERROR;
  }
  free(temporary);
  return KANBAN_OK;
}

static int ensure_dir(const char *path) {
  struct stat info;
  if (stat(path, &info) == 0) {
    return S_ISDIR(info.st_mode) ? KANBAN_OK : KANBAN_ERROR;
  }
  if (mkdir(path, 0777) == 0 || errno == EEXIST) {
    return KANBAN_OK;
  }
  return KANBAN_ERROR;
}

static int path_exists(const char *path) {
  struct stat info;
  return stat(path, &info) == 0;
}

/* Renames FROM to TO without ever replacing an existing TO. Linux and
   Android do this atomically with renameat2; elsewhere the existence check
   and the rename are two steps. Fails with EEXIST when TO exists and with
   ENOENT when FROM is gone. */
static int rename_no_replace(const char *from, const char *to) {
#if defined(__linux__) && !defined(__EMSCRIPTEN__) && defined(SYS_renameat2)
  if (syscall(SYS_renameat2, AT_FDCWD, from, AT_FDCWD, to, KANBAN_RENAME_NOREPLACE) ==
      0) {
    return 0;
  }
  if (errno != EINVAL && errno != ENOSYS) {
    return -1;
  }
#endif
  if (path_exists(to)) {
    errno = EEXIST;
    return -1;
  }
  return rename(from, to);
}

static long long file_mtime_ms(const char *path) {
  struct stat info;
  if (stat(path, &info) != 0) {
    return 0;
  }
  return (long long)info.st_mtim.tv_sec * 1000 + info.st_mtim.tv_nsec / 1000000;
}

void kanban_time_text(char out[32]) {
  time_t now = time(NULL);
  struct tm local;
  if (!localtime_r(&now, &local) || !strftime(out, 32, "%Y-%m-%d %H:%M", &local)) {
    snprintf(out, 32, "%lld", (long long)now);
  }
}

/* ---- Boards ---- */

void kanban_free_board(KanbanBoard *board) {
  if (!board) {
    return;
  }
  free(board->title);
  free(board->profile);
  for (size_t i = 0; i < board->column_count; i++) {
    free(board->columns[i].dir);
    free(board->columns[i].label);
  }
  free(board->columns);
  memset(board, 0, sizeof *board);
}

static int default_board(KanbanBoard *board) {
  static const char *dirs[] = {"todo", "in_progress", "waiting", "done"};
  static const char *labels[] = {"To Do", "In Progress", "Waiting", "Done"};
  board->title = copy_text("Board");
  board->columns = calloc(4, sizeof(KanbanColumn));
  if (!board->title || !board->columns) {
    kanban_free_board(board);
    return KANBAN_ERROR;
  }
  board->column_count = 4;
  for (size_t i = 0; i < 4; i++) {
    board->columns[i].dir = copy_text(dirs[i]);
    board->columns[i].label = copy_text(labels[i]);
  }
  return KANBAN_OK;
}

static const char *skip_spaces(const char *at) {
  while (*at == ' ' || *at == '\t') {
    at++;
  }
  return at;
}

/* columns: todo "To Do" | in_progress "In Progress" limit 5 | done */
static void parse_columns(const char *at, KanbanBoard *board) {
  while (*at && board->column_count < KANBAN_MAX_COLUMNS) {
    at = skip_spaces(at);
    if (*at == '|') {
      at++;
      continue;
    }
    const char *word = at;
    while (*at && *at != ' ' && *at != '\t' && *at != '|') {
      at++;
    }
    if (at == word) {
      break;
    }
    KanbanColumn *column = &board->columns[board->column_count++];
    column->dir = copy_bytes(word, (size_t)(at - word));
    at = skip_spaces(at);
    if (*at == '"') {
      const char *label = ++at;
      while (*at && *at != '"') {
        at++;
      }
      column->label = copy_bytes(label, (size_t)(at - label));
      if (*at == '"') {
        at++;
      }
    }
    at = skip_spaces(at);
    if (!strncmp(at, "limit", 5) && (at[5] == ' ' || at[5] == '\t')) {
      column->limit = atoi(at + 5);
    }
    while (*at && *at != '|') {
      at++;
    }
  }
}

int kanban_read_board(const char *dir, KanbanBoard *board) {
  memset(board, 0, sizeof *board);
  char *path = join_path(dir, "board.txt");
  if (!path) {
    return KANBAN_ERROR;
  }
  char *text = NULL;
  int missing = read_file(path, &text) != KANBAN_OK;
  free(path);
  if (missing) {
    return default_board(board);
  }
  board->title = copy_text("Board");
  board->columns = calloc(KANBAN_MAX_COLUMNS, sizeof(KanbanColumn));
  if (!board->title || !board->columns) {
    free(text);
    kanban_free_board(board);
    return KANBAN_ERROR;
  }
  char *line = text;
  while (*line) {
    char *end = strchr(line, '\n');
    if (end) {
      *end = 0;
      if (end > line && end[-1] == '\r') {
        end[-1] = 0;
      }
    }
    if (!strncmp(line, "title:", 6)) {
      free(board->title);
      board->title = copy_text(skip_spaces(line + 6));
    } else if (!strncmp(line, "profile:", 8)) {
      free(board->profile);
      board->profile = copy_text(skip_spaces(line + 8));
    } else if (!strncmp(line, "columns:", 8)) {
      parse_columns(line + 8, board);
    }
    if (!end) {
      break;
    }
    line = end + 1;
  }
  free(text);
  if (board->column_count == 0) {
    free(board->columns);
    board->columns = NULL;
    char *title = board->title;
    char *profile = board->profile;
    board->title = NULL;
    board->profile = NULL;
    if (default_board(board) != KANBAN_OK) {
      free(title);
      free(profile);
      return KANBAN_ERROR;
    }
    free(board->title);
    board->title = title;
    board->profile = profile;
    return KANBAN_OK;
  }
  for (size_t i = 0; i < board->column_count; i++) {
    if (!board->columns[i].label) {
      board->columns[i].label = copy_text(board->columns[i].dir);
    }
  }
  return KANBAN_OK;
}

#if defined(__linux__) && !defined(__EMSCRIPTEN__) && !defined(__ANDROID__)
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>

extern char **environ;

/* The folder that holds a board folder: "a/b/.kanban" -> "a/b". */
static char *board_parent(const char *dir) {
  char *parent = copy_text(dir);
  if (!parent) {
    return NULL;
  }
  size_t bytes = strlen(parent);
  while (bytes > 1 && parent[bytes - 1] == '/') {
    parent[--bytes] = 0;
  }
  char *slash = strrchr(parent, '/');
  if (!slash) {
    strcpy(parent, ".");
  } else if (slash == parent) {
    parent[1] = 0;
  } else {
    *slash = 0;
  }
  return parent;
}

/* The git directory of the work tree that contains FOLDER, following a
   .git file (submodules and worktrees); NULL outside a repository. */
static char *git_dir_for(const char *folder) {
  char *at = realpath(folder, NULL);
  while (at) {
    char *dotgit = join_path(at, ".git");
    struct stat info;
    if (dotgit && stat(dotgit, &info) == 0) {
      char *found = NULL;
      char *text = NULL;
      if (S_ISDIR(info.st_mode)) {
        found = dotgit;
        dotgit = NULL;
      } else if (read_file(dotgit, &text) == KANBAN_OK &&
                 !strncmp(text, "gitdir:", 7)) {
        char *value = (char *)skip_spaces(text + 7);
        value[strcspn(value, "\r\n")] = 0;
        found = value[0] == '/' ? copy_text(value) : join_path(at, value);
      }
      free(text);
      free(dotgit);
      free(at);
      return found;
    }
    free(dotgit);
    char *slash = strrchr(at, '/');
    if (!slash || slash == at) {
      break;
    }
    *slash = 0;
  }
  free(at);
  return NULL;
}

/* Runs `git -C FOLDER check-ignore -q .kanban/`: 0 when ignored, 1 when
   not, anything else when git is missing or fails. */
static int git_ignores_board(const char *folder) {
  posix_spawn_file_actions_t actions;
  if (posix_spawn_file_actions_init(&actions) != 0) {
    return -1;
  }
  posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
  posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
  char *argv[] = {"git", "-C", (char *)folder, "check-ignore", "-q", ".kanban/", NULL};
  pid_t child = 0;
  int failed = posix_spawnp(&child, "git", &actions, NULL, argv, environ);
  posix_spawn_file_actions_destroy(&actions);
  int status = 0;
  if (failed || waitpid(child, &status, 0) != child || !WIFEXITED(status)) {
    return -1;
  }
  return WEXITSTATUS(status);
}

/* Keeps a new board out of git: when the folder is in a work tree that does
   not ignore .kanban/ yet, adds it to that repository's local, untracked
   info/exclude. A tracked .gitignore is never touched. */
static void exclude_board(const char *dir) {
  char *folder = board_parent(dir);
  char *git_dir = folder ? git_dir_for(folder) : NULL;
  if (!git_dir || git_ignores_board(folder) != 1) {
    free(git_dir);
    free(folder);
    return;
  }
  char *info = join_path(git_dir, "info");
  char *exclude =
      info && ensure_dir(info) == KANBAN_OK ? join_path(info, "exclude") : NULL;
  char *text = NULL;
  if (exclude && read_file(exclude, &text) != KANBAN_OK) {
    text = copy_text("");
  }
  if (exclude && text) {
    size_t bytes = strlen(text);
    size_t total = bytes + 16;
    char *updated = malloc(total);
    if (updated) {
      snprintf(updated, total, "%s%s.kanban/\n", text,
               bytes && text[bytes - 1] != '\n' ? "\n" : "");
      write_file_atomic(exclude, updated);
      free(updated);
    }
  }
  free(text);
  free(exclude);
  free(info);
  free(git_dir);
  free(folder);
}
#else
static void exclude_board(const char *dir) {
  (void)dir;
}
#endif

int kanban_create_board(const char *dir, const char *title) {
  if (ensure_dir(dir) != KANBAN_OK) {
    return KANBAN_ERROR;
  }
  char *path = join_path(dir, "board.txt");
  if (!path) {
    return KANBAN_ERROR;
  }
  int result = KANBAN_OK;
  if (!path_exists(path)) {
    static const char columns[] = "columns: todo \"To Do\" | in_progress "
                                  "\"In Progress\" | waiting \"Waiting\" | "
                                  "done \"Done\"\n";
    size_t bytes = strlen(title) + sizeof columns + 16;
    char *text = malloc(bytes);
    result = text ? KANBAN_OK : KANBAN_ERROR;
    if (text) {
      snprintf(text, bytes, "title: %s\n%s", title, columns);
      result = write_file_atomic(path, text);
      free(text);
    }
  }
  free(path);
  KanbanBoard board;
  if (result != KANBAN_OK || kanban_read_board(dir, &board) != KANBAN_OK) {
    return KANBAN_ERROR;
  }
  for (size_t i = 0; i < board.column_count && result == KANBAN_OK; i++) {
    char *folder = join_path(dir, board.columns[i].dir);
    result = folder ? ensure_dir(folder) : KANBAN_ERROR;
    free(folder);
  }
  kanban_free_board(&board);
  if (result == KANBAN_OK) {
    exclude_board(dir);
  }
  return result;
}

const KanbanColumn *kanban_board_column(const KanbanBoard *board, const char *dir) {
  for (size_t i = 0; i < board->column_count; i++) {
    if (board->columns[i].dir && !strcmp(board->columns[i].dir, dir)) {
      return &board->columns[i];
    }
  }
  return NULL;
}

/* ---- Card title lines ---- */

void kanban_free_card_fields(KanbanCard *card) {
  if (!card) {
    return;
  }
  for (size_t i = 0; i < card->tag_count; i++) {
    free(card->tags[i]);
  }
  free(card->tags);
  for (size_t i = 0; i < card->field_count; i++) {
    free(card->field_keys[i]);
    free(card->field_values[i]);
  }
  free(card->field_keys);
  free(card->field_values);
  free(card->title);
  free(card->project);
  free(card->agent);
  free(card->due);
  card->tags = NULL;
  card->tag_count = 0;
  card->field_keys = NULL;
  card->field_values = NULL;
  card->field_count = 0;
  card->title = NULL;
  card->project = NULL;
  card->agent = NULL;
  card->due = NULL;
  card->priority = 0;
}

void kanban_free_card(KanbanCard *card) {
  if (!card) {
    return;
  }
  kanban_free_card_fields(card);
  for (size_t i = 0; i < card->log_count; i++) {
    free(card->log[i]);
  }
  free(card->log);
  free(card->raw);
  free(card->id);
  free(card->column);
  free(card->body);
  memset(card, 0, sizeof *card);
}

static int push_text(char ***items, size_t *count, char *text) {
  if (!text) {
    return KANBAN_ERROR;
  }
  char **grown = realloc(*items, (*count + 1) * sizeof(char *));
  if (!grown) {
    free(text);
    return KANBAN_ERROR;
  }
  *items = grown;
  grown[(*count)++] = text;
  return KANBAN_OK;
}

static void push_field(KanbanCard *card, const char *key, size_t key_bytes,
                       const char *value, size_t value_bytes) {
  size_t count = card->field_count;
  if (push_text(&card->field_keys, &count, copy_bytes(key, key_bytes)) != KANBAN_OK) {
    return;
  }
  if (push_text(&card->field_values, &card->field_count,
                copy_bytes(value, value_bytes)) != KANBAN_OK) {
    free(card->field_keys[count - 1]);
  }
}

static void append_title_word(KanbanCard *card, size_t *length, size_t *capacity,
                              const char *word, size_t bytes) {
  size_t used = *length;
  size_t required = used + (used ? 1 : 0) + bytes + 1;
  if (required > *capacity) {
    size_t next = *capacity ? *capacity : 32;
    while (next < required) {
      next *= 2;
    }
    char *grown = realloc(card->title, next);
    if (!grown) {
      return;
    }
    card->title = grown;
    *capacity = next;
  }
  if (used) {
    card->title[used++] = ' ';
  }
  memcpy(card->title + used, word, bytes);
  *length = used + bytes;
  card->title[*length] = 0;
}

static void replace_text(char **slot, const char *start, size_t bytes) {
  free(*slot);
  *slot = copy_bytes(start, bytes);
}

void kanban_parse_title(const char *line, KanbanCard *card) {
  memset(card, 0, sizeof *card);
  const char *at = line;
  size_t title_length = 0, title_capacity = 0;
  for (;;) {
    at = skip_spaces(at);
    const char *start = at;
    while (*at && *at != ' ' && *at != '\t' && *at != '\r' && *at != '\n') {
      at++;
    }
    size_t bytes = (size_t)(at - start);
    if (bytes == 0) {
      break;
    }
    const char *colon = memchr(start, ':', bytes);
    if (start[0] == '+' && bytes > 1) {
      replace_text(&card->project, start + 1, bytes - 1);
    } else if (start[0] == '@' && bytes > 1) {
      replace_text(&card->agent, start + 1, bytes - 1);
    } else if (start[0] == '#' && bytes > 1) {
      push_text(&card->tags, &card->tag_count, copy_bytes(start + 1, bytes - 1));
    } else if (start[0] == '!' && bytes == 2 && start[1] >= '1' && start[1] <= '3') {
      card->priority = start[1] - '0';
    } else if (colon && colon != start && colon + 1 < start + bytes) {
      size_t key_bytes = (size_t)(colon - start);
      size_t value_bytes = bytes - key_bytes - 1;
      if (key_bytes == 3 && !strncmp(start, "due", 3)) {
        replace_text(&card->due, colon + 1, value_bytes);
      } else {
        push_field(card, start, key_bytes, colon + 1, value_bytes);
      }
    } else {
      append_title_word(card, &title_length, &title_capacity, start, bytes);
    }
  }
}

/* ---- Card files ---- */

/* The exact layout of a card file. head, body_part and log_body point into
   raw; split_card puts NUL terminators where the newline after the title and
   the "## Log" marker were, and rebuild_raw writes both back, so a rebuild
   of unchanged parts reproduces the original bytes. */
typedef struct {
  char *raw;
  char *head;
  char *body_part;
  char *log_body;
  int has_newline;
  int has_log;
} KanbanParts;

static int log_marker_at(const char *at) {
  if (strncmp(at, "## Log", 6)) {
    return 0;
  }
  char after = at[6];
  return after == 0 || after == '\n' || after == '\r' || after == ' ';
}

static void split_card(KanbanParts *parts) {
  parts->head = parts->raw;
  parts->body_part = parts->raw + strlen(parts->raw);
  parts->log_body = NULL;
  parts->has_log = 0;
  char *rest = strchr(parts->raw, '\n');
  if (!rest) {
    return;
  }
  *rest++ = 0;
  parts->has_newline = 1;
  parts->body_part = rest;
  char *marker = log_marker_at(rest) ? rest : NULL;
  for (char *scan = rest; !marker && (scan = strstr(scan, "\n## Log")); scan++) {
    if (log_marker_at(scan + 1)) {
      marker = scan + 1;
    }
  }
  if (marker) {
    *marker = 0;
    parts->log_body = marker + 6;
    parts->has_log = 1;
  }
}

static int load_parts(const char *path, KanbanParts *parts) {
  memset(parts, 0, sizeof *parts);
  if (read_file(path, &parts->raw) != KANBAN_OK) {
    return KANBAN_ERROR;
  }
  split_card(parts);
  return KANBAN_OK;
}

static void free_parts(KanbanParts *parts) {
  free(parts->raw);
  memset(parts, 0, sizeof *parts);
}

static char *rebuild_raw(const char *head, const char *body_part, const char *log_body,
                         int has_log) {
  size_t head_bytes = strlen(head);
  size_t body_bytes = strlen(body_part);
  size_t log_bytes = has_log && log_body ? strlen(log_body) : 0;
  char *raw = malloc(head_bytes + 1 + body_bytes + 6 + log_bytes + 1);
  if (!raw) {
    return NULL;
  }
  char *out = raw;
  memcpy(out, head, head_bytes);
  out += head_bytes;
  *out++ = '\n';
  memcpy(out, body_part, body_bytes);
  out += body_bytes;
  if (has_log) {
    memcpy(out, "## Log", 6);
    out += 6;
    memcpy(out, log_body ? log_body : "", log_bytes);
    out += log_bytes;
  }
  *out = 0;
  return raw;
}

/* The card text with ENTRY appended to its log. A card without a log gets a
   "## Log" section after its body; a missing trailing newline is added
   before the new line, and no other byte changes. */
static char *raw_with_log_line(const KanbanParts *parts, const char *head,
                               const char *entry) {
  const char *before = parts->has_log ? parts->log_body : parts->body_part;
  size_t head_bytes = strlen(parts->head);
  const char *newline =
      head_bytes && parts->head[head_bytes - 1] == '\r' ? "\r\n" : "\n";
  size_t before_bytes = strlen(before);
  size_t entry_bytes = strlen(entry);
  char *grown = malloc(before_bytes + entry_bytes + 24);
  if (!grown) {
    return NULL;
  }
  memcpy(grown, before, before_bytes);
  size_t at = before_bytes;
  if (at == 0 || grown[at - 1] != '\n') {
    at += (size_t)sprintf(grown + at, "%s", newline);
  }
  if (!parts->has_log) {
    at += (size_t)sprintf(grown + at, "## Log%s", newline);
  }
  memcpy(grown + at, entry, entry_bytes);
  at += entry_bytes;
  at += (size_t)sprintf(grown + at, "%s", newline);
  grown[at] = 0;
  char *raw = parts->has_log ? rebuild_raw(head, parts->body_part, grown, 1)
                             : rebuild_raw(head, grown, NULL, 0);
  free(grown);
  return raw;
}

static void count_checklist(const char *body, KanbanCard *card) {
  const char *line = body;
  while (*line) {
    const char *at = skip_spaces(line);
    if ((at[0] == '-' || at[0] == '*') && at[1] == ' ' && at[2] == '[' &&
        at[4] == ']') {
      if (at[3] == ' ') {
        card->checklist_total++;
      } else if (at[3] == 'x' || at[3] == 'X') {
        card->checklist_total++;
        card->checklist_done++;
      }
    }
    const char *end = strchr(line, '\n');
    if (!end) {
      break;
    }
    line = end + 1;
  }
}

static void read_log_lines(const char *log_body, KanbanCard *card) {
  const char *scan = log_body;
  while (*scan) {
    const char *end = strchr(scan, '\n');
    size_t bytes = end ? (size_t)(end - scan) : strlen(scan);
    if (bytes > 0 && scan[bytes - 1] == '\r') {
      bytes--;
    }
    if (bytes > 0) {
      push_text(&card->log, &card->log_count, copy_bytes(scan, bytes));
    }
    if (!end) {
      break;
    }
    scan = end + 1;
  }
}

int kanban_read_card(const char *dir, const char *column, const char *id,
                     KanbanCard *card) {
  memset(card, 0, sizeof *card);
  char *path = card_path(dir, column, id);
  if (!path) {
    return KANBAN_ERROR;
  }
  KanbanParts parts;
  if (load_parts(path, &parts) != KANBAN_OK) {
    free(path);
    return KANBAN_ERROR;
  }
  long long mtime = file_mtime_ms(path);
  free(path);
  kanban_parse_title(parts.head, card);
  card->mtime_ms = mtime;
  card->id = copy_text(id);
  card->column = copy_text(column);
  card->body = copy_text(parts.body_part);
  card->has_log = parts.has_log;
  count_checklist(parts.body_part, card);
  if (parts.has_log) {
    read_log_lines(parts.log_body, card);
  }
  if (parts.has_newline) {
    parts.body_part[-1] = '\n';
  }
  if (parts.has_log) {
    parts.log_body[-6] = '#';
  }
  card->raw = parts.raw;
  if (!card->id || !card->column || !card->body) {
    kanban_free_card(card);
    return KANBAN_ERROR;
  }
  return KANBAN_OK;
}

static int card_order(const void *left, const void *right) {
  const KanbanCard *a = left;
  const KanbanCard *b = right;
  int pa = a->priority ? a->priority : 4;
  int pb = b->priority ? b->priority : 4;
  if (pa != pb) {
    return pa - pb;
  }
  if (a->due && b->due) {
    int order = strcmp(a->due, b->due);
    if (order) {
      return order;
    }
  } else if (a->due || b->due) {
    return a->due ? -1 : 1;
  }
  if (a->mtime_ms != b->mtime_ms) {
    return a->mtime_ms < b->mtime_ms ? -1 : 1;
  }
  return strcmp(a->id, b->id);
}

void kanban_sort_cards(KanbanCard *cards, size_t count) {
  if (count > 1) {
    qsort(cards, count, sizeof(KanbanCard), card_order);
  }
}

void kanban_free_cards(KanbanCard *cards, size_t count) {
  for (size_t i = 0; i < count; i++) {
    kanban_free_card(&cards[i]);
  }
  free(cards);
}

int kanban_read_column(const char *dir, const char *column, KanbanCard **cards,
                       size_t *count) {
  *cards = NULL;
  *count = 0;
  char *folder = join_path(dir, column);
  DIR *open = folder ? opendir(folder) : NULL;
  free(folder);
  if (!open) {
    return KANBAN_OK;
  }
  size_t capacity = 0;
  struct dirent *entry;
  int result = KANBAN_OK;
  while ((entry = readdir(open)) != NULL) {
    if (entry->d_name[0] == '.' || !ends_with_txt(entry->d_name)) {
      continue;
    }
    if (*count == capacity) {
      size_t grown = capacity ? capacity * 2 : 16;
      KanbanCard *bigger = realloc(*cards, grown * sizeof(KanbanCard));
      if (!bigger) {
        result = KANBAN_ERROR;
        break;
      }
      *cards = bigger;
      capacity = grown;
    }
    /* A card moved away between readdir and open is simply skipped. */
    if (kanban_read_card(dir, column, entry->d_name, &(*cards)[*count]) == KANBAN_OK) {
      (*count)++;
    }
  }
  closedir(open);
  kanban_sort_cards(*cards, *count);
  return result;
}

static size_t column_size(const char *dir, const char *column) {
  char *folder = join_path(dir, column);
  DIR *open = folder ? opendir(folder) : NULL;
  free(folder);
  size_t count = 0;
  if (!open) {
    return 0;
  }
  struct dirent *entry;
  while ((entry = readdir(open)) != NULL) {
    if (entry->d_name[0] != '.' && ends_with_txt(entry->d_name)) {
      count++;
    }
  }
  closedir(open);
  return count;
}

char *kanban_card_id(const char *name) {
  if (ends_with_txt(name)) {
    return copy_text(name);
  }
  size_t bytes = strlen(name) + 5;
  char *id = malloc(bytes);
  if (id) {
    snprintf(id, bytes, "%s.txt", name);
  }
  return id;
}

char *kanban_find_card(const char *dir, const char *id) {
  KanbanBoard board;
  if (kanban_read_board(dir, &board) != KANBAN_OK) {
    return NULL;
  }
  char *found = NULL;
  for (size_t i = 0; i < board.column_count && !found; i++) {
    char *path = card_path(dir, board.columns[i].dir, id);
    if (path && path_exists(path)) {
      found = copy_text(board.columns[i].dir);
    }
    free(path);
  }
  kanban_free_board(&board);
  return found;
}

/* ---- Names ---- */

char *kanban_title_slug(const char *title_text) {
  char *slug = malloc(KANBAN_SLUG_BYTES);
  if (!slug) {
    return NULL;
  }
  size_t used = 0;
  int dash = 1;
  for (const char *at = title_text; *at && used + 1 < KANBAN_SLUG_BYTES; at++) {
    unsigned char ch = (unsigned char)*at;
    if (isalnum(ch)) {
      slug[used++] = (char)tolower(ch);
      dash = 0;
    } else if (!dash) {
      slug[used++] = '-';
      dash = 1;
    }
  }
  while (used > 0 && slug[used - 1] == '-') {
    used--;
  }
  if (used == 0) {
    strcpy(slug, "card");
  } else {
    slug[used] = 0;
  }
  return slug;
}

/* The base name of an id: "mui-in-c.txt" -> "mui-in-c". */
static char *id_base(const char *id) {
  size_t bytes = strlen(id);
  return copy_bytes(id, ends_with_txt(id) ? bytes - 4 : bytes);
}

/* The NUMBER-th candidate name for BASE: base.txt, base-2.txt, ... */
static char *numbered_id(const char *base, int number) {
  size_t bytes = strlen(base) + 24;
  char *id = malloc(bytes);
  if (!id) {
    return NULL;
  }
  if (number < 2) {
    snprintf(id, bytes, "%s.txt", base);
  } else {
    snprintf(id, bytes, "%s-%d.txt", base, number);
  }
  return id;
}

/* Renames FROM_PATH into COLUMN under the first free name for BASE. The
   result is the new id; NULL with errno ENOENT when the source vanished. */
static char *rename_into(const char *dir, const char *column, const char *from_path,
                         const char *base) {
  for (int number = 1; number < 1000; number++) {
    char *id = numbered_id(base, number);
    char *path = id ? card_path(dir, column, id) : NULL;
    if (!path) {
      free(id);
      errno = ENOMEM;
      return NULL;
    }
    int renamed = rename_no_replace(from_path, path);
    int reason = errno;
    free(path);
    if (renamed == 0) {
      return id;
    }
    free(id);
    if (reason != EEXIST) {
      errno = reason;
      return NULL;
    }
  }
  errno = EEXIST;
  return NULL;
}

/* ---- Mutations ---- */

/* Sets the @agent token: the first one is replaced in place, further ones
   are dropped with the space before them, and a line without one gets it
   appended. Every other byte of the title line is kept. */
static char *head_with_agent(const char *head, const char *agent) {
  size_t head_bytes = strlen(head);
  int carriage = head_bytes && head[head_bytes - 1] == '\r';
  size_t bytes = head_bytes + strlen(agent) + 4;
  char *line = malloc(bytes);
  if (!line) {
    return NULL;
  }
  size_t used = 0;
  int replaced = 0;
  const char *at = head;
  const char *end = head + head_bytes - (size_t)carriage;
  while (at < end) {
    const char *gap = at;
    while (at < end && (*at == ' ' || *at == '\t')) {
      at++;
    }
    const char *start = at;
    while (at < end && *at != ' ' && *at != '\t') {
      at++;
    }
    int is_agent = at - start > 1 && start[0] == '@';
    if (is_agent && replaced) {
      continue;
    }
    memcpy(line + used, gap, (size_t)(start - gap));
    used += (size_t)(start - gap);
    if (is_agent) {
      used += (size_t)snprintf(line + used, bytes - used, "@%s", agent);
      replaced = 1;
    } else {
      memcpy(line + used, start, (size_t)(at - start));
      used += (size_t)(at - start);
    }
  }
  if (!replaced) {
    while (used > 0 && (line[used - 1] == ' ' || line[used - 1] == '\t')) {
      used--;
    }
    used += (size_t)snprintf(line + used, bytes - used, " @%s", agent);
  }
  if (carriage) {
    line[used++] = '\r';
  }
  line[used] = 0;
  return line;
}

int kanban_pick(const char *dir, const char *id, const char *from, const char *to,
                const char *agent, const char *when, char **picked_id) {
  *picked_id = NULL;
  KanbanBoard board;
  if (kanban_read_board(dir, &board) != KANBAN_OK) {
    return KANBAN_ERROR;
  }
  const KanbanColumn *target = kanban_board_column(&board, to);
  int limit = target ? target->limit : 0;
  kanban_free_board(&board);
  if (limit > 0 && column_size(dir, to) >= (size_t)limit) {
    return KANBAN_FULL;
  }
  char *to_folder = join_path(dir, to);
  int ready = to_folder && ensure_dir(to_folder) == KANBAN_OK;
  free(to_folder);
  char *from_path = card_path(dir, from, id);
  char *base = id_base(id);
  if (!ready || !from_path || !base) {
    free(from_path);
    free(base);
    return KANBAN_ERROR;
  }
  /* The rename is the whole race: a second picker gets ENOENT. */
  char *new_id = rename_into(dir, to, from_path, base);
  int reason = errno;
  free(from_path);
  free(base);
  if (!new_id) {
    return reason == ENOENT ? KANBAN_TAKEN : KANBAN_ERROR;
  }
  *picked_id = new_id;
  char *path = card_path(dir, to, new_id);
  KanbanParts parts;
  if (!path || load_parts(path, &parts) != KANBAN_OK) {
    free(path);
    return KANBAN_ERROR;
  }
  char stamp[32];
  if (!when || !*when) {
    kanban_time_text(stamp);
    when = stamp;
  }
  size_t entry_bytes = strlen(when) + strlen(agent) + 16;
  char *entry = malloc(entry_bytes);
  char *head = head_with_agent(parts.head, agent);
  char *raw = NULL;
  if (entry && head) {
    snprintf(entry, entry_bytes, "%s %s: picked up", when, agent);
    raw = raw_with_log_line(&parts, head, entry);
  }
  int result = raw ? write_file_atomic(path, raw) : KANBAN_ERROR;
  free(raw);
  free(entry);
  free(head);
  free_parts(&parts);
  free(path);
  return result;
}

char *kanban_move_card(const char *dir, const char *id, const char *from,
                       const char *to) {
  if (!strcmp(from, to)) {
    return copy_text(id);
  }
  char *to_folder = join_path(dir, to);
  int ready = to_folder && ensure_dir(to_folder) == KANBAN_OK;
  free(to_folder);
  char *from_path = card_path(dir, from, id);
  char *base = id_base(id);
  char *moved =
      ready && from_path && base ? rename_into(dir, to, from_path, base) : NULL;
  free(from_path);
  free(base);
  return moved;
}

char *kanban_add_card(const char *dir, const char *column, const char *title_line,
                      const char *body) {
  KanbanCard parsed;
  kanban_parse_title(title_line, &parsed);
  char *slug = kanban_title_slug(parsed.title ? parsed.title : "");
  kanban_free_card_fields(&parsed);
  char *folder = join_path(dir, column);
  int ready = slug && folder && ensure_dir(folder) == KANBAN_OK;
  free(folder);
  size_t body_bytes = body ? strlen(body) : 0;
  size_t bytes = strlen(title_line) + body_bytes + 4;
  char *raw = ready ? malloc(bytes) : NULL;
  if (!raw) {
    free(slug);
    return NULL;
  }
  snprintf(raw, bytes, "%s\n\n%s%s", title_line, body ? body : "",
           body_bytes && body[body_bytes - 1] != '\n' ? "\n" : "");
  /* Write the card under a private name, then claim a free id with a
     no-replace rename so two adds of one title never overwrite each other. */
  char *staging_id = numbered_id(slug, 1);
  size_t staging_bytes = staging_id ? strlen(staging_id) + 32 : 0;
  char *staging = staging_id ? malloc(staging_bytes) : NULL;
  char *id = NULL;
  if (staging) {
    snprintf(staging, staging_bytes, ".%s.%ld.new", staging_id, (long)getpid());
    char *staging_path = card_path(dir, column, staging);
    if (staging_path && write_file_atomic(staging_path, raw) == KANBAN_OK) {
      id = rename_into(dir, column, staging_path, slug);
      if (!id) {
        unlink(staging_path);
      }
    }
    free(staging_path);
  }
  free(staging);
  free(staging_id);
  free(raw);
  free(slug);
  return id;
}

int kanban_append_log(const char *dir, const char *column, const char *id,
                      const char *line) {
  char *path = card_path(dir, column, id);
  KanbanParts parts;
  if (!path || load_parts(path, &parts) != KANBAN_OK) {
    free(path);
    return KANBAN_ERROR;
  }
  char *raw = raw_with_log_line(&parts, parts.head, line);
  int result = raw ? write_file_atomic(path, raw) : KANBAN_ERROR;
  free(raw);
  free_parts(&parts);
  free(path);
  return result;
}

int kanban_set_body(const char *dir, const char *column, const char *id,
                    const char *body) {
  char *path = card_path(dir, column, id);
  KanbanParts parts;
  if (!path || load_parts(path, &parts) != KANBAN_OK) {
    free(path);
    return KANBAN_ERROR;
  }
  /* One blank line after the title, then the new body ending in a newline. */
  size_t head_bytes = strlen(parts.head);
  size_t body_bytes = strlen(body);
  size_t log_bytes = parts.has_log ? strlen(parts.log_body) : 0;
  char *raw = malloc(head_bytes + body_bytes + log_bytes + 10);
  if (raw) {
    memcpy(raw, parts.head, head_bytes);
    char *out = raw + head_bytes;
    *out++ = '\n';
    *out++ = '\n';
    memcpy(out, body, body_bytes);
    out += body_bytes;
    if (body_bytes > 0 && body[body_bytes - 1] != '\n') {
      *out++ = '\n';
    }
    if (parts.has_log) {
      memcpy(out, "## Log", 6);
      memcpy(out + 6, parts.log_body, log_bytes);
      out += 6 + log_bytes;
    }
    *out = 0;
  }
  int result = raw ? write_file_atomic(path, raw) : KANBAN_ERROR;
  free(raw);
  free_parts(&parts);
  free(path);
  return result;
}

char *kanban_set_title(const char *dir, const char *column, const char *id,
                       const char *title_line) {
  char *path = card_path(dir, column, id);
  KanbanParts parts;
  if (!path || load_parts(path, &parts) != KANBAN_OK) {
    free(path);
    return NULL;
  }
  char *raw = rebuild_raw(title_line, parts.body_part, parts.log_body, parts.has_log);
  free_parts(&parts);
  if (!raw || write_file_atomic(path, raw) != KANBAN_OK) {
    free(raw);
    free(path);
    return NULL;
  }
  free(raw);
  KanbanCard parsed;
  kanban_parse_title(title_line, &parsed);
  char *slug = kanban_title_slug(parsed.title ? parsed.title : "");
  kanban_free_card_fields(&parsed);
  char *same = slug ? numbered_id(slug, 1) : NULL;
  char *base = id_base(id);
  char *new_id = NULL;
  /* The file keeps its name when only fields changed or when the name is
     already the slug with a -N suffix. */
  int keep = !slug || !same || !base || !strcmp(same, id) ||
             (!strncmp(base, slug, strlen(slug)) && base[strlen(slug)] == '-' &&
              strspn(base + strlen(slug) + 1, "0123456789") ==
                  strlen(base + strlen(slug) + 1) &&
              base[strlen(slug) + 1] != 0);
  if (keep) {
    new_id = copy_text(id);
  } else {
    new_id = rename_into(dir, column, path, slug);
    if (!new_id) {
      new_id = copy_text(id);
    }
  }
  free(base);
  free(same);
  free(slug);
  free(path);
  return new_id;
}

int kanban_archive(const char *dir, int days) {
  char *done_dir = join_path(dir, "done");
  char *archive_dir = join_path(dir, "archive");
  if (!done_dir || !archive_dir || ensure_dir(archive_dir) != KANBAN_OK) {
    free(done_dir);
    free(archive_dir);
    return KANBAN_ERROR;
  }
  free(archive_dir);
  DIR *folder = opendir(done_dir);
  if (!folder) {
    free(done_dir);
    return 0;
  }
  long long cutoff = (long long)time(NULL) * 1000 - (long long)days * 86400000;
  int moved = 0;
  int failed = 0;
  struct dirent *entry;
  while (!failed && (entry = readdir(folder)) != NULL) {
    if (entry->d_name[0] == '.' || !ends_with_txt(entry->d_name)) {
      continue;
    }
    char *path = join_path(done_dir, entry->d_name);
    char *base = id_base(entry->d_name);
    long long mtime = path ? file_mtime_ms(path) : 0;
    if (!path || !base || mtime == 0) {
      failed = 1;
    } else if (mtime < cutoff) {
      char *archived = rename_into(dir, "archive", path, base);
      if (archived) {
        moved++;
      } else if (errno != ENOENT) {
        failed = 1;
      }
      free(archived);
    }
    free(path);
    free(base);
  }
  closedir(folder);
  free(done_dir);
  return failed ? KANBAN_ERROR : moved;
}
