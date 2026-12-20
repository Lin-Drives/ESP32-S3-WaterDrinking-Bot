#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
app="$root/ESP32-S3-Touch-LCD-2.8-Test/main/app"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"${CC:-cc}" -std=c11 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I"$app" "$root/tests/drink_history/test_history.c" \
    "$app/drink_history.c" "$app/drink_record_date.c" "$app/drink_clock.c" -o "$work/test_history"
"$work/test_history"
