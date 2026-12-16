import { argv, env, finish } from "../process/command";
import { zx_kanban_cli } from "./cli.c";
import { command, type CommandResult } from "./kanban";

/** Run a command with an explicit board directory and argv, including the program name. */
export function run(directory: string | null, words: string[]): CommandResult {
  return zx_kanban_cli(command, directory, words) as CommandResult;
}

export function main() {
  finish(run(env("KANBAN_DIR"), argv()));
}
