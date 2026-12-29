/** @file
 * @brief Serve the phone interface and route authenticated requests to the App.
 */
#include "drink_lan_http.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_http_server.h"
#include "esp_timer.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "sdkconfig.h"

#include "drink_lan_app.h"
#include "drink_wifi.h"

#define CLOCK_BODY_MAX 160
#define HISTORY_DAYS 7
#define BEARER_PREFIX "Bearer "

extern const char phone_html[] asm("_binary_lan_phone_html_start");
extern const char phone_js[] asm("_binary_lan_phone_js_start");

static httpd_handle_t server;
static char lan_name[48];
static char lan_code[64];

/**
 * @brief Apply headers used on all device resources.
 * @param[in] request HTTP request receiving the headers.
 */
static void set_response_headers(httpd_req_t *request)
{
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(request, "Referrer-Policy", "no-referrer");
    httpd_resp_set_hdr(request, "Content-Security-Policy",
                       "default-src 'none'; script-src 'self'; style-src 'unsafe-inline'; "
                       "connect-src 'self'; base-uri 'none'; frame-ancestors 'none'; form-action 'none'");
}

/**
 * @brief Send a bounded static JSON response with the requested status.
 * @param[in] request HTTP request to answer.
 * @param[in] status HTTP status line after the version.
 * @param[in] body Null-terminated JSON document.
 * @return The HTTP server's send result.
 */
static esp_err_t send_json(httpd_req_t *request, const char *status, const char *body)
{
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "application/json");
    return httpd_resp_sendstr(request, body);
}

/**
 * @brief Send an error and close the socket without draining a rejected request body.
 * @param[in] request HTTP request to answer.
 * @param[in] status HTTP status line after the version.
 * @param[in] body Null-terminated JSON error.
 * @return ESP_FAIL to request closing the HTTP session.
 */
static esp_err_t reject_request(httpd_req_t *request, const char *status, const char *body)
{
    httpd_resp_set_hdr(request, "Connection", "close");
    send_json(request, status, body);
    return ESP_FAIL;
}

/**
 * @brief Serialize and release a result constructed with cJSON.
 * @param[in] request HTTP request to answer.
 * @param[in] result JSON object to consume, or NULL on allocation failure.
 * @return The HTTP server's send result.
 */
static esp_err_t send_result(httpd_req_t *request, cJSON *result)
{
    char *body = result ? cJSON_PrintUnformatted(result) : NULL;
    cJSON_Delete(result);
    if (!body) return send_json(request, "503 Service Unavailable", "{\"error\":\"busy\"}");
    esp_err_t sent = send_json(request, "200 OK", body);
    cJSON_free(body);
    return sent;
}

/**
 * @brief Require the displayed IPv4 address in Host and, for writes, the HTTP Origin.
 * @param[in] request Incoming HTTP request.
 * @param[in] check_origin Whether this request changes state.
 * @return True for an IPv4 connection to the requested local origin.
 */
static bool device_origin(httpd_req_t *request, bool check_origin)
{
    struct sockaddr_storage endpoint = {0};
    socklen_t size = sizeof(endpoint);
    if (getsockname(httpd_req_to_sockfd(request), (struct sockaddr *)&endpoint, &size) != 0) return false;

    struct in_addr ip;
    if (endpoint.ss_family == AF_INET) {
        ip = ((const struct sockaddr_in *)&endpoint)->sin_addr;
#if CONFIG_LWIP_IPV6
    } else if (endpoint.ss_family == AF_INET6) {
        const uint8_t *address = ((const struct sockaddr_in6 *)&endpoint)->sin6_addr.s6_addr;
        static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        if (memcmp(address, mapped, sizeof(mapped)) != 0) return false;
        memcpy(&ip, address + sizeof(mapped), sizeof(ip));
#endif
    } else {
        return false;
    }
    uint32_t station_address = drink_wifi_ipv4();
    if (!station_address || station_address != ntohl(ip.s_addr)) return false;

    char expected[sizeof("http://") + INET_ADDRSTRLEN] = "http://";
    char *host = expected + sizeof("http://") - 1;
    char received[sizeof(expected)];
    if (!inet_ntop(AF_INET, &ip, host, INET_ADDRSTRLEN) ||
        httpd_req_get_hdr_value_str(request, "Host", received, sizeof(received)) != ESP_OK ||
        strcmp(received, host) != 0) {
        return false;
    }
    return !check_origin ||
           (httpd_req_get_hdr_value_str(request, "Origin", received, sizeof(received)) == ESP_OK &&
            strcmp(received, expected) == 0);
}

