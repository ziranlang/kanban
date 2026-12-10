#ifndef KANBAN_H
#define KANBAN_H

#include <stddef.h>

/* Result codes shared by every mutation. */
enum {
  KANBAN_OK = 0,
  /* The card was already moved: another agent won the pick race. */
  KANBAN_TAKEN = 1,
  /* The target column is at its WIP limit. */
  KANBAN_FULL = 2,
  KANBAN_ERROR = -1
};

typedef struct {
  char *dir;   /* folder name used in paths, e.g. in_progress */
  char *label; /* shown label, e.g. In Progress */
  int limit;   /* WIP limit, 0 = unlimited */
} KanbanColumn;

typedef struct {
  char *title;
  char *profile; /* may be NULL */
  KanbanColumn *columns;
  size_t column_count;
} KanbanBoard;

typedef struct {
  char *raw;    /* the whole file, byte for byte */
  char *id;     /* file name, e.g. mui-in-c.txt */
  char *column; /* column folder the card was read from */
  char *title;  /* title words without fields */
  char *project;
  char *agent;
  char **tags;
  size_t tag_count;
  int priority; /* 0 = none, 1..3 */
  char *due;    /* due: value or NULL */
  char **field_keys;
  char **field_values;
  size_t field_count;
  char *body; /* the bytes between the title line and the log section */
  int checklist_done;
  int checklist_total;
  int has_log;
  char **log; /* log lines, blanks skipped */
  size_t log_count;
  long long mtime_ms;
} KanbanCard;

/* A growable text buffer for command output. */
typedef struct {
  char *data;
  size_t length;
  size_t capacity;
} KanbanText;

/* Boards. A folder without board.txt gets the four default columns. */
/* Creates DIR with a board.txt titled TITLE when it has none, and every
   column folder the board names. An existing board.txt is left untouched.
   Inside a git work tree that does not ignore .kanban/ yet, .kanban/ is
   added to the repository's local info/exclude. */
int kanban_create_board(const char *dir, const char *title);
int kanban_read_board(const char *dir, KanbanBoard *board);
void kanban_free_board(KanbanBoard *board);
const KanbanColumn *kanban_board_column(const KanbanBoard *board, const char *dir);

/* Cards. */
int kanban_read_card(const char *dir, const char *column, const char *id,
                     KanbanCard *card);
void kanban_free_card(KanbanCard *card);
/* Reads every .txt card of a column folder in board order. */
int kanban_read_column(const char *dir, const char *column, KanbanCard **cards,
                       size_t *count);
void kanban_free_cards(KanbanCard *cards, size_t count);
/* Finds the column holding a card; NULL when no board column has it. */
char *kanban_find_card(const char *dir, const char *id);
/* Accepts "mui-in-c" or "mui-in-c.txt" and returns the file name. */
char *kanban_card_id(const char *name);

/* Fills the summary fields of a card from its title line only. */
void kanban_parse_title(const char *line, KanbanCard *card);
void kanban_free_card_fields(KanbanCard *card);
void kanban_sort_cards(KanbanCard *cards, size_t count);
/* File-name base for a title text: lowercase words joined with dashes. */
char *kanban_title_slug(const char *title_text);
/* The local time as "YYYY-MM-DD HH:MM" for log lines. */
void kanban_time_text(char out[32]);

/* Mutations. Every write is a temporary file plus rename, and no move ever
   replaces an existing card: a name taken in the target column gets -2. */
/* Renames the card from FROM into TO, claims it with @agent and logs it.
   KANBAN_TAKEN when another agent moved it first, KANBAN_FULL when TO is at
   its limit. PICKED_ID receives the card's id in TO. A NULL or empty WHEN
   logs the current local time. */
int kanban_pick(const char *dir, const char *id, const char *from, const char *to,
                const char *agent, const char *when, char **picked_id);
/* Returns the malloc'd new id, or NULL when the move failed. */
char *kanban_move_card(const char *dir, const char *id, const char *from,
                       const char *to);
char *kanban_add_card(const char *dir, const char *column, const char *title_line,
                      const char *body);
int kanban_append_log(const char *dir, const char *column, const char *id,
                      const char *line);
int kanban_set_body(const char *dir, const char *column, const char *id,
                    const char *body);
/* Replaces the title line; the file is renamed when the title words change.
   Returns the malloc'd id. */
char *kanban_set_title(const char *dir, const char *column, const char *id,
                       const char *title_line);
/* Moves done/ cards older than the given days into archive/; returns the
   number moved or KANBAN_ERROR. */
int kanban_archive(const char *dir, int days);

/* The command-line tool: ARGS are the words after the program name. Writes
   what to print into OUTPUT and returns the exit status (0 ok, 1 taken or
   full, 2 usage or failure). */
int kanban_command(const char *dir, size_t count, char *const *args,
                   KanbanText *output);
void kanban_text_free(KanbanText *text);

#endif
