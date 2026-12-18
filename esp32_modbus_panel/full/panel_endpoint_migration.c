#include "panel_endpoint_migration.h"
#include "sdkconfig.h"

#if CONFIG_PANEL_ENDPOINT_MIGRATION
#include "ble_prov.h"
#include "cJSON.h"
#include "config.h"
#include "cs_protocol_defs.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mqtt_handler.h"
#include "nvs.h"
#include "ota_service.h"
#include "wifi_sta.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

enum {
    TRIAL_MS = 90000, OFFLINE_BEFORE_DISCOVERY_MS = 60000,
    DISCOVERY_INTERVAL_MS = 300000, ACTIVE_OUTAGE_FALLBACK_MS = 300000, RECEIPT_RETRY_MS = 5000,
    DISCOVERY_MAX_BODY = 1024,
};
typedef enum { IDLE, WAIT_TRIAL, TRIAL, RESTORE, DISCOVER } migration_phase_t;
typedef enum { NONE, RECEIVED, APPLIED, ROLLED_BACK, FAILED } receipt_t;
typedef struct {
    uint32_t version, revision;
    panel_endpoint_t active, previous;
    uint8_t receipt;
} migration_record_t;

static const char *TAG = "panel_endpoints";
static const char command[] = "endpoint_migration_v1";
static uint8_t signing_key[32];
static migration_record_t record = {.version = 1};
static panel_endpoint_t candidate, discovered;
static atomic_bool discovery_done;
static bool enabled, configured_origin, trial_route, resume_pending;
static migration_phase_t phase;
static receipt_t receipt;
static uint32_t receipt_revision, receipt_due, trial_started, connected_since;
static unsigned receipt_sends;
static uint32_t offline_since, discovery_due;
static bool offline, candidate_connected;

static uint32_t clock_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static bool due(uint32_t now, uint32_t target)
{
    return (int32_t)(now - target) >= 0;
}

static void set_receipt(uint32_t revision, receipt_t status)
{
    receipt_revision = revision;
    receipt = status;
    receipt_due = clock_ms();
    receipt_sends = 0;
}

static bool store(const migration_record_t *next)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("panel_servers", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_blob(handle, "migration_v1", next, sizeof(*next));
        if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Endpoint migration storage: %s", esp_err_to_name(err));
        return false;
    }
    record = *next;
    return true;
}

static bool stored_endpoint_valid(const panel_endpoint_t *route, uint32_t revision)
{
    return !route->revision || (route->revision <= revision && route->port &&
        memchr(route->host, 0, sizeof(route->host)) && panel_endpoint_host_valid(route->host));
}

