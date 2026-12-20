#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
app="$root/ESP32-S3-Touch-LCD-2.8-Test/main/app"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/drink-intake-test.XXXXXX")
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
for header in esp_log.h nvs.h; do
    printf '#include "host_sdk.h"\n' > "$tmp/$header"
done
${CC:-cc} -std=c11 -Wall -Wextra -Werror -pedantic -fsanitize=address,undefined -g \
  -I "$app" -I "$root/tests/drink_settings" -I "$tmp" \
  "$app/drink_intake.c" "$app/drink_history.c" "$app/drink_record_date.c" "$app/drink_clock.c" \
  "$root/tests/drink_intake/test_drink_intake.c" -o "$tmp/test"
"$tmp/test"
