/** @file
 * @brief Run the per-device LAN service and serialize requests to the App.
 */
#include "drink_lan_app.h"

#include <stdatomic.h>
#include <stdio.h>

#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "drink_lan_http.h"
#include "drink_wifi.h"

typedef struct {
    uint32_t sequence;
    esp_err_t result;
    diag_history_page_t history;
} lan_reply_t;

static const char *TAG = "drink_lan";
static char access_code[13];
static atomic_bool code_ready;
static QueueHandle_t replies;
static SemaphoreHandle_t request_lock;
static uint32_t next_sequence;

/**
 * @brief Publish the App reply without waiting for the LAN handler.
 * @param[in] sequence Request identifier.
 * @param[in] result Completed operation status.
 * @param[in] history App-owned page to copy, or NULL.
 */
void drink_lan_app_reply(uint32_t sequence, esp_err_t result, const diag_history_page_t *history)
{
    if (!replies) return;
    lan_reply_t reply = { .sequence = sequence, .result = result };
    if (history) reply.history = *history;
    xQueueOverwrite(replies, &reply);
}

/**
 * @brief Send one request and accept only its bounded, matching response.
 * @param[in,out] request Value copied into the App event queue.
 * @param[out] history Optional history destination.
 * @return App result or transport failure.
 */
static esp_err_t exchange(diag_event_t *request, diag_history_page_t *history)
{
    if (!request_lock || !replies) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(request_lock, 0) != pdTRUE) return ESP_ERR_TIMEOUT;
    if (++next_sequence == 0) ++next_sequence;
    request->sequence = next_sequence;
    request->sent_us = esp_timer_get_time();
    esp_err_t result = ESP_ERR_TIMEOUT;
    TickType_t wait = pdMS_TO_TICKS(DRINK_LAN_REQUEST_TIMEOUT_MS);
    TimeOut_t timeout;
    vTaskSetTimeOutState(&timeout);
    if (xQueueSend(diag_events, request, 0) == pdTRUE) {
        lan_reply_t reply;
        while (xQueueReceive(replies, &reply, wait) == pdTRUE) {
            if (reply.sequence == request->sequence) {
                result = reply.result;
                if (result == ESP_OK && history) *history = reply.history;
                break;
            }
            if (xTaskCheckForTimeOut(&timeout, &wait) == pdTRUE) break;
        }
    }
    xSemaphoreGive(request_lock);
    return result;
}

/**
 * @brief Fetch a bounded read-only history page via the App.
 * @param[in] day_index Local day offset.
 * @param[in] first Zero-based first detail row.
 * @param[out] out Requested page.
 * @return App result or an invalid argument or transport error.
 */
esp_err_t drink_lan_read_history(uint8_t day_index, uint8_t first, diag_history_page_t *out)
{
    if (!out || day_index >= DRINK_RECORD_RECENT_DAYS) return ESP_ERR_INVALID_ARG;
    diag_event_t event = {
        .kind = DIAG_EVENT_LAN_HISTORY,
        .history = { .day_step = (int8_t)day_index, .first = first },
    };
    return exchange(&event, out);
}

/**
 * @brief Submit a validated calendar candidate for local approval.
 * @param[in] local Time reported by the phone.
 * @return App acceptance status or a validation or transport error.
 */
esp_err_t drink_lan_propose_time(drink_datetime_t local)
{
    if (!drink_datetime_valid(local)) return ESP_ERR_INVALID_ARG;
    diag_event_t event = { .kind = DIAG_EVENT_LAN_CLOCK, .lan_clock = local };
    return exchange(&event, NULL);
}

/**
 * @brief Get the session access code for the device UI.
 * @return Stable code or an empty string before the station connects.
 */
const char *drink_lan_access_code(void)
{
    return atomic_load(&code_ready) ? access_code : "";
}

/**
 * @brief Serve one board's phone page while this station has a DHCP address.
 * @param[in] arg Unused task argument.
 */
static void service_worker(void *arg)
{
    (void)arg;
    uint8_t mac[6];
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) {
        ESP_LOGW(TAG, "device identity unavailable");
        vTaskDelete(NULL);
        return;
    }
    char name[18];
    snprintf(name, sizeof(name), "Gudu-%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    uint32_t serving_address = 0;
    for (;;) {
        uint32_t ipv4 = drink_wifi_ipv4();
        if (serving_address && serving_address != ipv4) {
            drink_lan_http_stop();
            serving_address = 0;
        }
        if (ipv4 && !serving_address) {
            if (!atomic_load(&code_ready)) {
                uint8_t random_bytes[6];
                esp_fill_random(random_bytes, sizeof(random_bytes));
                snprintf(access_code, sizeof(access_code), "%02X%02X%02X%02X%02X%02X",
                         random_bytes[0], random_bytes[1], random_bytes[2],
                         random_bytes[3], random_bytes[4], random_bytes[5]);
                atomic_store(&code_ready, true);
            }
            if (drink_lan_http_start(name, access_code) == ESP_OK) serving_address = ipv4;
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

/** @brief Start the optional Wi-Fi station and LAN request service. */
void drink_lan_app_start(void)
{
    replies = xQueueCreate(1, sizeof(lan_reply_t));
    request_lock = xSemaphoreCreateMutex();
    if (!replies || !request_lock || drink_wifi_init() != ESP_OK ||
        xTaskCreate(service_worker, "drink_lan", 3072, NULL, 1, NULL) != pdPASS) {
        ESP_LOGW(TAG, "LAN service unavailable");
        if (replies) vQueueDelete(replies);
        if (request_lock) vSemaphoreDelete(request_lock);
        replies = NULL;
        request_lock = NULL;
    }
}
