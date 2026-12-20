#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
app="$root/ESP32-S3-Touch-LCD-2.8-Test/main/app"
tests="$root/tests/drink_clock"
bin=$(mktemp "${TMPDIR:-/tmp}/drink-clock-test.XXXXXX")
trap 'rm -f "$bin"' EXIT HUP INT TERM
${CC:-cc} -std=c11 -Wall -Wextra -Werror -pedantic -g -fsanitize=address,undefined \
  -I "$app" -I "$tests" "$tests/test_drink_clock.c" "$app/drink_clock.c" "$app/drink_rtc.c" \
  -o "$bin"
"$bin"
