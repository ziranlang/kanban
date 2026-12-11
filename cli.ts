import { argv, env, finish } from "../process/command";
import { zx_kanban_cli } from "./cli.c";
import { command, type CommandResult } from "./kanban";

finish(zx_kanban_cli(command, env("KANBAN_DIR"), argv()) as CommandResult);
