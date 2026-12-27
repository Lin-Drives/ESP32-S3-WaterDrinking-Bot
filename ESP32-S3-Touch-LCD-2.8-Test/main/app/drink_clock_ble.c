/** @file
 * @brief NimBLE peripheral and one-slot clock proposal exchange with App.
 */
#include "drink_clock_ble.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "sdkconfig.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char *TAG = "M3.1-ble";
static const ble_uuid128_t service_uuid = BLE_UUID128_INIT(
    0xdd, 0x29, 0x4d, 0x38, 0xbd, 0xd6, 0x6f, 0xa5, 0x5c, 0x4b, 0x99, 0x77, 0xbd, 0x64, 0x0f, 0x3d);
static const ble_uuid128_t calendar_uuid = BLE_UUID128_INIT(
    0xde, 0x29, 0x4d, 0x38, 0xbd, 0xd6, 0x6f, 0xa5, 0x5c, 0x4b, 0x99, 0x77, 0xbd, 0x64, 0x0f, 0x3d);

static portMUX_TYPE mailbox_lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    int64_t deadline_ms;
    int64_t received_ms;
    drink_datetime_t local;
    drink_clock_ble_result_t result;
} mailbox;

static bool started; /* App task only. */
static struct ble_npl_event window_event;
static struct ble_npl_event restart_event; /* Enqueued by the NimBLE task only. */
static uint16_t connection = BLE_HS_CONN_HANDLE_NONE; /* NimBLE task only. */
static int64_t radio_deadline_ms; /* Advertising or connection generation. */

/**
 * @brief Reconcile the current connection and advertising with the requested window.
 */
static void update_radio(void);

/**
 * @brief Serialize a GAP state change with the rest of the NimBLE host work.
 * @param[in] event GAP event delivered to the host task.
 * @param[in] arg Unused callback data.
 * @return Zero to acknowledge the event.
 */
static int gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            connection = event->connect.conn_handle;
        } else {
            radio_deadline_ms = 0;
        }
        update_radio();
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnected reason=%d", event->disconnect.reason);
        connection = BLE_HS_CONN_HANDLE_NONE;
        radio_deadline_ms = 0;
        update_radio();
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        radio_deadline_ms = 0;
        update_radio();
        break;
    default:
        break;
    }
    return 0;
}

/**
 * @brief Accept one well-formed write with response from the current connection.
 * @param[in] conn Connection that submitted the proposal.
 * @param[in] attr_handle Unused characteristic handle.
 * @param[in] context GATT operation and payload.
 * @param[in] arg Unused callback data.
 * @return Zero if staged, or an ATT error code.
 */
static int receive_calendar(uint16_t conn, uint16_t attr_handle,
                            struct ble_gatt_access_ctxt *context, void *arg)
{
    (void)attr_handle;
    (void)arg;
    uint8_t packet[DRINK_CLOCK_PACKET_SIZE];
    uint16_t length;
    if (context->op != BLE_GATT_ACCESS_OP_WRITE_CHR || OS_MBUF_PKTLEN(context->om) != sizeof(packet) ||
        ble_hs_mbuf_to_flat(context->om, packet, sizeof(packet), &length) != 0) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    drink_datetime_t local;
    if (!drink_clock_decode(packet, length, &local)) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;

    int64_t now_ms = esp_timer_get_time() / 1000;
    portENTER_CRITICAL(&mailbox_lock);
    bool accepted = connection == conn && radio_deadline_ms == mailbox.deadline_ms &&
                    now_ms < mailbox.deadline_ms && mailbox.result == DRINK_BLE_WAITING;
    if (accepted) {
        mailbox.local = local;
        mailbox.received_ms = now_ms;
        mailbox.result = DRINK_BLE_PROPOSAL;
    }
    portEXIT_CRITICAL(&mailbox_lock);
    return accepted ? 0 : BLE_ATT_ERR_WRITE_NOT_PERMITTED;
}

