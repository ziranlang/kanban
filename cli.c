#include <ziran_value.h>

zx_value zx_kanban_cli(zx_value command, zx_value directory, zx_value words) {
  if (zxv_equal(directory, zxv_null())) {
    directory = zxv_string(".kanban");
  }
  return zxv_call3(command, directory, words, zxv_number(1));
}
