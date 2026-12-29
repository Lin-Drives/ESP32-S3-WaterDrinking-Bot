/** @file
 * @brief Join the home LAN and provide a temporary device-initiated setup network.
 */
#include "drink_wifi.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "nvs.h"

#define WIFI_SETUP_PORT 8080
#define WIFI_SETUP_CTRL_PORT 32769
#define WIFI_SETUP_ADDRESS UINT32_C(0xc0a80401)
#define WIFI_SETUP_US INT64_C(180000000)
#define WIFI_CONNECT_US INT64_C(25000000)
#define WIFI_FORM_MAX 384
#define WIFI_SETUP_NONCE_SIZE 17
#define WIFI_SAVE_VERSION 1
#define WIFI_SETUP_REQUEST BIT0
#define WIFI_CANCEL_REQUEST BIT1
#define WIFI_FORM_SUBMIT BIT2
#define WIFI_LINK_UP BIT3
#define WIFI_LINK_DOWN BIT4
#define WIFI_EVENTS (WIFI_SETUP_REQUEST | WIFI_CANCEL_REQUEST | WIFI_FORM_SUBMIT | WIFI_LINK_UP | WIFI_LINK_DOWN)

typedef struct {
    uint8_t version;
    char ssid[33];
    char password[65];
} wifi_credentials_t;

typedef struct {
    char nonce[WIFI_SETUP_NONCE_SIZE];
    int64_t expires_us;
    bool submitted;
} setup_session_t;

typedef struct {
    wifi_credentials_t saved;
    wifi_credentials_t candidate;
    httpd_handle_t server;
    setup_session_t setup;
    char setup_ssid[DRINK_WIFI_SETUP_SSID_SIZE];
    bool radio_active;
    bool testing;
    bool setup_failed;
    drink_wifi_state_t state;
    int64_t deadline_us;
    unsigned retries;
} wifi_worker_t;

static const char *TAG = "drink_wifi";
static portMUX_TYPE status_lock = portMUX_INITIALIZER_UNLOCKED;
static drink_wifi_status_t current_status;
static EventGroupHandle_t events;
static QueueHandle_t submissions;
static esp_netif_t *station;

/**
 * @brief Publish the complete network view atomically for LAN and UI readers.
 * @param[in,out] worker State owned by the Wi-Fi worker.
 * @param[in] state State visible on the device.
 * @param[in] ipv4 Current host-order station address.
 * @param[in] setup_password Optional setup AP password, or NULL outside setup.
 */
static void publish(wifi_worker_t *worker, drink_wifi_state_t state, uint32_t ipv4,
                    const char *setup_password)
{
    drink_wifi_status_t next = {
        .state = state,
        .ipv4 = ipv4,
        .setup_failed = worker->setup_failed,
    };
    if (setup_password) {
        memcpy(next.setup_ssid, worker->setup_ssid, sizeof(next.setup_ssid));
        memcpy(next.setup_password, setup_password, sizeof(next.setup_password));
    }
    worker->state = state;
    portENTER_CRITICAL(&status_lock);
    current_status = next;
    portEXIT_CRITICAL(&status_lock);
}

/**
 * @brief Read a thread-safe copy of the public Wi-Fi status.
 * @param[out] out Receives the current status.
 */
void drink_wifi_status(drink_wifi_status_t *out)
{
    if (out == NULL) return;
    portENTER_CRITICAL(&status_lock);
    *out = current_status;
    portEXIT_CRITICAL(&status_lock);
}

/**
 * @brief Read the leased station address without copying setup credentials.
 * @return Host-order IPv4 or zero before a lease.
 */
uint32_t drink_wifi_ipv4(void)
{
    portENTER_CRITICAL(&status_lock);
    uint32_t ipv4 = current_status.ipv4;
    portEXIT_CRITICAL(&status_lock);
    return ipv4;
}

/**
 * @brief Queue a setup action from the physical UI.
 * @param[in] action Requested worker event bit.
 * @return True when the worker is available for requests.
 */
