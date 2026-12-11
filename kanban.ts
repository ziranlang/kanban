// Typed kanban entry over the C natives in kanban.c, command.c and native.c.
// A board is a folder, its columns are folders, and every card is one
// human-readable text file that can also be edited by hand.

import { native } from "ziran";

export interface Card {
  id: string;
  column: string;
  title: string;
  project: string | null;
  agent: string | null;
  tags: string[];
  priority: number;
  due: string | null;
  fields: Record<string, string>;
  body: string;
  log: string[];
  mtime: number;
  checklistDone: number;
  checklistTotal: number;
}

export interface Column {
  dir: string;
  label: string;
  cards: Card[];
}

export interface Board {
  dir: string;
  title: string;
  profile: string | null;
  columns: Column[];
}

export interface CardFile {
  card: Card;
  raw: string;
}

export interface CardPlace {
  id: string;
  column: string;
}

export interface PickResult {
  status: number;
  id: string | null;
}

export interface CommandResult {
  status: number;
  output: string;
}

/** Results of pick: won or taken by another agent. */
export const PICKED = 0;
export const TAKEN = 1;
export const FAILED = -1;

/** Reads the whole board, cards in board order; null when DIR is not a
    folder. A folder without board.txt has the four default columns. */
export const loadBoard: (dir: string) => Board | null = native("kanban.load");

/** Creates the board folder, a default board.txt when missing, and every
    column folder; 0 on success. An existing board.txt is kept. */
export const createBoard: (dir: string, title: string) => number =
  native("kanban.create");

/** One card with its file text verbatim; null when it is missing. */
export const readCard: (dir: string, column: string, id: string) => CardFile | null =
  native("kanban.card");

/** Finds the column holding a card name, with or without .txt. */
export const findCard: (dir: string, name: string) => CardPlace | null =
  native("kanban.find");

/** Renames the card from FROM into TO, claims it with @agent and logs it. */
export const pick: (
  dir: string,
  id: string,
  from: string,
  to: string,
  agent: string
) => PickResult = native("kanban.pick");

/** Moves a card between columns; the possibly renamed id, or null. */
export const move: (
  dir: string,
  id: string,
  from: string,
  to: string
) => string | null = native("kanban.move");

/** Adds a card from a title line; the new id, or null. */
export const add: (
  dir: string,
  column: string,
  title: string,
  body: string | null
) => string | null = native("kanban.add");

/** Appends "<time> WHO: TEXT" to the card's log; 0 on success. */
export const appendLog: (
  dir: string,
  column: string,
  id: string,
  who: string,
  text: string
) => number = native("kanban.log");

/** Replaces the description and checklist, keeping the title and log. */
export const setBody: (
  dir: string,
  column: string,
  id: string,
  body: string
) => number = native("kanban.setBody");

/** Replaces the title line; the card's id, renamed when its words change. */
export const setTitle: (
  dir: string,
  column: string,
  id: string,
  title: string
) => string | null = native("kanban.setTitle");

/** Deletes one card file; 0 on success, -1 on failure. */
export const remove: (dir: string, column: string, id: string) => number =
  native("kanban.remove");

/** Moves done/ cards older than DAYS into archive/; the count, or -1. */
export const archive: (dir: string, days: number) => number = native("kanban.archive");

/** Runs one command-line tool command from WORDS[FIRST..], e.g.
    ["pick", "x", "@me"]; prints nothing itself. */
export const command: (dir: string, words: string[], first: number) => CommandResult =
  native("kanban.command");

/** Starts watching the board; a handle, or -1 where watching is unsupported. */
export const watch: (dir: string) => number = native("kanban.watch");

/** Column names that changed since the last poll, and "board" for board.txt. */
export const pollWatch: (handle: number, timeoutMs: number) => string[] =
  native("kanban.pollWatch");

export const unwatch: (handle: number) => void = native("kanban.unwatch");