/**
 * @brief Check the device-local bearer code supplied in an Authorization header.
 * @param[in] request Incoming HTTP request.
 * @return True only for an exact header with the configured value.
 */
static bool has_access(httpd_req_t *request)
{
    size_t prefix_size = sizeof(BEARER_PREFIX) - 1;
    size_t code_size = strlen(lan_code);
    char value[sizeof(BEARER_PREFIX) + sizeof(lan_code) - 1];
    if (httpd_req_get_hdr_value_len(request, "Authorization") != prefix_size + code_size ||
        httpd_req_get_hdr_value_str(request, "Authorization", value, sizeof(value)) != ESP_OK ||
        memcmp(value, BEARER_PREFIX, prefix_size) != 0) {
        return false;
    }
    unsigned difference = 0;
    for (size_t i = 0; i < code_size; ++i) {
        difference |= (unsigned char)value[prefix_size + i] ^ (unsigned char)lan_code[i];
    }
    return difference == 0;
}

/**
 * @brief Return the App bridge's error without exposing internal details.
 * @param[in] request HTTP request to answer.
 * @param[in] error Bridge error code.
 * @return The HTTP server's send result.
 */
static esp_err_t bridge_error(httpd_req_t *request, esp_err_t error)
{
    if (error == ESP_ERR_INVALID_STATE) {
        return send_json(request, "409 Conflict", "{\"error\":\"device_unavailable\"}");
    }
    if (error == ESP_ERR_TIMEOUT || error == ESP_ERR_NO_MEM) {
        return send_json(request, "503 Service Unavailable", "{\"error\":\"busy\"}");
    }
    if (error == ESP_ERR_INVALID_ARG) {
        return send_json(request, "400 Bad Request", "{\"error\":\"bad_request\"}");
    }
    return send_json(request, "500 Internal Server Error", "{\"error\":\"device_error\"}");
}

/**
 * @brief Serve one embedded asset to a client on the device's IPv4 address.
 * @param[in] request HTTP request to answer.
 * @return The HTTP server's send result.
 */
static esp_err_t phone_asset(httpd_req_t *request)
{
    set_response_headers(request);
    if (!device_origin(request, false)) return reject_request(request, "403 Forbidden", "{\"error\":\"origin\"}");
    if (request->content_len) return reject_request(request, "400 Bad Request", "{\"error\":\"bad_request\"}");
    bool javascript = strcmp(request->uri, "/phone.js") == 0;
    httpd_resp_set_type(request, javascript ? "text/javascript; charset=utf-8" : "text/html; charset=utf-8");
    return httpd_resp_sendstr(request, javascript ? phone_js : phone_html);
}

/**
 * @brief Return the protocol version and this node's public display name.
 * @param[in] request HTTP request to answer.
 * @return The HTTP server's send result.
 */
static esp_err_t device_status(httpd_req_t *request)
{
    set_response_headers(request);
    if (!device_origin(request, false)) return reject_request(request, "403 Forbidden", "{\"error\":\"origin\"}");
    if (request->content_len) return reject_request(request, "400 Bad Request", "{\"error\":\"bad_request\"}");
    cJSON *result = cJSON_CreateObject();
    if (!result || !cJSON_AddNumberToObject(result, "version", 1) ||
        !cJSON_AddStringToObject(result, "device", lan_name)) {
        cJSON_Delete(result);
        result = NULL;
    }
    return send_result(request, result);
}

