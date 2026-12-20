#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
app="$root/ESP32-S3-Touch-LCD-2.8-Test/main/app"
bin=$(mktemp "${TMPDIR:-/tmp}/drink-record-date-test.XXXXXX")
trap 'rm -f "$bin"' EXIT HUP INT TERM
${CC:-cc} -std=c11 -Wall -Wextra -Werror -pedantic -fsanitize=address,undefined -g \
  -I "$app" "$app/drink_clock.c" "$app/drink_record_date.c" "$app/drink_fsm.c" \
  "$root/tests/drink_record_date/test_drink_record_date.c" -o "$bin"
"$bin"
