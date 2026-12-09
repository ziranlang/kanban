// The kanban command-line tool. The board folder is KANBAN_DIR, or .kanban
// in the current folder; every command is implemented in command.c.

import { print } from "ziran";
import { argv, env, exit } from "../process/process";
import { command } from "./kanban";

const result = command(env("KANBAN_DIR") ?? ".kanban", argv(), 1);
if (result.output.length > 0) {
  print(result.output);
}
exit(result.status);