static bool request(EventBits_t action)
{
    if (!events) return false;
    drink_wifi_status_t status;
    drink_wifi_status(&status);
    if (status.state == DRINK_WIFI_ERROR) return false;
    xEventGroupSetBits(events, action);
    return true;
}

/**
 * @brief Request the temporary setup network from the board UI.
 * @return True if the action was queued.
 */
bool drink_wifi_request_setup(void)
{
    return request(WIFI_SETUP_REQUEST);
}

/**
 * @brief Request a return to the saved station network.
 * @return True if the action was queued.
 */
bool drink_wifi_cancel_setup(void)
{
    return request(WIFI_CANCEL_REQUEST);
}

/**
 * @brief Convert one URI hex digit.
 * @param[in] value ASCII digit to interpret.
 * @return A value from 0 to 15, or -1 for a non-hexadecimal byte.
 */
static int hex_digit(unsigned char value)
{
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

/**
 * @brief Validate the stored or proposed personal-network credentials.
 * @param[in] credentials Candidate credential record.
 * @return True if the SSID and open-network, passphrase or hex key length are supported.
 */
static bool valid_credentials(const wifi_credentials_t *credentials)
{
    size_t ssid = strnlen(credentials->ssid, sizeof(credentials->ssid));
    size_t password = strnlen(credentials->password, sizeof(credentials->password));
    if (credentials->version != WIFI_SAVE_VERSION || ssid == 0 || ssid > 32 ||
        (password != 0 && (password < 8 || password > 64))) return false;
    for (size_t i = 0; i < ssid; ++i) {
        if ((unsigned char)credentials->ssid[i] < 32 || credentials->ssid[i] == 127) return false;
    }
    for (size_t i = 0; i < password; ++i) {
        unsigned char byte = credentials->password[i];
        if (byte < 32 || byte > 126 || (password == 64 && hex_digit(byte) < 0)) return false;
    }
    return true;
}

/**
 * @brief Load any prior credential record without altering NVS.
 * @param[out] credentials Receives validated credentials or an empty record.
 */
static void load_credentials(wifi_credentials_t *credentials)
{
    nvs_handle_t nvs;
    if (nvs_open("drink_wifi", NVS_READONLY, &nvs) != ESP_OK) return;
    size_t length = sizeof(*credentials);
    esp_err_t result = nvs_get_blob(nvs, "sta", credentials, &length);
    nvs_close(nvs);
    if (result != ESP_OK || length != sizeof(*credentials) || !valid_credentials(credentials)) {
        *credentials = (wifi_credentials_t){0};
    }
}

/**
 * @brief Persist new station credentials after the worker obtains a DHCP lease.
 * @param[in] credentials Known-working network credentials.
 * @return A storage result from the ESP-IDF NVS API.
 */
static esp_err_t save_credentials(const wifi_credentials_t *credentials)
{
    nvs_handle_t nvs;
    esp_err_t result = nvs_open("drink_wifi", NVS_READWRITE, &nvs);
    if (result != ESP_OK) return result;
    result = nvs_set_blob(nvs, "sta", credentials, sizeof(*credentials));
    if (result == ESP_OK) result = nvs_commit(nvs);
    nvs_close(nvs);
    return result;
}

/**
 * @brief Decode a URL form value with strict bounds and no embedded NUL.
 * @param[in] source First encoded byte.
 * @param[in] length Number of input bytes in the field.
 * @param[out] output Receives the decoded NUL-terminated text.
 * @param[in] capacity Full output buffer size.
 * @return True if every byte decoded into the destination.
 */
static bool decode_field(const char *source, size_t length, char *output, size_t capacity)
{
    size_t used = 0;
    for (size_t i = 0; i < length; ++i) {
        unsigned char byte = source[i];
        if (byte == '+') {
            byte = ' ';
        } else if (byte == '%') {
            if (length - i < 3) return false;
            int high = hex_digit(source[i + 1]);
            int low = hex_digit(source[i + 2]);
            if (high < 0 || low < 0) return false;
            byte = (unsigned char)(high * 16 + low);
            i += 2;
        }
        if (byte == 0 || used == capacity - 1) return false;
        output[used++] = (char)byte;
    }
    output[used] = '\0';
    return true;
}

/**
 * @brief Extract exactly one SSID, password and nonce from the browser submission.
 * @param[in] body Encoded request, with no embedded NUL.
 * @param[in] nonce Current setup page's nonce.
 * @param[out] credentials Receives the typed candidate when the input is valid.
 * @return True for a valid current-session form.
 */
static bool parse_form(const char *body, const char *nonce, wifi_credentials_t *credentials)
{
    static const char *const keys[] = {"ssid", "password", "nonce"};
    char entered_nonce[WIFI_SETUP_NONCE_SIZE];
    char *const values[] = {credentials->ssid, credentials->password, entered_nonce};
    const size_t capacities[] = {sizeof(credentials->ssid), sizeof(credentials->password), sizeof(entered_nonce)};
    unsigned seen = 0;
    credentials->version = WIFI_SAVE_VERSION;
    while (*body) {
        const char *end = strchr(body, '&');
        if (!end) end = body + strlen(body);
        const char *equals = memchr(body, '=', (size_t)(end - body));
        if (!equals) return false;
        unsigned key;
        for (key = 0; key < sizeof(keys) / sizeof(keys[0]); ++key) {
            size_t len = strlen(keys[key]);
            if ((size_t)(equals - body) == len && memcmp(keys[key], body, len) == 0) break;
        }
        if (key >= sizeof(keys) / sizeof(keys[0]) || (seen & (1U << key)) ||
            !decode_field(equals + 1, (size_t)(end - equals - 1), values[key], capacities[key])) return false;
        seen |= 1U << key;
        body = *end ? end + 1 : end;
    }
    return seen == 7 && strcmp(nonce, entered_nonce) == 0 && valid_credentials(credentials);
}

/**
 * @brief Allow setup requests only at the access point's local IPv4 address.
 * @param[in] request Current HTTP request.
 * @return True for a live setup session reached through its AP address.
 */
static bool is_setup_socket(httpd_req_t *request)
{
    const setup_session_t *setup = request->user_ctx;
    if (esp_timer_get_time() >= setup->expires_us) return false;
    struct sockaddr_storage address = {0};
    socklen_t length = sizeof(address);
    if (getsockname(httpd_req_to_sockfd(request), (struct sockaddr *)&address, &length) != 0) return false;
    if (address.ss_family == AF_INET) {
        const struct sockaddr_in *ip = (const struct sockaddr_in *)&address;
        return ntohl(ip->sin_addr.s_addr) == WIFI_SETUP_ADDRESS;
    }
#if CONFIG_LWIP_IPV6
    if (address.ss_family == AF_INET6) {
        const struct sockaddr_in6 *ip = (const struct sockaddr_in6 *)&address;
        uint32_t ipv4;
        memcpy(&ipv4, ip->sin6_addr.s6_addr + 12, sizeof(ipv4));
        return IN6_IS_ADDR_V4MAPPED(&ip->sin6_addr) && ntohl(ipv4) == WIFI_SETUP_ADDRESS;
    }
#endif
    return false;
}

/**
 * @brief Render the temporary phone setup page without exposing network credentials.
 * @param[in] request Current HTTP request.
 * @return Result of sending the page or rejecting a non-AP request.
 */
static esp_err_t get_setup(httpd_req_t *request)
{
    if (!is_setup_socket(request)) return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "Setup unavailable");
    const setup_session_t *setup = request->user_ctx;
    char page[1024];
    int length = snprintf(page, sizeof(page),
                          "<!doctype html><html lang=\"zh-CN\"><meta charset=\"utf-8\">"
                          "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
                          "<title>咕嘟连接 Wi-Fi</title><style>body{font:17px sans-serif;max-width:28rem;margin:3rem auto;"
                          "padding:0 1rem}label,input,button{display:block;width:100%%;box-sizing:border-box}"
                          "input,button{font:inherit;margin:.4rem 0 1rem;padding:.55rem}</style>"
                          "<h1>咕嘟连接 Wi-Fi</h1><p>填写手机平时使用的 2.4 GHz Wi-Fi。</p>"
                          "<form action=\"/\" method=\"post\" autocomplete=\"off\">"
                          "<input type=\"hidden\" name=\"nonce\" value=\"%s\">"
                          "<label>Wi-Fi 名称<input name=\"ssid\" required maxlength=\"32\" autocapitalize=\"none\"></label>"
                          "<label>Wi-Fi 密码<input name=\"password\" type=\"password\" maxlength=\"64\"></label>"
                          "<button type=\"submit\">连接</button></form></html>", setup->nonce);
    if (length < 0 || (size_t)length >= sizeof(page)) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Page unavailable");
    }
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(request, "Referrer-Policy", "no-referrer");
    return httpd_resp_send(request, page, length);
}