/**
 * @brief Read an optional unsigned integer from a query string with a strict upper bound.
 * @param[in] query Null-terminated query string.
 * @param[in] key Parameter name to locate.
 * @param[in] max Maximum accepted value.
 * @param[out] value Parsed value or zero when absent.
 * @return True for an absent or valid bounded parameter.
 */
static bool query_number(const char *query, const char *key, unsigned max, uint8_t *value)
{
    char field[4];
    esp_err_t found = httpd_query_key_value(query, key, field, sizeof(field));
    if (found == ESP_ERR_NOT_FOUND) {
        *value = 0;
        return true;
    }
    if (found != ESP_OK || field[0] == '\0') return false;

    unsigned number = 0;
    for (const char *digit = field; *digit; ++digit) {
        if (*digit < '0' || *digit > '9') return false;
        number = number * 10 + (unsigned)(*digit - '0');
    }
    if (number > max) return false;
    *value = (uint8_t)number;
    return true;
}

/**
 * @brief Append the rows that are still retained for the requested date.
 * @param[in,out] result JSON object receiving the rows.
 * @param[in] page App history response.
 * @return True when all rows could be serialized.
 */
static bool add_rows(cJSON *result, const diag_history_page_t *page)
{
    cJSON *rows = cJSON_AddArrayToObject(result, "rows");
    if (!rows || page->row_count > DIAG_HISTORY_ROWS) return false;
    for (uint8_t i = 0; i < page->row_count; ++i) {
        const diag_history_row_t *row = &page->rows[i];
        cJSON *item = cJSON_CreateObject();
        if (!item || !cJSON_AddItemToArray(rows, item)) {
            cJSON_Delete(item);
            return false;
        }
        if (!cJSON_AddNumberToObject(item, "hour", row->hour) ||
            !cJSON_AddNumberToObject(item, "minute", row->minute) ||
            !cJSON_AddNumberToObject(item, "amount_ml", row->amount_ml) ||
            !cJSON_AddBoolToObject(item, "inferred", row->inferred)) return false;
    }
    return true;
}

/**
 * @brief Format a calendar date represented by the App.
 * @param[in] date App date or an empty date.
 * @param[out] text Null-terminated date in a buffer at least 11 bytes long.
 */
static void history_date(drink_local_date_t date, char text[11])
{
    text[0] = '\0';
    if (date.year >= 2000 && date.year <= 2099 && date.month > 0 && date.month <= 12 &&
        date.day > 0 && date.day <= 31) {
        snprintf(text, 11, "%04u-%02u-%02u", (unsigned)date.year, (unsigned)date.month, (unsigned)date.day);
    }
}

/**
 * @brief Convert a history page to the LAN API response without exposing internal record IDs.
 * @param[in] page App history response.
 * @return Allocated JSON object or NULL on failure.
 */
static cJSON *history_json(const diag_history_page_t *page)
{
    static const char *const states[] = {
        [DIAG_HISTORY_READY] = "ready",
        [DIAG_HISTORY_UNDATED] = "undated",
        [DIAG_HISTORY_UNAVAILABLE] = "unavailable",
        [DIAG_HISTORY_OUTSIDE_WINDOW] = "outside_window",
        [DIAG_HISTORY_EXPIRED] = "expired",
        [DIAG_HISTORY_DIAGNOSTIC] = "diagnostic",
    };
    unsigned status = (unsigned)page->status;
    const char *state = status < sizeof(states) / sizeof(states[0]) ? states[status] : "unavailable";
    char date[11], today[11];
    history_date(page->date, date);
    history_date(page->today, today);
    cJSON *result = cJSON_CreateObject();
    if (!result || !cJSON_AddStringToObject(result, "status", state) ||
        !cJSON_AddStringToObject(result, "date", date) ||
        !cJSON_AddStringToObject(result, "today", today) ||
        !cJSON_AddNumberToObject(result, "day", page->day_index) ||
        !cJSON_AddNumberToObject(result, "days", page->days) ||
        !cJSON_AddNumberToObject(result, "first", page->first) ||
        !cJSON_AddNumberToObject(result, "count", page->day.count) ||
        !cJSON_AddNumberToObject(result, "measured_count", page->day.measured_count) ||
        !cJSON_AddNumberToObject(result, "total_ml", (double)page->day.total_ml) ||
        !cJSON_AddNumberToObject(result, "detail_count", page->day.detail_count) ||
        !add_rows(result, page)) {
        cJSON_Delete(result);
        return NULL;
    }
    return result;
}

