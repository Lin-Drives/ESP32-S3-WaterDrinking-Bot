#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
app="$root/ESP32-S3-Touch-LCD-2.8-Test/main/app"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/drink-power-test.XXXXXX")
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
${CC:-cc} -std=c11 -Wall -Wextra -Werror -pedantic -fsanitize=address,undefined -g \
    -I "$app" "$app/drink_power.c" "$root/tests/drink_power/test_drink_power.c" -o "$tmp/test"
"$tmp/test"