/**
 * @brief Submit one validated request to the radio worker.
 * @param[in] request Current HTTP request.
 * @return Result of replying to the phone.
 */
static esp_err_t post_setup(httpd_req_t *request)
{
    setup_session_t *setup = request->user_ctx;
    if (!is_setup_socket(request)) return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "Setup unavailable");
    if (setup->submitted) return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Already submitted");
    if (request->content_len == 0 || request->content_len > WIFI_FORM_MAX) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid form length");
    }
    const char type[] = "application/x-www-form-urlencoded";
    char actual_type[64];
    if (httpd_req_get_hdr_value_str(request, "Content-Type", actual_type, sizeof(actual_type)) != ESP_OK ||
        strncmp(actual_type, type, sizeof(type) - 1) != 0 ||
        (actual_type[sizeof(type) - 1] != '\0' && actual_type[sizeof(type) - 1] != ';')) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid form type");
    }
    char body[WIFI_FORM_MAX + 1];
    size_t received = 0;
    int64_t stop_us = esp_timer_get_time() + 3000000;
    while (received < request->content_len) {
        int size = httpd_req_recv(request, body + received, request->content_len - received);
        if (size <= 0 || esp_timer_get_time() >= stop_us) return ESP_FAIL;
        received += (size_t)size;
    }
    body[received] = '\0';
    wifi_credentials_t credentials = {0};
    if (esp_timer_get_time() >= setup->expires_us || memchr(body, '\0', received) ||
        !parse_form(body, setup->nonce, &credentials)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid Wi-Fi details or expired page");
    }
    if (xQueueSend(submissions, &credentials, 0) != pdPASS) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Setup busy");
    }
    setup->submitted = true;
    httpd_resp_set_status(request, "202 Accepted");
    httpd_resp_set_type(request, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    esp_err_t result = httpd_resp_sendstr(request, "咕嘟正在测试 Wi-Fi。请查看咕嘟屏幕，并让手机切回原 Wi-Fi。");
    xEventGroupSetBits(events, WIFI_FORM_SUBMIT);
    return result;
}