/**
 * @brief Read a single day and detail page through the App queue.
 * @param[in] request HTTP request to answer.
 * @return The HTTP server's send result.
 */
static esp_err_t read_history(httpd_req_t *request)
{
    set_response_headers(request);
    if (!device_origin(request, false)) return reject_request(request, "403 Forbidden", "{\"error\":\"origin\"}");
    if (request->content_len) return reject_request(request, "400 Bad Request", "{\"error\":\"bad_request\"}");
    if (!has_access(request)) return reject_request(request, "401 Unauthorized", "{\"error\":\"access_code\"}");
    char query[64] = {0};
    size_t size = httpd_req_get_url_query_len(request);
    uint8_t day, first;
    if (size >= sizeof(query) ||
        (size && httpd_req_get_url_query_str(request, query, sizeof(query)) != ESP_OK) ||
        !query_number(query, "day", HISTORY_DAYS - 1, &day) ||
        !query_number(query, "first", DRINK_HISTORY_DETAILS_PER_DAY - 1, &first) ||
        first % DIAG_HISTORY_ROWS != 0) {
        return send_json(request, "400 Bad Request", "{\"error\":\"bad_page\"}");
    }

    diag_history_page_t page;
    esp_err_t result = drink_lan_read_history(day, first, &page);
    if (result != ESP_OK) return bridge_error(request, result);
    return send_result(request, history_json(&page));
}

/**
 * @brief Read a range-checked JSON numeric field without truncating a fractional value.
 * @param[in] object Parsed clock object.
 * @param[in] field Field name.
 * @param[in] minimum Inclusive lower bound.
 * @param[in] maximum Inclusive upper bound.
 * @param[out] value Validated integer.
 * @return True for a present, numeric integer in range.
 */
static bool clock_number(const cJSON *object, const char *field, unsigned minimum,
                         unsigned maximum, unsigned *value)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, field);
    if (!cJSON_IsNumber(item) || !(item->valuedouble >= minimum && item->valuedouble <= maximum)) return false;
    unsigned number = (unsigned)item->valuedouble;
    if ((double)number != item->valuedouble) return false;
    *value = number;
    return true;
}

/**
 * @brief Parse the six calendar fields accepted by the LAN clock endpoint.
 * @param[in] body Null-terminated JSON object.
 * @param[out] local Validated local wall time.
 * @return True for one complete flat object containing a real RTC calendar value.
 */
static bool decode_clock(const char *body, drink_datetime_t *local)
{
    const char *open = strchr(body, '{');
    if (!open || strchr(open + 1, '{') || strchr(body, '[')) return false;
    cJSON *object = cJSON_ParseWithLengthOpts(body, strlen(body) + 1, NULL, true);
    unsigned year, month, day, hour, minute, second;
    bool valid = cJSON_IsObject(object) && cJSON_GetArraySize(object) == 6 &&
                 clock_number(object, "year", 2000, 2099, &year) &&
                 clock_number(object, "month", 1, 12, &month) &&
                 clock_number(object, "day", 1, 31, &day) &&
                 clock_number(object, "hour", 0, 23, &hour) &&
                 clock_number(object, "minute", 0, 59, &minute) &&
                 clock_number(object, "second", 0, 59, &second);
    if (valid) {
        *local = (drink_datetime_t){.date = {year, month, day}, .hour = hour, .minute = minute, .second = second};
        valid = drink_datetime_valid(*local);
    }
    cJSON_Delete(object);
    return valid;
}

/**
 * @brief Read the bounded JSON body from the phone within a short receive window.
 * @param[in] request Incoming clock request.
 * @param[out] body Null-terminated JSON text on success.
 * @return True if the complete, flat request body fit and arrived in time.
 */