static const struct ble_gatt_svc_def services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &service_uuid.u,
        .characteristics = (const struct ble_gatt_chr_def[]){
            {
                .uuid = &calendar_uuid.u,
                .access_cb = receive_calendar,
                .flags = BLE_GATT_CHR_F_WRITE,
            },
            {0},
        },
    },
    {0},
};

/**
 * @brief Report a failed host operation only to the window it was serving.
 * @param[in] deadline_ms Window whose transport failed.
 * @param[in] rc NimBLE result code.
 */
static void report_failure(int64_t deadline_ms, int rc)
{
    ESP_LOGW(TAG, "radio error rc=%d", rc);
    portENTER_CRITICAL(&mailbox_lock);
    if (mailbox.deadline_ms == deadline_ms && mailbox.result == DRINK_BLE_WAITING) {
        mailbox.result = DRINK_BLE_FAILED;
    }
    portEXIT_CRITICAL(&mailbox_lock);
}

/**
 * @brief Stop old radio activity and advertise only for the remaining window.
 */
static void update_radio(void)
{
    if (!ble_hs_synced()) return;

    portENTER_CRITICAL(&mailbox_lock);
    int64_t deadline_ms = mailbox.deadline_ms;
    drink_clock_ble_result_t result = mailbox.result;
    portEXIT_CRITICAL(&mailbox_lock);
    int64_t remaining_ms = deadline_ms - esp_timer_get_time() / 1000;

    if (connection != BLE_HS_CONN_HANDLE_NONE) {
        if (remaining_ms <= 0 || radio_deadline_ms != deadline_ms) {
            int rc = ble_gap_terminate(connection, BLE_ERR_REM_USER_CONN_TERM);
            if (rc != 0 && rc != BLE_HS_EALREADY && rc != BLE_HS_ENOTCONN) {
                ESP_LOGW(TAG, "terminate rc=%d", rc);
            }
        }
        return;
    }
    if (ble_gap_adv_active()) {
        if (remaining_ms > 0 && radio_deadline_ms == deadline_ms && result == DRINK_BLE_WAITING) return;
        int rc = ble_gap_adv_stop();
        if (rc != 0 && rc != BLE_HS_EALREADY) {
            ESP_LOGW(TAG, "stop advertising rc=%d", rc);
            return;
        }
        radio_deadline_ms = 0;
        /* NimBLE requires a separate host event to restart after stopping advertising. */
        if (remaining_ms > 0 && result == DRINK_BLE_WAITING) {
            ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &restart_event);
        }
        return;
    }
    if (remaining_ms <= 0 || result != DRINK_BLE_WAITING) return;

    const struct ble_hs_adv_fields fields = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .uuids128 = &service_uuid,
        .num_uuids128 = 1,
        .uuids128_is_complete = 1,
        .name = (const uint8_t *)"GuDu",
        .name_len = 4,
        .name_is_complete = 1,
    };
    const struct ble_gap_adv_params params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND,
        .disc_mode = BLE_GAP_DISC_MODE_GEN,
        .itvl_min = BLE_GAP_ADV_FAST_INTERVAL2_MIN,
        .itvl_max = BLE_GAP_ADV_FAST_INTERVAL2_MAX,
    };
    uint8_t address_type;
    int rc = ble_hs_util_ensure_addr(0);
    if (rc == 0) rc = ble_hs_id_infer_auto(0, &address_type);
    if (rc == 0) rc = ble_gap_adv_set_fields(&fields);
    if (rc == 0) rc = ble_gap_adv_start(address_type, NULL, (int32_t)remaining_ms, &params, gap_event, NULL);
    if (rc != 0) {
        report_failure(deadline_ms, rc);
        return;
    }
    radio_deadline_ms = deadline_ms;
    ESP_LOGI(TAG, "advertising ms=%lld internal=%u host_stack=%u", (long long)remaining_ms,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
}