/**
 * @brief Start the setup HTTP server on its separate ports.
 * @param[in,out] worker Owns both the HTTP server handle and the active session.
 * @return Start or handler registration result.
 */
static esp_err_t start_setup_server(wifi_worker_t *worker)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = WIFI_SETUP_PORT;
    config.ctrl_port = WIFI_SETUP_CTRL_PORT;
    config.max_open_sockets = 3;
    config.recv_wait_timeout = 2;
    config.send_wait_timeout = 2;
    config.stack_size = 4608;
    const httpd_uri_t get = {.uri = "/", .method = HTTP_GET, .handler = get_setup, .user_ctx = &worker->setup};
    const httpd_uri_t post = {.uri = "/", .method = HTTP_POST, .handler = post_setup, .user_ctx = &worker->setup};
    esp_err_t result = httpd_start(&worker->server, &config);
    if (result == ESP_OK) result = httpd_register_uri_handler(worker->server, &get);
    if (result == ESP_OK) result = httpd_register_uri_handler(worker->server, &post);
    return result;
}

/**
 * @brief Stop any setup server and disconnect the currently active Wi-Fi mode.
 * @param[in,out] worker Owns the server and radio state.
 */
static void stop_network(wifi_worker_t *worker)
{
    if (worker->server != NULL) {
        httpd_stop(worker->server);
        worker->server = NULL;
    }
    if (worker->radio_active) {
        esp_wifi_stop();
        worker->radio_active = false;
    }
    xEventGroupClearBits(events, WIFI_LINK_UP | WIFI_LINK_DOWN);
}

