# kanban

The one kanban implementation every Ziran frontend shares, written in C99. A
board is a folder (`<project>/.kanban/`), its columns are folders, and every
card is one human-readable text file that can be edited in any text editor.
The format is described in `plans/2026-12-09-kanban-formats.md` of the Ziran
checkout.

```text
<project>/.kanban/
  board.txt          title:, profile:, columns: dir "Label" | ...
  todo/              one card per file, e.g. mui-in-c.txt
  in_progress/
  waiting/
  done/
```

```text
Explorer port +kryon @glm-ziran-kryon-apps-explorer !2 due:2026-12-20

Port Explorer to Ziran TSX against modules/ui and modules/mui.

- [x] apps/kryon hierarchy
- [ ] places, views and selection

## Log
2026-12-09 21:40 glm-ziran-kryon-apps-explorer: picked up
```

The first line is the title with fields (`+project`, `@agent`, `#tag`,
`!1`-`!3`, `due:date`, any other `key:value`). After a blank line come the
description, `- [ ]` and `- [x]` checklist lines, and the `## Log` history.
A folder without `board.txt` gets the columns `todo`, `in_progress`,
`waiting` and `done`.

## Guarantees

- Every write is a temporary file renamed over the card, so a reader never
  sees a partial card. Bytes the module does not change are kept exactly,
  including CRLF line endings and text it does not understand.
- Moving a card is one `rename()` between column folders, and no move ever
  replaces another card: on Linux and Android it uses `renameat2` with
  `RENAME_NOREPLACE`, and a name taken in the target column gets `-2`, `-3`.
- Picking up a card is the rename from `todo/` to `in_progress/`. When two
  agents race, exactly one rename succeeds; the other reports the card as
  taken.
- Watching uses inotify on the board folder and its column folders (Linux
  and Android) and picks up columns created later. Inside a UI host the
  watch registers its descriptor with the host, so a change wakes the UI
  loop for the frame that polls it and an idle board costs nothing. Other
  hosts, such as the browser, report watching as unsupported.
- Cards in a column are ordered by priority, then due date, then oldest first.

## Layout

- `kanban.c`, `kanban.h`: boards, cards, names and every mutation.
- `command.c`: the command-line tool.
- `native.c`: runtime bindings and the inotify watch.
- `kanban.ts`: the typed entry over the natives; `cli.ts`: the tool's entry.

## TypeScript entry

```ts
import { loadBoard, add, pick, PICKED } from "ziran/kanban/kanban";

const board = loadBoard(".kanban");
const id = add(".kanban", "todo", "mui in C +modules !2", null);
if (id) {
  const result = pick(".kanban", id, "todo", "in_progress", "me");
  if (result.status === PICKED) {
    // result.id is the card's name in in_progress/
  }
}
```

`watch(dir)` returns a handle; `pollWatch(handle, timeoutMs)` returns the
names of the columns that changed, and `"board"` for `board.txt`.

## Command line

```text
kanban add "mui in C +modules !2"     -> todo/mui-in-c.txt
kanban pick mui-in-c @agent           -> in_progress/mui-in-c.txt, or taken
kanban move mui-in-c waiting
kanban log mui-in-c "switch ported"
kanban done mui-in-c
kanban list [column] [--json]
kanban archive [days]
```

To run a command inside an application, import `run` from `ziran/kanban/cli`.
`run(directory, ["kanban", "list", "--json"])` returns `{ status, output }`
without ending the caller. The command entry reads its arguments at startup.

The board folder is `$KANBAN_DIR`, or `.kanban` in the current folder. The
exit status is 0 on success, 1 when a pick is taken,
and 2 for usage errors and failures. Build the tool with
`./ziran build modules/kanban/cli.ts --target native -o build/kanban`.

Build `cli.ts` with `--target web` to run a command in a browser. Supply one
`arg` query parameter per word. For example, open `cli.html?arg=add&arg=First%20card`
then `cli.html?arg=list&arg=--json` on the same origin. The first add creates
the board directory. Its relative files persist in IndexedDB for this page path.
Use HTTPS or localhost so Web Locks can serialize commands across tabs.