void panel_endpoint_migration_init(void)
{
    enabled = panel_endpoint_key(CONFIG_PANEL_ENDPOINT_CONFIG_PUBLIC_KEY, signing_key);
    const char *origin = CONFIG_PANEL_ENDPOINT_CONFIG_ORIGIN;
    configured_origin = !strncmp(origin, "https://", 8) &&
        panel_endpoint_host_valid(origin + 8);
    if (!enabled) return;
    nvs_handle_t handle;
    esp_err_t err = nvs_open("panel_servers", NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return;
    if (err != ESP_OK) { enabled = false; return; }
    migration_record_t saved;
    size_t size = sizeof(saved);
    err = nvs_get_blob(handle, "migration_v1", &saved, &size);
    nvs_close(handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return;
    if (err != ESP_OK || size != sizeof(saved) || saved.version != 1 ||
        saved.revision > INT32_MAX || saved.receipt > FAILED ||
        !stored_endpoint_valid(&saved.active, saved.revision) ||
        !stored_endpoint_valid(&saved.previous, saved.revision)) {
        ESP_LOGW(TAG, "Invalid saved endpoint migration record");
        enabled = false;
        return;
    }
    record = saved;
    if (record.revision)
        set_receipt(record.revision, record.receipt == RECEIVED ? ROLLED_BACK : record.receipt);
}

bool panel_endpoint_migration_route(panel_endpoint_t *route)
{
    if (!enabled || !route) return false;
    *route = trial_route ? candidate : record.active;
    return route->revision != 0;
}

static bool stage(const panel_endpoint_t *next)
{
    if (next->revision <= record.revision) {
        if (next->revision == record.revision && phase == IDLE)
            set_receipt(next->revision, record.receipt == RECEIVED ? ROLLED_BACK : record.receipt);
        return false;
    }
    if (phase != IDLE) return false;
    candidate = *next;
    phase = WAIT_TRIAL;
    return true;
}

bool panel_endpoint_migration_accept(const char *payload, const char *signature)
{
    panel_endpoint_t next;
    return enabled && panel_endpoint_decode(payload, signature, signing_key, g_device_sn, &next) &&
        stage(&next);
}

static void publish_receipt(uint32_t now)
{
    static const char *const statuses[] = {"", "received", "applied", "rolled_back", "failed"};
    if (!receipt || receipt_sends >= 3 || !mqtt_is_connected() || !due(now, receipt_due)) return;
    char message[128];
    int length = snprintf(message, sizeof(message),
        "{\"cmd\":\"%s\",\"revision\":%lu,\"status\":\"%s\"}",
        command, (unsigned long)receipt_revision, statuses[receipt]);
    if (length > 0 && (size_t)length < sizeof(message) &&
        mqtt_publish_volatile(PROTO_TOPIC_CMD_RESP, message, length, 1) >= 0)
        receipt_sends++;
    receipt_due = now + RECEIPT_RETRY_MS;
}

static void release_network(void)
{
    ota_service_admin_end();
    phase = IDLE;
}

static void finish_trial(bool success)
{
    migration_record_t next = record;
    next.receipt = success ? APPLIED : ROLLED_BACK;
    if (success) {
        next.previous = next.active;
        next.active = candidate;
    }
    const bool persisted = store(&next);
    trial_route = false;
    if (success && persisted) {
        set_receipt(record.revision, APPLIED);
        release_network();
        return;
    }
    set_receipt(record.revision, persisted ? ROLLED_BACK : FAILED);
    phase = RESTORE;
}

typedef struct {
    char data[DISCOVERY_MAX_BODY + 1];
    size_t used;
    uint32_t started;
} discovery_body_t;

static esp_err_t read_response(esp_http_client_event_t *event)
{
    discovery_body_t *body = event->user_data;
    if (clock_ms() - body->started > 9000U) return ESP_ERR_TIMEOUT;
    if (event->event_id != HTTP_EVENT_ON_DATA) return ESP_OK;
    if (event->data_len < 0 || (size_t)event->data_len > DISCOVERY_MAX_BODY - body->used)
        return ESP_FAIL;
    memcpy(body->data + body->used, event->data, (size_t)event->data_len);
    body->used += (size_t)event->data_len;
    body->data[body->used] = 0;
    return ESP_OK;
}

static bool probe_discovery(panel_endpoint_t *next)
{
    char url[160];
    int length = snprintf(url, sizeof(url), "%s/api/v1/config/endpoints/v1/panel/%s",
        CONFIG_PANEL_ENDPOINT_CONFIG_ORIGIN, g_device_sn);
    if (length <= 0 || (size_t)length >= sizeof(url)) return false;
    discovery_body_t body = {.started = clock_ms()};
    esp_http_client_config_t options = {
        .url = url, .timeout_ms = 3500, .disable_auto_redirect = true,
        .crt_bundle_attach = esp_crt_bundle_attach, .skip_cert_common_name_check = false,
        .event_handler = read_response, .user_data = &body, .buffer_size = 512,
    };
    esp_http_client_handle_t client = esp_http_client_init(&options);
    if (!client) return false;
    const bool fetched = esp_http_client_perform(client) == ESP_OK &&
        esp_http_client_get_status_code(client) == 200;
    esp_http_client_cleanup(client);
    if (!fetched || !body.used || memchr(body.data, 0, body.used)) return false;
    cJSON *root = cJSON_ParseWithLengthOpts(body.data, body.used + 1, NULL, true);
    const cJSON *code = cJSON_GetObjectItemCaseSensitive(root, "code");
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    const cJSON *payload = cJSON_GetObjectItemCaseSensitive(data, "payload");
    const cJSON *sig = cJSON_GetObjectItemCaseSensitive(data, "signature");
    bool valid = cJSON_IsNumber(code) && code->valuedouble == 0 &&
        cJSON_IsString(payload) && cJSON_IsString(sig) &&
        panel_endpoint_decode(payload->valuestring, sig->valuestring, signing_key, g_device_sn, next);
    cJSON_Delete(root);
    return valid;
}

static void discovery_worker(void *arg)
{
    (void)arg;
    discovered = (panel_endpoint_t){0};
    (void)probe_discovery(&discovered);
    atomic_store(&discovery_done, true);
    vTaskDelete(NULL);
}

void panel_endpoint_migration_tick(bool provisioning)
{
    if (!enabled || !g_device_sn[0]) return;
    uint32_t now = clock_ms();
    publish_receipt(now);
    if (resume_pending) {
        resume_pending = !mqtt_resume_after_local();
        return;
    }
    if (phase == DISCOVER) {
        if (!atomic_load(&discovery_done)) return;
        resume_pending = !mqtt_resume_after_local();
        release_network();
        if (discovered.revision) stage(&discovered);
        return;
    }
    if (phase == RESTORE) {
        if (!mqtt_pause_for_local()) return;
        resume_pending = !mqtt_resume_after_local();
        release_network();
        return;
    }
    if (phase == TRIAL) {
        if (mqtt_is_connected()) {
            if (!candidate_connected) {
                candidate_connected = true;
                connected_since = now;
            }
            if (now - connected_since >= 2000U) { finish_trial(true); return; }
        } else {
            candidate_connected = false;
        }
        if (now - trial_started >= TRIAL_MS) finish_trial(false);
        return;
    }
    if (phase == WAIT_TRIAL) {
        if (provisioning || !wifi_sta_is_connected() || ble_prov_is_connected() ||
            mqtt_is_connecting() || !ota_service_admin_begin()) return;
        if (!mqtt_set_cache_flush_paused(true)) {
            mqtt_set_cache_flush_paused(false);
            ota_service_admin_end();
            return;
        }
        migration_record_t next = record;
        next.revision = candidate.revision;
        next.receipt = RECEIVED;
        if (!store(&next)) {
            set_receipt(candidate.revision, FAILED);
            mqtt_set_cache_flush_paused(false);
            release_network();
            return;
        }
        set_receipt(next.revision, RECEIVED);
        publish_receipt(now);
        if (!mqtt_pause_for_local()) {
            mqtt_set_cache_flush_paused(false);
            resume_pending = !mqtt_resume_after_local();
            finish_trial(false);
            return;
        }
        trial_route = true;
        candidate_connected = false;
        trial_started = now;
        bool started = mqtt_resume_after_local();
        mqtt_set_cache_flush_paused(false);
        phase = TRIAL;
        if (!started) finish_trial(false);
        return;
    }
    if (mqtt_is_connected() || !wifi_sta_is_connected()) {
        offline = false;
        return;
    }
    if (!offline) { offline = true; offline_since = now; }
    if (provisioning || mqtt_is_connecting() || ble_prov_is_connected()) return;
    if (record.active.revision && record.active.revision == record.revision &&
        record.receipt == APPLIED && now - offline_since >= ACTIVE_OUTAGE_FALLBACK_MS &&
        ota_service_admin_begin()) {
        migration_record_t next = record;
        next.active = next.previous;
        next.previous = (panel_endpoint_t){0};
        next.receipt = ROLLED_BACK;
        if (store(&next)) {
            set_receipt(record.revision, ROLLED_BACK);
            phase = RESTORE;
        } else {
            offline_since = now;
            release_network();
        }
        return;
    }
    if (!configured_origin || now - offline_since < OFFLINE_BEFORE_DISCOVERY_MS ||
        !due(now, discovery_due) || !ota_service_admin_begin()) return;
    discovery_due = now + DISCOVERY_INTERVAL_MS;
    if (!mqtt_pause_for_local()) {
        resume_pending = !mqtt_resume_after_local();
        release_network();
        return;
    }
    const int caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    atomic_store(&discovery_done, false);
    if (heap_caps_get_largest_free_block(caps) < 16000 ||
        xTaskCreate(discovery_worker, "endpoint_https", 8192, NULL, 4, NULL) != pdPASS) {
        resume_pending = !mqtt_resume_after_local();
        release_network();
    } else {
        phase = DISCOVER;
    }
}
#else
void panel_endpoint_migration_init(void) {}
void panel_endpoint_migration_tick(bool provisioning) { (void)provisioning; }
bool panel_endpoint_migration_accept(const char *payload, const char *signature)
{
    (void)payload;
    (void)signature;
    return false;
}
bool panel_endpoint_migration_route(panel_endpoint_t *route) { (void)route; return false; }
#endif