/**
 * @brief Open a WPA2 setup AP and arm the absolute setup deadline.
 * @param[in,out] worker Owns the radio and provisioning state.
 * @return Result of switching to AP mode and starting the HTTP form.
 */
static esp_err_t start_setup(wifi_worker_t *worker)
{
    static const char hex[] = "0123456789abcdef";
    stop_network(worker);
    xQueueReset(submissions);
    char password[DRINK_WIFI_SETUP_PASSWORD_SIZE] = {0};
    wifi_config_t config = {0};
    config.ap.ssid_len = (uint8_t)strlen(worker->setup_ssid);
    memcpy(config.ap.ssid, worker->setup_ssid, config.ap.ssid_len);
    config.ap.authmode = WIFI_AUTH_WPA2_PSK;
    config.ap.channel = 1;
    config.ap.max_connection = 1;
    esp_err_t result = esp_wifi_set_mode(WIFI_MODE_STA);
    if (result != ESP_OK) return result;
    /* Start RF as an unassociated station so no AP is advertised before its key is set. */
    result = esp_wifi_start();
    if (result != ESP_OK) return result;
    worker->radio_active = true;
    const uint32_t password_range = UINT32_C(100000000);
    const uint32_t sampling_limit = UINT32_MAX - UINT32_MAX % password_range;
    uint32_t random_value;
    do {
        random_value = esp_random();
    } while (random_value >= sampling_limit);
    snprintf(password, sizeof(password), "%08lu", (unsigned long)(random_value % password_range));
    worker->setup = (setup_session_t){0};
    for (unsigned i = 0; i < sizeof(worker->setup.nonce) - 1; ++i) {
        worker->setup.nonce[i] = hex[esp_random() & 15U];
    }
    stop_network(worker);
    memcpy(config.ap.password, password, sizeof(password));
    result = esp_wifi_set_mode(WIFI_MODE_AP);
    if (result == ESP_OK) result = esp_wifi_set_config(WIFI_IF_AP, &config);
    if (result == ESP_OK) result = esp_wifi_start();
    if (result == ESP_OK) {
        worker->radio_active = true;
        worker->setup.expires_us = esp_timer_get_time() + WIFI_SETUP_US;
    }
    if (result == ESP_OK) result = start_setup_server(worker);
    if (result == ESP_OK) {
        worker->deadline_us = worker->setup.expires_us;
        publish(worker, DRINK_WIFI_SETUP, 0, password);
    }
    return result;
}

/**
 * @brief Start one station association attempt with saved or proposed credentials.
 * @param[in,out] worker Owns radio scheduling and credentials.
 * @param[in] credentials Connection details selected by the worker.
 * @return Result of configuring and starting the association.
 */
static esp_err_t start_station(wifi_worker_t *worker, const wifi_credentials_t *credentials)
{
    wifi_config_t config = {0};
    memcpy(config.sta.ssid, credentials->ssid, strlen(credentials->ssid));
    memcpy(config.sta.password, credentials->password, strlen(credentials->password));
    config.sta.threshold.authmode = credentials->password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    config.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    stop_network(worker);
    esp_err_t result = esp_wifi_set_mode(WIFI_MODE_STA);
    if (result == ESP_OK) result = esp_wifi_set_config(WIFI_IF_STA, &config);
    if (result == ESP_OK) result = esp_wifi_start();
    if (result != ESP_OK) return result;
    worker->radio_active = true;
    result = esp_wifi_connect();
    if (result == ESP_OK) {
        worker->deadline_us = esp_timer_get_time() + WIFI_CONNECT_US;
        publish(worker, worker->testing ? DRINK_WIFI_TESTING : DRINK_WIFI_CONNECTING, 0, NULL);
    }
    return result;
}

