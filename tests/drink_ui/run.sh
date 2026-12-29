#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
project="$root/ESP32-S3-Touch-LCD-2.8-Test"
tests="$root/tests/drink_ui"
lvgl="$project/components/lvgl__lvgl"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/drink-ui-test.XXXXXX")
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
mkdir "$tmp/freertos"
for header in freertos/FreeRTOS.h freertos/queue.h esp_err.h esp_heap_caps.h LVGL_Driver.h; do
    printf '#include "host_ui.h"\n' > "$tmp/$header"
done

cd "$lvgl"
# Vendored LVGL source paths contain no whitespace.
set -- $(find src -name '*.c' -print)
sprites=${GUDU_SPRITES:-1}
width=${DRINK_TEST_PANEL_WIDTH:-240}
height=${DRINK_TEST_PANEL_HEIGHT:-320}
if [ "$sprites" = 1 ]; then
    set -- "$@" "$project/main/ui/gudu_assets.c"
fi
if [ "${GUDU_WIFI_LAN:-0}" = 1 ]; then
    set -- -DCONFIG_GUDU_WIFI_LAN=1 "$@"
fi
${CC:-cc} -std=c11 -O1 -g -fsanitize=address,undefined -DLV_CONF_SKIP -DLV_COLOR_DEPTH=16 -DLV_MEM_SIZE=53248 -DCONFIG_GUDU_SPRITES="$sprites" \
  -DDRINK_TEST_PANEL_WIDTH="$width" -DDRINK_TEST_PANEL_HEIGHT="$height" \
  -I "$lvgl" -I "$project/main/ui" -I "$project/main/app" -I "$tests" \
  -I "$root/tests/drink_settings" -I "$tmp" -I "$project/main/LVGL_Driver" \
  "$tests/test_drink_ui.c" "$project/main/ui/drink_ui_flow.c" "$project/main/ui/gudu.c" \
  "$project/main/ui/drink_font.c" "$project/main/app/drink_fsm.c" "$project/main/app/confirm_guard.c" \
  "$project/main/app/drink_clock.c" \
  "$project/main/app/drink_power.c" \
  "$@" -o "$tmp/test"
"$tmp/test"
