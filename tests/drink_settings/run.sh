#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
app="$root/ESP32-S3-Touch-LCD-2.8-Test/main/app"
tests="$root/tests/drink_settings"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/drink-settings-test.XXXXXX")
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
mkdir "$tmp/freertos"
for header in esp_err.h esp_log.h esp_timer.h nvs.h nvs_flash.h freertos/FreeRTOS.h freertos/queue.h freertos/task.h; do
    printf '#include "host_sdk.h"\n' > "$tmp/$header"
done
${CC:-cc} -std=c11 -Wall -Wextra -Werror -pedantic -fsanitize=address,undefined -g -DCONFIG_GUDU_WIFI_LAN=1 \
  -I "$app" -I "$tests" -I "$tmp" \
  "$app/drink_settings.c" "$app/drink_timer_store.c" "$app/drink_fsm.c" "$app/diag_comm.c" "$app/drink_power.c" \
  "$app/drink_clock.c" "$app/drink_intake.c" \
  "$app/drink_confirmation.c" "$app/drink_history.c" "$app/drink_history_nvs.c" "$app/drink_record_date.c" \
  "$tests/test_drink_settings.c" -o "$tmp/test"
"$tmp/test"