/**
 * @brief Schedule the next saved-network attempt, applying bounded backoff.
 * @param[in,out] worker Owns retry scheduling and public state.
 */
static void backoff(wifi_worker_t *worker)
{
    stop_network(worker);
    if (worker->retries < 5) ++worker->retries;
    int64_t seconds = (INT64_C(1) << worker->retries) - 1;
    if (seconds > 30) seconds = 30;
    worker->deadline_us = esp_timer_get_time() + seconds * 1000000;
    publish(worker, DRINK_WIFI_BACKOFF, 0, NULL);
}

/**
 * @brief Leave setup or a credential trial, and restore the saved network.
 * @param[in,out] worker Owns the current connection state.
 */
static void restore_station(wifi_worker_t *worker)
{
    worker->testing = false;
    worker->candidate = (wifi_credentials_t){0};
    worker->retries = 0;
    if (!valid_credentials(&worker->saved)) {
        stop_network(worker);
        publish(worker, DRINK_WIFI_NEEDS_SETUP, 0, NULL);
    } else if (start_station(worker, &worker->saved) != ESP_OK) {
        backoff(worker);
    }
}

/**
 * @brief Convert Wi-Fi/IP event callbacks into coalesced worker notifications.
 * @param[in] arg Unused callback argument.
 * @param[in] base ESP-IDF event base.
 * @param[in] id Event identifier within the base.
 * @param[in] data Event payload, used to identify the station lease.
 */
static void network_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *lease = data;
        if (lease->esp_netif == station) xEventGroupSetBits(events, WIFI_LINK_UP);
    } else if ((base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) ||
               (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP)) {
        portENTER_CRITICAL(&status_lock);
        current_status.ipv4 = 0;
        portEXIT_CRITICAL(&status_lock);
        xEventGroupSetBits(events, WIFI_LINK_DOWN);
    }
}

/**
 * @brief Configure the network stack and register the worker callbacks.
 * @param[in,out] worker Receives the board's stable setup network name.
 * @return Result of initializing ESP-IDF Wi-Fi networking.
 */
static esp_err_t init_network(wifi_worker_t *worker)
{
    uint8_t mac[6];
    esp_err_t result = esp_read_mac(mac, ESP_MAC_WIFI_STA);
    if (result != ESP_OK) return result;
    snprintf(worker->setup_ssid, sizeof(worker->setup_ssid), "Gudu-%02X%02X%02X", mac[3], mac[4], mac[5]);
    result = esp_netif_init();
    if (result == ESP_OK) {
        result = esp_event_loop_create_default();
        if (result == ESP_ERR_INVALID_STATE) result = ESP_OK;
    }
    if (result != ESP_OK) return result;
    station = esp_netif_create_default_wifi_sta();
    if (!station || !esp_netif_create_default_wifi_ap()) return ESP_ERR_NO_MEM;
    esp_netif_set_hostname(station, worker->setup_ssid);
    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    config.nvs_enable = 0;
    result = esp_wifi_init(&config);
    if (result == ESP_OK) result = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (result == ESP_OK) result = esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, network_event, NULL);
    if (result == ESP_OK) result = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, network_event, NULL);
    if (result == ESP_OK) result = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, network_event, NULL);
    return result;
}

/**
 * @brief Verify the lease belongs to a current station association.
 * @return Host-order IPv4, or zero if the association or lease is gone.
 */
static uint32_t lease_ipv4(void)
{
    esp_netif_ip_info_t info;
    wifi_ap_record_t access_point;
    if (esp_wifi_sta_get_ap_info(&access_point) != ESP_OK ||
        esp_netif_get_ip_info(station, &info) != ESP_OK) return 0;
    return ntohl(info.ip.addr);
}

/**
 * @brief Apply a valid station lease or roll back if persistence fails.
 * @param[in,out] worker Owns the active station and proposed credentials.
 * @param[in] ipv4 Host-order address of the current station lease.
 */