/**
 * @brief Apply the latest App window command in the NimBLE task.
 * @param[in] event Unused queue event.
 */
static void window_changed(struct ble_npl_event *event)
{
    (void)event;
    update_radio();
    ESP_LOGI(TAG, "radio adv=%d connected=%d internal=%u host_stack=%u", ble_gap_adv_active(),
             connection != BLE_HS_CONN_HANDLE_NONE,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
}

/**
 * @brief Drop transport connection state after a NimBLE host reset.
 * @param[in] reason NimBLE reset reason.
 */
static void host_reset(int reason)
{
    connection = BLE_HS_CONN_HANDLE_NONE;
    radio_deadline_ms = 0;
    ESP_LOGW(TAG, "host reset rc=%d", reason);
}

/**
 * @brief Run NimBLE's default event queue in the dedicated host task.
 * @param[in] arg Unused task argument.
 */
static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    vTaskDelete(NULL);
}

/**
 * @brief Initialize NimBLE and register the single write-only service once.
 * @return True if the host task started.
 */
static bool start_host(void)
{
    esp_err_t result = nimble_port_init();
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "NimBLE init: %s", esp_err_to_name(result));
        return false;
    }

    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = ble_gatts_count_cfg(services);
    if (rc == 0) rc = ble_gatts_add_svcs(services);
    if (rc == 0) rc = ble_svc_gap_device_name_set("GuDu");
    if (rc == 0) {
        ble_hs_cfg.sync_cb = update_radio;
        ble_hs_cfg.reset_cb = host_reset;
        ble_npl_event_init(&window_event, window_changed, NULL);
        ble_npl_event_init(&restart_event, window_changed, NULL);
        BaseType_t created = xTaskCreatePinnedToCore(host_task, "nimble_host", CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE,
                                                     NULL, configMAX_PRIORITIES - 4, NULL, CONFIG_BT_NIMBLE_PINNED_TO_CORE);
        if (created == pdPASS) return true;
        result = ESP_ERR_NO_MEM;
        ble_npl_event_deinit(&restart_event);
        ble_npl_event_deinit(&window_event);
    }
    ESP_LOGW(TAG, "NimBLE startup rc=%d status=%s", rc, esp_err_to_name(result));
    nimble_port_deinit();
    return false;
}

/**
 * @brief Open the shared proposal slot and notify the NimBLE task.
 * @param[in] deadline_ms Absolute monotonic deadline.
 * @return True when NimBLE accepted the request.
 */
bool drink_clock_ble_open(int64_t deadline_ms)
{
    if (!started) started = start_host();
    if (!started) return false;

    portENTER_CRITICAL(&mailbox_lock);
    mailbox.deadline_ms = deadline_ms;
    mailbox.result = DRINK_BLE_WAITING;
    portEXIT_CRITICAL(&mailbox_lock);
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &window_event);
    return true;
}

/**
 * @brief Block further writes and ask the host to stop radio activity.
 */
void drink_clock_ble_close(void)
{
    if (!started) return;
    portENTER_CRITICAL(&mailbox_lock);
    mailbox.deadline_ms = 0;
    portEXIT_CRITICAL(&mailbox_lock);
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &window_event);
}

/**
 * @brief Read the status and immutable first proposal from the mailbox.
 * @param[out] local First received calendar proposal, if any.
 * @param[out] received_ms Monotonic receipt timestamp, if any.
 * @return Waiting, proposal available, or transport error.
 */
drink_clock_ble_result_t drink_clock_ble_poll(drink_datetime_t *local, int64_t *received_ms)
{
    portENTER_CRITICAL(&mailbox_lock);
    drink_clock_ble_result_t result = mailbox.result;
    if (result == DRINK_BLE_PROPOSAL) {
        *local = mailbox.local;
        *received_ms = mailbox.received_ms;
    }
    portEXIT_CRITICAL(&mailbox_lock);
    return result;
}
