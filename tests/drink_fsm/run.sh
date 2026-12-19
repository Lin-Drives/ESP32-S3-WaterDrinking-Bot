#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
bin=$(mktemp "${TMPDIR:-/tmp}/drink-fsm-test.XXXXXX")
trap 'rm -f "$bin"' EXIT HUP INT TERM
${CC:-cc} -std=c11 -Wall -Wextra -Werror -pedantic -fsanitize=address,undefined -g \
  -I "$root/ESP32-S3-Touch-LCD-2.8-Test/main/app" \
  "$root/ESP32-S3-Touch-LCD-2.8-Test/main/app/drink_fsm.c" \
  "$root/tests/drink_fsm/test_drink_fsm.c" -o "$bin"
"$bin"