static void accept_lease(wifi_worker_t *worker, uint32_t ipv4)
{
    if (worker->testing) {
        esp_err_t result = save_credentials(&worker->candidate);
        if (result != ESP_OK) {
            ESP_LOGW(TAG, "could not save Wi-Fi settings: %s", esp_err_to_name(result));
            worker->setup_failed = true;
            restore_station(worker);
            return;
        }
        worker->saved = worker->candidate;
        worker->candidate = (wifi_credentials_t){0};
        worker->testing = false;
    }
    worker->retries = 0;
    publish(worker, DRINK_WIFI_ONLINE, ipv4, NULL);
}

/**
 * @brief Own Wi-Fi mode changes, DHCP, setup expiration and connection retries.
 * @param[in] arg Unused worker argument.
 */
static void wifi_task(void *arg)
{
    (void)arg;
    wifi_worker_t worker = {0};
    esp_err_t result = init_network(&worker);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi unavailable: %s", esp_err_to_name(result));
        publish(&worker, DRINK_WIFI_ERROR, 0, NULL);
        vTaskDelete(NULL);
        return;
    }
    load_credentials(&worker.saved);
    restore_station(&worker);
    while (true) {
        EventBits_t flags = xEventGroupWaitBits(events, WIFI_EVENTS, pdTRUE, pdFALSE, pdMS_TO_TICKS(100));
        int64_t now_us = esp_timer_get_time();
        if ((flags & WIFI_CANCEL_REQUEST) && (worker.state == DRINK_WIFI_SETUP || worker.testing)) {
            restore_station(&worker);
            continue;
        }
        if ((flags & WIFI_SETUP_REQUEST) && worker.state != DRINK_WIFI_SETUP && !worker.testing) {
            worker.setup_failed = false;
            publish(&worker, DRINK_WIFI_OFFLINE, 0, NULL);
            result = start_setup(&worker);
            if (result != ESP_OK) {
                ESP_LOGW(TAG, "setup could not start: %s", esp_err_to_name(result));
                worker.setup_failed = true;
                restore_station(&worker);
            }
            continue;
        }
        if (worker.state == DRINK_WIFI_SETUP) {
            if (now_us >= worker.deadline_us) {
                restore_station(&worker);
            } else if ((flags & WIFI_FORM_SUBMIT) && xQueueReceive(submissions, &worker.candidate, 0) == pdPASS) {
                worker.testing = true;
                publish(&worker, DRINK_WIFI_TESTING, 0, NULL);
                if (start_station(&worker, &worker.candidate) != ESP_OK) {
                    worker.setup_failed = true;
                    restore_station(&worker);
                }
            }
        } else if (worker.state == DRINK_WIFI_BACKOFF && now_us >= worker.deadline_us) {
            if (start_station(&worker, &worker.saved) != ESP_OK) backoff(&worker);
        } else if (worker.state == DRINK_WIFI_CONNECTING || worker.state == DRINK_WIFI_TESTING ||
                   worker.state == DRINK_WIFI_ONLINE) {
            uint32_t ipv4 = flags & WIFI_LINK_UP ? lease_ipv4() : 0;
            if (ipv4) {
                accept_lease(&worker, ipv4);
            } else if (worker.state == DRINK_WIFI_ONLINE) {
                if (flags & WIFI_LINK_DOWN) backoff(&worker);
            } else if (now_us >= worker.deadline_us) {
                if (worker.testing) {
                    worker.setup_failed = true;
                    restore_station(&worker);
                } else {
                    backoff(&worker);
                }
            }
        }
    }
}

/**
 * @brief Start a dedicated worker without delaying application startup.
 * @return ESP_OK if started, ESP_ERR_NO_MEM on allocation failure.
 */
esp_err_t drink_wifi_init(void)
{
    if (events != NULL) return ESP_OK;
    events = xEventGroupCreate();
    submissions = xQueueCreate(1, sizeof(wifi_credentials_t));
    if (events && submissions && xTaskCreate(wifi_task, "drink_wifi", 4608, NULL, 2, NULL) == pdPASS) {
        return ESP_OK;
    }
    if (events) vEventGroupDelete(events);
    if (submissions) vQueueDelete(submissions);
    events = NULL;
    submissions = NULL;
    return ESP_ERR_NO_MEM;
}