static bool receive_clock(httpd_req_t *request, char body[CLOCK_BODY_MAX + 1])
{
    if (!request->content_len || request->content_len > CLOCK_BODY_MAX) return false;
    char type[sizeof("application/json")];
    if (httpd_req_get_hdr_value_str(request, "Content-Type", type, sizeof(type)) != ESP_OK ||
        strcmp(type, "application/json") != 0) return false;

    int64_t deadline = esp_timer_get_time() + INT64_C(2000000);
    size_t used = 0;
    while (used < request->content_len && esp_timer_get_time() < deadline) {
        int count = httpd_req_recv(request, body + used, request->content_len - used);
        if (count <= 0) return false;
        used += (size_t)count;
    }
    if (used != request->content_len || memchr(body, '\0', used)) return false;
    body[used] = '\0';
    return true;
}

/**
 * @brief Propose the phone's local time for confirmation on the physical device.
 * @param[in] request HTTP request to answer.
 * @return The HTTP server's send result.
 */
static esp_err_t post_clock(httpd_req_t *request)
{
    set_response_headers(request);
    if (!device_origin(request, true)) return reject_request(request, "403 Forbidden", "{\"error\":\"origin\"}");
    if (!has_access(request)) return reject_request(request, "401 Unauthorized", "{\"error\":\"access_code\"}");
    char body[CLOCK_BODY_MAX + 1];
    drink_datetime_t local;
    if (!receive_clock(request, body) || !decode_clock(body, &local)) {
        return reject_request(request, "400 Bad Request", "{\"error\":\"bad_clock\"}");
    }
    esp_err_t result = drink_lan_propose_time(local);
    if (result != ESP_OK) return bridge_error(request, result);
    return send_json(request, "202 Accepted", "{\"status\":\"awaiting_confirmation\"}");
}

/**
 * @brief Start the isolated HTTP server on the device's local address.
 * @param[in] device_name Nonempty display name.
 * @param[in] access_code Required printable ASCII bearer value.
 * @return ESP_OK on success or a validation, transport or registration error.
 */
esp_err_t drink_lan_http_start(const char *device_name, const char *access_code)
{
    if (server) return ESP_ERR_INVALID_STATE;
    if (!device_name || !*device_name || strlen(device_name) >= sizeof(lan_name) ||
        !access_code || !*access_code || strlen(access_code) >= sizeof(lan_code)) return ESP_ERR_INVALID_ARG;
    for (const unsigned char *character = (const unsigned char *)access_code; *character; ++character) {
        if (*character <= ' ' || *character > '~') return ESP_ERR_INVALID_ARG;
    }
    strcpy(lan_name, device_name);
    strcpy(lan_code, access_code);

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.lru_purge_enable = true;
    config.max_open_sockets = 4;
    config.stack_size = 6144;
    config.recv_wait_timeout = 2;
    config.send_wait_timeout = 2;
    esp_err_t result = httpd_start(&server, &config);
    if (result != ESP_OK) {
        memset(lan_name, 0, sizeof(lan_name));
        memset(lan_code, 0, sizeof(lan_code));
        return result;
    }
    static const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = phone_asset},
        {.uri = "/phone.js", .method = HTTP_GET, .handler = phone_asset},
        {.uri = "/api/v1/status", .method = HTTP_GET, .handler = device_status},
        {.uri = "/api/v1/history", .method = HTTP_GET, .handler = read_history},
        {.uri = "/api/v1/clock", .method = HTTP_POST, .handler = post_clock},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        result = httpd_register_uri_handler(server, &routes[i]);
        if (result != ESP_OK) {
            drink_lan_http_stop();
            return result;
        }
    }
    return ESP_OK;
}

/** @brief Stop the HTTP task and clear the code once it is no longer in use. */
void drink_lan_http_stop(void)
{
    if (!server || httpd_stop(server) != ESP_OK) return;
    server = NULL;
    memset(lan_name, 0, sizeof(lan_name));
    memset(lan_code, 0, sizeof(lan_code));
}
