/**
 * mqtt_handler.c — MQTT 客户端 (ESP-IDF esp_mqtt + TLS)
 *
 * 移植自 esp32c2_idf (裁剪 OTA 部分), 保留:
 *  - 信封 {"t":..,"v":1,"data":..} + cs_inv/{sn}/ 主题前缀
 *  - 断线重连 (退避) / 在线状态 (online + rssi + ip) / LWT 遗嘱
 *  - 离线缓存补传 (QoS1 + PUBACK 等待)
 */
#include "mqtt_handler.h"
#include "cloud_binding.h"
#include "mqtt_broker_route.h"
#include "mqtt_envelope.h"
#include "config.h"
#include "nvs_storage.h"
#include "offline_cache.h"
#include "offline_cache_route.h"
#include "cs_protocol_defs.h"
#include "wifi_sta.h"
#include "telemetry.h"
#include "cmd_handler.h"
#include "ota_mqtt_adapter.h"
#include "cJSON.h"
#include <string.h>
#include <stdlib.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <time.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_tls_errors.h"
#include "esp_timer.h"
#if defined(PANEL_FULL_DIRECT) && defined(ESP_PLATFORM)
#include "panel_servers.h"
#include "panel_endpoint_migration.h"
#include "esp_crt_bundle.h"
#endif
#ifdef PANEL_FULL_DIRECT
#include "mbedtls/ssl.h"
#endif
#include "mqtt_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

static const char *TAG = "MQTT";

#define MQTT_URI_MAX     128
#define MQTT_TOPIC_MAX   64
#define MQTT_PAYLOAD_MAX 128
#define MQTT_RX_MAX      2048
#define MQTT_START_RETRY_MS 5000
#define MQTT_TRANSPORT_START_TIMEOUT_MS 2000U
#define MQTT_TASK_STACK_SIZE 8192U
#define MQTT_START_RESERVE_SIZE (MQTT_TASK_STACK_SIZE + 1024U)

static esp_mqtt_client_handle_t g_mqtt_client = NULL;

static char g_mqtt_uri[MQTT_URI_MAX] = {0};
static char g_status_topic[MQTT_TOPIC_MAX] = {0};
static char g_lwt_payload[MQTT_PAYLOAD_MAX] = {0};

static atomic_bool g_mqtt_connected;
static atomic_bool g_mqtt_started;
static atomic_bool g_mqtt_connecting;
static atomic_bool g_connect_allowed;
static atomic_bool g_local_paused;
static atomic_bool g_transport_entered;
static atomic_llong g_connect_attempt_ms;
static void *g_start_reserve;
static atomic_int g_binding_subscription_id = -1;
static atomic_bool g_broker_fallback_allowed;
static atomic_bool g_use_broker_ip_fallback;
static atomic_bool g_broker_fallback_pending;
static atomic_llong g_disconnect_start_ms;  /* 断线开始时刻, 用于检测卡住 */
static atomic_llong g_next_start_ms;
static int g_force_restart_count = 0;      /* 连续强制重启次数, 动态延长超时 */
#ifdef PANEL_FULL_DIRECT
#define MQTT_TLS_MEMORY_RETRY_MS 15000
#define MQTT_REPLAY_SETTLE_MS 20000
#define MQTT_REPLAY_KEEP_FREE  (12U * 1024U)
#define MQTT_REPLAY_KEEP_BLOCK (4U * 1024U)
static atomic_llong g_connected_since_ms;
static atomic_bool g_tls_alloc_failed;
#endif

static MQTTMessageHandler g_msg_handler = NULL;
static MQTTMessageHandler g_msg_handler_saved = NULL;  /* force_restart 用 */

static atomic_bool g_flush_pending;
static atomic_bool g_cache_flush_running;
static atomic_bool g_cache_flush_paused;
static QueueHandle_t g_offline_ack_queue = NULL;

#define OFFLINE_ACK_TIMEOUT_MS  5000
/* Replay includes filesystem/JSON and libc formatting. Keep TLS writes in
 * the MQTT task and leave headroom for SPIFFS/logging on this worker. */
#define OFFLINE_FLUSH_TASK_STACK 6144

static char g_rx_topic[128];
static char g_rx_payload[MQTT_RX_MAX + 1];
static int g_rx_expected;
static int g_rx_next_offset;
static bool g_rx_retained;

char g_device_sn[SN_MAX_LEN] = {0};
char g_device_key[65] = {0};

static void mqtt_log_tls_memory(const char *phase)
{
    multi_heap_info_t info;
    heap_caps_get_info(&info, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    /* WARN keeps connection diagnostics visible in production's WARN log
     * level. TLS allocations require internal, byte-addressable RAM. */
    ESP_LOGW(TAG, "TLS memory phase=%s free=%u largest=%u min=%u",
             phase, (unsigned)info.total_free_bytes,
             (unsigned)info.largest_free_block,
             (unsigned)info.minimum_free_bytes);
}

static void mqtt_rx_reset(void)
{
    g_rx_retained=false;
    g_rx_expected = 0;
    g_rx_next_offset = 0;
    g_rx_topic[0] = '\0';
}

#ifdef PANEL_FULL_DIRECT
static bool mqtt_replay_has_room(size_t free_needed, size_t block_needed)
{
    const unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    return heap_caps_get_free_size(caps) >= free_needed &&
           heap_caps_get_largest_free_block(caps) >= block_needed;
}
#endif

static bool offline_send_callback(const char *topic, const char *payload,
                                  uint32_t timestamp)
{
    if (atomic_load(&g_local_paused) || atomic_load(&g_cache_flush_paused) ||
        !g_mqtt_client || !g_offline_ack_queue ||
        !atomic_load(&g_mqtt_connected)) {
        return false;
    }
#ifdef PANEL_FULL_DIRECT
    /* Cache records, outbox copies and TLS all use internal heap. Stop at
     * the next unacked record rather than competing with the live session. */
    if (!mqtt_replay_has_room(8U * 1024U, MQTT_REPLAY_KEEP_BLOCK)) return false;
#endif

    const uint16_t version=cache_route_decode(&topic);

    /* 大缓冲放堆上，避免占用已紧张的补传任务栈 */
    char *full_topic = malloc(128);
    if (!full_topic) {
        return false;
    }
    int n = snprintf(full_topic, 128, PROTO_TOPIC_FMT,
                     g_device_sn, topic);
    if (n < 0 || n >= 128) {
        free(full_topic);
        return false;
    }

    char *full_payload = malloc(1152);
    if (!full_payload) {
        free(full_topic);
        return false;
    }
    int len = snprintf(full_payload, 1152,
        "{\"t\":%" PRIu32 ",\"v\":%d,\"data\":%s}",
        timestamp, version, payload);
    if (len <= 0 || len >= 1152) {
        free(full_topic);
        free(full_payload);
        return false;
    }

    int ack_id = -1;
    while (xQueueReceive(g_offline_ack_queue, &ack_id, 0) == pdTRUE) {}

    /* enqueue copies the message into the SDK outbox. The MQTT task owns TLS
     * writes; the replay worker only waits for this exact message's PUBACK. */
    const int msg_id = esp_mqtt_client_enqueue(g_mqtt_client, full_topic,
                                               full_payload, len, 1, 0, true);
    free(full_topic);
    free(full_payload);
    if (msg_id < 0) return false;

    const TickType_t started = xTaskGetTickCount();
    const TickType_t timeout = pdMS_TO_TICKS(OFFLINE_ACK_TIMEOUT_MS);
    bool acknowledged = false;
    while (atomic_load(&g_mqtt_connected)) {
        const TickType_t elapsed = xTaskGetTickCount() - started;
        if (elapsed >= timeout) break;
        if (xQueueReceive(g_offline_ack_queue, &ack_id,
                          timeout - elapsed) != pdTRUE) break;
        if (ack_id == msg_id) {
            acknowledged = true;
            break;
        }
    }
    acknowledged = acknowledged && atomic_load(&g_mqtt_connected);

    ESP_LOGD(TAG, "[OFFLINE-SEND] topic=%s, ts=%u, msg_id=%d, ack=%d",
             topic, timestamp, msg_id, acknowledged);
    return acknowledged;
}

static void offline_cache_flush_task(void *parameter)
{
    (void)parameter;
    offline_cache_flush_all(offline_send_callback);
    const unsigned stack_free=(unsigned)uxTaskGetStackHighWaterMark(NULL);
    if (stack_free<1024U) ESP_LOGW(TAG, "Cache replay stack low: free=%u", stack_free);
    atomic_store(&g_cache_flush_running, false);
    vTaskDelete(NULL);
}

static void mqtt_event_handler(void *arg, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    (void)arg;
    (void)base;
    (void)event_id;
    esp_mqtt_event_handle_t event = event_data;

    switch (event->event_id) {
    case MQTT_EVENT_BEFORE_CONNECT:
#ifdef PANEL_FULL_DIRECT
        atomic_store(&g_tls_alloc_failed, false);
#endif
        atomic_store(&g_transport_entered, true);
        mqtt_log_tls_memory("before_connect");
        break;

    case MQTT_EVENT_CONNECTED: {
        cloud_binding_subscription(false);
        g_binding_subscription_id = -1;
        ESP_LOGI(TAG, "MQTT_EVENT_CONNECTED");
        mqtt_log_tls_memory("connected");
#ifdef PANEL_FULL_DIRECT
        atomic_store(&g_connected_since_ms, esp_timer_get_time() / 1000);
#endif
        atomic_store(&g_mqtt_connected, true);
        atomic_store(&g_mqtt_started, true);
        atomic_store(&g_broker_fallback_pending, false);
        g_disconnect_start_ms = 0;
        g_force_restart_count = 0;

        /* status: online + rssi + ip */
        {
            char ip[32] = "0.0.0.0";
            wifi_sta_get_ip(ip, sizeof(ip));
            char online_payload[192];
            snprintf(online_payload, sizeof(online_payload),
                "{\"t\":%ld,\"v\":%d,\"data\":{\"online\":true,"
                "\"rssi\":%d,\"ip\":\"%s\"}}",
                (long)time(NULL), PROTO_ENVELOPE_VERSION,
                wifi_sta_get_rssi(), ip);
            esp_mqtt_client_publish(g_mqtt_client, g_status_topic,
                                    online_payload, 0, 1, 1);
        }

        /* 订阅云端命令 */
        {
            char cmd_topic[64];
            snprintf(cmd_topic, sizeof(cmd_topic), "cs_inv/%s/cmd", g_device_sn);
            esp_mqtt_client_subscribe(g_mqtt_client, cmd_topic, 1);
            ESP_LOGD(TAG, "Subscribed to: %s", cmd_topic);
        }

        /* 订阅云端 OTA 命令 */
        {
            char ota_topic[64];
            snprintf(ota_topic, sizeof(ota_topic), "cs_inv/%s/ota/cmd", g_device_sn);
            esp_mqtt_client_subscribe(g_mqtt_client, ota_topic, 1);
            ESP_LOGD(TAG, "Subscribed to: %s", ota_topic);
        }

        {
            char binding_topic[80];
            snprintf(binding_topic,sizeof(binding_topic),"cs_inv/%s/binding/state",g_device_sn);
            g_binding_subscription_id=esp_mqtt_client_subscribe(g_mqtt_client,binding_topic,1);
        }
        /* 触发遥测立即上报 + 离线补传 */
        telemetry_on_mqtt_connected();
        {
            int cached_count = offline_cache_count();
            if (cached_count > 0) {
                ESP_LOGD(TAG, "Found %d cached items, will flush", cached_count);
                atomic_store(&g_flush_pending, true);
            }
        }
        atomic_store(&g_mqtt_connecting, false);
        break;
    }

    case MQTT_EVENT_DATA:
        if (!g_msg_handler || event->data_len <= 0) break;
        if (event->total_data_len <= 0 || event->total_data_len > MQTT_RX_MAX ||
            event->current_data_offset < 0 ||
            event->current_data_offset + event->data_len > event->total_data_len) {
            ESP_LOGE(TAG, "Invalid/oversized MQTT fragment");
            mqtt_rx_reset();
            break;
        }
        if (event->current_data_offset == 0) {
            if (event->topic_len <= 0 || event->topic_len >= (int)sizeof(g_rx_topic)) {
                mqtt_rx_reset();
                break;
            }
            memcpy(g_rx_topic, event->topic, event->topic_len);
            g_rx_topic[event->topic_len] = '\0';
            g_rx_expected = event->total_data_len;
            g_rx_next_offset = 0;
            g_rx_retained = event->retain;
        }
        if (g_rx_expected != event->total_data_len ||
            event->current_data_offset != g_rx_next_offset) {
            ESP_LOGE(TAG, "Out-of-sequence MQTT fragment");
            mqtt_rx_reset();
            break;
        }
        memcpy(g_rx_payload + event->current_data_offset, event->data,
               event->data_len);
        g_rx_next_offset += event->data_len;
        if (event->current_data_offset + event->data_len == g_rx_expected) {
            g_rx_payload[g_rx_expected] = '\0';
            /* OTA 命令主题分流, 其余交给 cmd_handler */
            if (strstr(g_rx_topic, "/binding/state") != NULL) {
                cloud_binding_receive(g_rx_topic,g_rx_payload,(size_t)g_rx_expected);
            } else if (strstr(g_rx_topic, "/ota/cmd") != NULL) {
                ESP_LOGD(TAG, "OTA cmd topic=%s len=%u", g_rx_topic, g_rx_expected);
                mqtt_ota_handle_delivery(g_rx_topic,
                                        (const uint8_t *)g_rx_payload,
                                        (unsigned int)g_rx_expected,g_rx_retained);
            } else if (g_msg_handler == cmd_handler_on_mqtt_message) {
                cmd_handler_on_mqtt_delivery(g_rx_topic,g_rx_payload,
                                             (unsigned int)g_rx_expected,g_rx_retained);
            } else if (g_msg_handler) {
                g_msg_handler(g_rx_topic, g_rx_payload,
                              (unsigned int)g_rx_expected);
            }
            mqtt_rx_reset();
        }
        break;

    case MQTT_EVENT_SUBSCRIBED:
        if(g_binding_subscription_id>=0&&event->msg_id==g_binding_subscription_id)
            cloud_binding_subscription(true);
        break;

    case MQTT_EVENT_DISCONNECTED:
        cloud_binding_subscription(false);
        g_binding_subscription_id = -1;
        ESP_LOGW(TAG, "MQTT_EVENT_DISCONNECTED");
        mqtt_log_tls_memory("disconnected");
        atomic_store(&g_mqtt_connected, false);
        int retry_ms = MQTT_START_RETRY_MS;
#ifdef PANEL_FULL_DIRECT
        if (atomic_exchange(&g_tls_alloc_failed, false)) {
            retry_ms = MQTT_TLS_MEMORY_RETRY_MS;
        }
#endif
        g_next_start_ms = esp_timer_get_time() / 1000 + retry_ms;
        if (g_disconnect_start_ms == 0) {
            g_disconnect_start_ms = esp_timer_get_time() / 1000;
        }
        if (g_offline_ack_queue) {
            const int disconnected = -1;
            xQueueSend(g_offline_ack_queue, &disconnected, 0);
        }
        mqtt_rx_reset();
        atomic_store(&g_mqtt_connecting, false);
        break;

    case MQTT_EVENT_PUBLISHED:
        if (g_offline_ack_queue) {
            const int published = event->msg_id;
            if (xQueueSend(g_offline_ack_queue, &published, 0) != pdTRUE) {
                int discarded;
                xQueueReceive(g_offline_ack_queue, &discarded, 0);
                xQueueSend(g_offline_ack_queue, &published, 0);
            }
        }
        break;

    case MQTT_EVENT_ERROR:
        mqtt_log_tls_memory("error");
        if (event->error_handle) {
            const esp_mqtt_error_codes_t *err = event->error_handle;
#ifdef PANEL_FULL_DIRECT
            if (err->esp_tls_stack_err == MBEDTLS_ERR_SSL_ALLOC_FAILED ||
                err->esp_tls_stack_err == -MBEDTLS_ERR_SSL_ALLOC_FAILED) {
                atomic_store(&g_tls_alloc_failed, true);
            }
#endif
            ESP_LOGE(TAG,
                     "MQTT_EVENT_ERROR type=%d tls_esp=0x%x(%s) "
                     "tls_stack=0x%x cert_flags=0x%x sock_errno=%d(%s) "
                     "connect_rc=%d",
                     (int)err->error_type,
                     (unsigned)err->esp_tls_last_esp_err,
                     esp_err_to_name(err->esp_tls_last_esp_err),
                     (unsigned)err->esp_tls_stack_err,
                     (unsigned)err->esp_tls_cert_verify_flags,
                     err->esp_transport_sock_errno,
                     strerror(err->esp_transport_sock_errno),
                     (int)err->connect_return_code);
            const bool cannot_resolve =
                wifi_sta_is_connected() &&
                err->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT &&
                err->esp_tls_last_esp_err ==
                    ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME;
            if (mqtt_broker_route_should_activate(
                    atomic_load(&g_broker_fallback_allowed), cannot_resolve,
                    atomic_load(&g_use_broker_ip_fallback))) {
                atomic_store(&g_use_broker_ip_fallback, true);
                atomic_store(&g_broker_fallback_pending, true);
                ESP_LOGW(TAG,
                         "DNS resolution failed; scheduling default broker "
                         "fallback to %s",
                         MQTT_DEFAULT_FALLBACK_IP);
            }
        } else {
            ESP_LOGE(TAG, "MQTT_EVENT_ERROR (no error handle)");
        }
        break;

    default:
        break;
    }
}

bool mqtt_init(MQTTMessageHandler msg_handler)
{
    g_msg_handler = msg_handler;
    g_msg_handler_saved = msg_handler;
    mqtt_rx_reset();
    g_disconnect_start_ms = 0;
    g_next_start_ms = 0;
    atomic_store(&g_mqtt_connecting, false);
    atomic_store(&g_connect_allowed, false);
    heap_caps_free(g_start_reserve);
    g_start_reserve = NULL;

    if (!g_offline_ack_queue) {
        g_offline_ack_queue = xQueueCreate(8, sizeof(int));
        if (!g_offline_ack_queue) {
            ESP_LOGE(TAG, "Failed to create offline PUBACK queue");
            return false;
        }
    }

    if (g_mqtt_client) {
        esp_mqtt_client_stop(g_mqtt_client);
        esp_mqtt_client_destroy(g_mqtt_client);
        g_mqtt_client = NULL;
        atomic_store(&g_mqtt_connected, false);
        atomic_store(&g_mqtt_started, false);
    }

    if (!g_device_sn[0]) {
        ESP_LOGE(TAG, "SN not set");
        return false;
    }
    ESP_LOGD(TAG, "Loaded SN: %s", g_device_sn);

    if (!g_device_key[0]) {
        ESP_LOGE(TAG, "MQTT device key is not provisioned");
        return false;
    }

    char broker_host[64] = MQTT_DEFAULT_HOST;
    uint16_t broker_port = MQTT_DEFAULT_PORT;
    storage_get_mqtt(broker_host, sizeof(broker_host), &broker_port);
    bool custom_broker = false;
#if defined(PANEL_FULL_DIRECT) && defined(ESP_PLATFORM)
    const panel_servers_t *servers=panel_servers_active();
    if(servers->mqtt_host[0])strlcpy(broker_host,servers->mqtt_host,sizeof(broker_host));
    if(servers->mqtt_port)broker_port=servers->mqtt_port;
    custom_broker=servers->mqtt_host[0] || servers->mqtt_port;
#if CONFIG_PANEL_ENDPOINT_MIGRATION
    panel_endpoint_t endpoint;
    if(panel_endpoint_migration_route(&endpoint)){
        strlcpy(broker_host,endpoint.host,sizeof(broker_host));
        broker_port=endpoint.port;
        custom_broker=true;
    }
#endif
#endif
    const bool fallback_allowed = !custom_broker && strcmp(broker_host, MQTT_DEFAULT_HOST) == 0;
    atomic_store(&g_broker_fallback_allowed, fallback_allowed);
    const char *connect_host = mqtt_broker_route_select(
        broker_host, MQTT_DEFAULT_HOST, MQTT_DEFAULT_FALLBACK_IP,
        atomic_load(&g_use_broker_ip_fallback));
    snprintf(g_mqtt_uri, sizeof(g_mqtt_uri), "mqtts://%s:%u",
             connect_host, broker_port);
    ESP_LOGD(TAG, "Broker: %s", g_mqtt_uri);
    if (connect_host != broker_host) {
        ESP_LOGW(TAG, "Using default broker IP fallback for this boot");
    }

    snprintf(g_status_topic, sizeof(g_status_topic), PROTO_TOPIC_FMT,
             g_device_sn, PROTO_TOPIC_STATUS);
    snprintf(g_lwt_payload, sizeof(g_lwt_payload),
             "{\"t\":0,\"v\":%d,\"data\":{\"online\":false}}",
             PROTO_ENVELOPE_VERSION);

    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri = g_mqtt_uri,
        .credentials.username = MQTT_USERNAME,
        .credentials.authentication.password = MQTT_PASSWORD,
        .credentials.client_id = g_device_sn,
        .session.last_will = {
            .topic = g_status_topic,
            .msg = g_lwt_payload,
            .qos = 1,
            .retain = 1,
        },
        /* 自有固定服务器: 不配置 CA, 配合 CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY 跳过证书验证 (TLS 加密仍在; OTA 固件有 Ed25519 签名兜底) */
#if defined(PANEL_FULL_DIRECT) && defined(ESP_PLATFORM)
        .broker.verification.crt_bundle_attach = custom_broker?esp_crt_bundle_attach:NULL,
#endif
        .broker.verification.skip_cert_common_name_check = !custom_broker,
        .network.reconnect_timeout_ms = 10000,
        /* The main loop arbitrates BLE/TLS memory before every attempt. An
         * SDK auto-reconnect would bypass that gate after BLE is restored. */
        .network.disable_auto_reconnect = true,
#ifdef PANEL_FULL_DIRECT
        /* The panel can reconnect over high-latency links. Give TLS and
         * QoS 1 retransmits time to make progress before dropping the session. */
        .network.timeout_ms = 20000,
#else
        .network.timeout_ms = 10000,
#endif
        .session.keepalive = MQTT_KEEPALIVE,
        .task.stack_size = MQTT_TASK_STACK_SIZE,
#ifdef PANEL_FULL_DIRECT
        /* RX events are reassembled by offset below. ESP-MQTT fragments
         * larger outgoing packets across its transmit buffer. */
        .buffer.size = 1024,
        .buffer.out_size = 1024,
        .outbox.limit = 4096,
#endif
    };

    g_mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
    if (!g_mqtt_client) {
        ESP_LOGE(TAG, "Failed to create esp_mqtt_client");
        return false;
    }

    esp_mqtt_client_register_event(g_mqtt_client, ESP_EVENT_ANY_ID,
                                   mqtt_event_handler, NULL);

    /* Reserve a contiguous stack + TCB allowance before Wi-Fi/BLE fragment
     * the heap, but do not start transport/DNS until DHCP and memory admission. */
    g_start_reserve = heap_caps_malloc(MQTT_START_RESERVE_SIZE,
                                       MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!g_start_reserve) {
        ESP_LOGW(TAG, "MQTT task memory reservation unavailable; start will retry");
    }

    ESP_LOGD(TAG, "MQTT client initialized: %s", g_mqtt_uri);
    return true;
}

bool mqtt_connect(void)
{
    if (atomic_load(&g_local_paused)) return false;
    if (!g_mqtt_client) return false;
    if (atomic_load(&g_mqtt_connected)) return true;
    if (!wifi_sta_is_connected() || !atomic_load(&g_connect_allowed) ||
        atomic_load(&g_mqtt_connecting)) return false;
#ifdef PANEL_FULL_DIRECT
    if (atomic_load(&g_cache_flush_running)) return false;
#endif

    const int64_t now = esp_timer_get_time() / 1000;
    if (now < g_next_start_ms) return false;
    g_next_start_ms = now + MQTT_START_RETRY_MS;
    if (g_disconnect_start_ms == 0) {
        g_disconnect_start_ms = now ? now : 1;
    }
    atomic_store(&g_mqtt_connecting, true);
    atomic_store(&g_transport_entered, false);
    atomic_store(&g_connect_attempt_ms, now);
    esp_err_t err;
    if (atomic_load(&g_mqtt_started)) {
        mqtt_log_tls_memory("reconnect_admitted");
        err = esp_mqtt_client_reconnect(g_mqtt_client);
    } else {
        heap_caps_free(g_start_reserve);
        g_start_reserve = NULL;
        ESP_LOGW(TAG, "Starting MQTT after DHCP: %s", g_mqtt_uri);
        mqtt_log_tls_memory("task_start");
        err = esp_mqtt_client_start(g_mqtt_client);
    }
    if (err != ESP_OK) {
        atomic_store(&g_mqtt_connecting, false);
        mqtt_log_tls_memory("task_start_failed");
        ESP_LOGE(TAG, "MQTT start/reconnect failed: %s", esp_err_to_name(err));
        return false;
    }

    atomic_store(&g_mqtt_started, true);
    g_next_start_ms = 0;
    return true;
}

void mqtt_set_connect_allowed(bool allowed)
{
    atomic_store(&g_connect_allowed, allowed);
}

bool mqtt_is_connecting(void)
{
    return atomic_load(&g_mqtt_connecting);
}

bool mqtt_pause_for_local(void)
{
    /* Called under the OTA administrative admission guard. New cloud work is
     * excluded before waiting for the existing PUBACK worker to drain. */
    atomic_store(&g_local_paused, true);
    atomic_store(&g_connect_allowed, false);
    if (atomic_load(&g_mqtt_connecting) ||
        atomic_load(&g_cache_flush_running)) return false;
    mqtt_disconnect();
    mqtt_log_tls_memory("released_for_local_ble");
    return true;
}

bool mqtt_resume_after_local(void)
{
    /* Do not recreate an 8KB task or reserve while BLE is still resident. */
    if (!g_mqtt_client && !mqtt_init(g_msg_handler_saved)) return false;
    atomic_store(&g_local_paused, false);
    return true;
}

bool mqtt_is_paused_for_local(void)
{
    return atomic_load(&g_local_paused);
}

void mqtt_poll_connection(void)
{
    /* IDF can exit its task on transport-allocation failure without sending
     * ERROR/DISCONNECTED. Before BEFORE_CONNECT there is no socket or DNS
     * operation in the silent-failure case. Once transport is entered, IDF
     * owns the configured network timeout. */
    if (!atomic_load(&g_mqtt_connecting) ||
        atomic_load(&g_transport_entered)) return;
    const int64_t now = esp_timer_get_time() / 1000;
    if (now - atomic_load(&g_connect_attempt_ms) < MQTT_TRANSPORT_START_TIMEOUT_MS)
        return;
    ESP_LOGW(TAG, "MQTT transport task did not start; rebuilding client");
    mqtt_force_restart();
    g_next_start_ms = now + MQTT_START_RETRY_MS;
}

void mqtt_disconnect(void)
{
    atomic_store(&g_connect_allowed, false);
    cloud_binding_subscription(false);
    g_binding_subscription_id = -1;
    mqtt_rx_reset();
    if (g_mqtt_client) {
        esp_mqtt_client_stop(g_mqtt_client);
        esp_mqtt_client_destroy(g_mqtt_client);
        g_mqtt_client = NULL;
    }
    atomic_store(&g_mqtt_connected, false);
    atomic_store(&g_mqtt_started, false);
    atomic_store(&g_mqtt_connecting, false);
    heap_caps_free(g_start_reserve);
    g_start_reserve = NULL;
    g_next_start_ms = 0;
}

/* 发布核心: 拼接主题前缀 + 信封。
 * allow_cache=false → 只实时发, 断连即丢 (调试日志之类补传无价值的上行,
 * 不该挤占离线缓存里遥测的补传槽位)。
 * 注意: 这里不碰遥测计时器 —— 心跳周期只由 telemetry_tick 管理; 曾经"任何上行
 * 都重置心跳计时器"会让 90s 在线上报不断推后 180s 心跳, 正常周期下心跳永不发出。 */
static bool cache_message(const char *topic,const char *data,uint32_t timestamp,uint16_t version)
{
    char route[64];
    return cache_route_encode(topic,version,route,sizeof(route)) &&
           offline_cache_add(route,data,timestamp);
}

static int publish_core(const char *sub_topic, const char *data, int qos,
                        int retain, bool allow_cache, uint16_t version)
{
    if (!sub_topic || !data) {
        return -2;
    }

    char full_topic[128];
    int n = snprintf(full_topic, sizeof(full_topic), "cs_inv/%s/%s",
                     g_device_sn, sub_topic);
    if (n < 0 || n >= (int)sizeof(full_topic)) {
        return -3;
    }

    if (atomic_load(&g_local_paused) || !g_mqtt_client ||
        !atomic_load(&g_mqtt_connected)) {
        if (!allow_cache) {
            return -1;
        }
        bool stored = cache_message(sub_topic, data, 0, version);
        if (!stored) ESP_LOGW(TAG, "Cache rejected: %s", sub_topic);
        return stored ? 1 : -1;
    }

    uint32_t timestamp = (uint32_t)time(NULL);
    char *full_payload = NULL;
    size_t payload_len = 0;
    const int format_result = mqtt_envelope_build(data, timestamp, version,
                                                   &full_payload, &payload_len);
    if (format_result != 0) {
        ESP_LOGE(TAG, "MQTT envelope build failed: code=%d free=%u max=%u",
                 format_result, (unsigned)esp_get_free_heap_size(),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        return format_result;
    }

    int msg_id;
#ifdef PANEL_FULL_DIRECT
    if (!allow_cache && qos == 1) {
        /* Copy QoS1 responses into the outbox so TLS writes run after the
         * command callback returns and releases its parsed JSON. */
        msg_id = esp_mqtt_client_enqueue(g_mqtt_client, full_topic,
                                         full_payload, (int)payload_len, qos, retain, true);
    } else
#endif
    msg_id = esp_mqtt_client_publish(g_mqtt_client, full_topic,
                                         full_payload, (int)payload_len, qos, retain);
    free(full_payload);
    if (msg_id >= 0) {
        return 0;
    }
    if (!allow_cache) {
        return -4;
    }
    return cache_message(sub_topic, data, timestamp, version) ? 1 : -4;
}

/* 清掉指定 SN 的 retained status (空载荷 + retain=1 = 让 broker 删除该保留消息)。
 * 用途: SN 从 MAC 派生值换成 ARM 真实值后, 旧主题上的 retained 会变成"幽灵设备"
 * 永久挂在设备列表里 (2026-08-15 那批 L10<MAC> 主题就是这么留下的);
 * 换 SN 前先把旧的清掉, 一次到位。 */
void mqtt_clear_retained_status(const char *sn)
{
    if (!sn || !sn[0] || !g_mqtt_client || !atomic_load(&g_mqtt_connected)) {
        return;
    }
    char topic[128];
    int n = snprintf(topic, sizeof(topic), PROTO_TOPIC_FMT, sn, PROTO_TOPIC_STATUS);
    if (n <= 0 || n >= (int)sizeof(topic)) return;
    esp_mqtt_client_publish(g_mqtt_client, topic, "", 0, 1, 1);
    ESP_LOGW(TAG, "cleared retained status of old SN: %s", sn);
}

int mqtt_publish(const char *sub_topic, const char *data, int len, int qos,
                 int retain)
{
    if (len < 0) {
        return -2;
    }
    return publish_core(sub_topic, data, qos, retain, true, PROTO_ENVELOPE_VERSION);
}

int mqtt_publish_volatile(const char *sub_topic, const char *data, int len,
                          int qos)
{
    if (len < 0) {
        return -2;
    }
    return publish_core(sub_topic, data, qos, 0, false, PROTO_ENVELOPE_VERSION);
}

/* V3 run snapshots retain their original envelope version in offline storage. */
int mqtt_publish_heartbeat_raw(const char *sub_topic, const char *data, int len)
{
    if (len < 0) {
        return -2;
    }
    return publish_core(sub_topic, data, 0, 0, true,
                        PROTO_HEARTBEAT_ENVELOPE_VERSION);
}

void mqtt_publish_ota_trace(const char *stage, const char *detail)
{
    char buf[512];
    size_t n = 0;
    const char *p;

    if (!stage) stage = "";
    if (!detail) detail = "";

    n += (size_t)snprintf(buf + n, sizeof(buf) - n, "{\"stage\":\"");
    for (p = stage; *p && n + 4 < sizeof(buf); ++p) {
        buf[n++] = (*p == '"' || *p == '\\') ? '\'' : *p;
    }
    n += (size_t)snprintf(buf + n, sizeof(buf) - n, "\",\"detail\":\"");
    for (p = detail; *p && n + 8 < sizeof(buf); ++p) {
        const unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') {
            buf[n++] = '\'';            /* JSON 里不能裸传引号/反斜杠 */
        } else if (c < 0x20) {
            buf[n++] = ' ';             /* 控制字符(含换行)替换为空格, 保持单行 */
        } else {
            buf[n++] = (char)c;         /* ASCII 与 UTF-8 原样保留 */
        }
    }
    /* 若在 UTF-8 多字节字符中间被截断, 回退到完整字符边界, 免得 JSON 非法 */
    while (n > 0) {
        const unsigned char c = (unsigned char)buf[n - 1];
        if ((c & 0xC0) == 0x80) { n--; continue; }  /* 续字节: 继续回退 */
        if (c >= 0xC0) { n--; }                     /* 首字节: 整个字符丢弃 */
        break;
    }
    if (n + 3 >= sizeof(buf)) return;

    n += (size_t)snprintf(buf + n, sizeof(buf) - n, "\"}");
    mqtt_publish_volatile(PROTO_TOPIC_OTA_DEBUG, buf, (int)n, 0);
}

int mqtt_subscribe(const char *sub_topic, int qos)
{
    if (!g_mqtt_client || !atomic_load(&g_mqtt_connected)) {
        return -1;
    }
    if (!sub_topic) {
        return -2;
    }

    char full_topic[128];
    int n = snprintf(full_topic, sizeof(full_topic), PROTO_TOPIC_FMT,
                     g_device_sn, sub_topic);
    if (n < 0 || n >= (int)sizeof(full_topic)) {
        return -3;
    }

    int msg_id = esp_mqtt_client_subscribe(g_mqtt_client, full_topic, qos);
    return (msg_id >= 0) ? 0 : -4;
}

bool mqtt_is_connected(void)
{
    return atomic_load(&g_mqtt_connected);
}

const char *mqtt_get_client_id(void)
{
    return g_device_sn;
}

void mqtt_flush_offline_cache(void)
{
    if (atomic_load(&g_local_paused) || atomic_load(&g_cache_flush_paused)) return;
    if (!g_mqtt_client || !atomic_load(&g_mqtt_connected)) {
        return;
    }

    int cached = offline_cache_count();
    if (cached == 0) {
        atomic_store(&g_flush_pending, false);
        return;
    }
#ifdef PANEL_FULL_DIRECT
    if (esp_timer_get_time() / 1000 - atomic_load(&g_connected_since_ms) < MQTT_REPLAY_SETTLE_MS)
        return;
    if (!mqtt_replay_has_room(OFFLINE_FLUSH_TASK_STACK + MQTT_REPLAY_KEEP_FREE,
                              OFFLINE_FLUSH_TASK_STACK + 512U)) {
        mqtt_log_tls_memory("cache_replay_deferred");
        return;
    }
#endif

    if (atomic_exchange(&g_flush_pending, false)) {
        ESP_LOGD(TAG, "Flushing %d cached items (priority)...", cached);
    }

    bool expected = false;
    if (!atomic_compare_exchange_strong(&g_cache_flush_running,
                                        &expected, true)) {
        return;
    }
    /* Close the admission race with OTA: a pause either observes our running
     * claim or we observe its gate before allocating the task/JSON batch. */
    if (atomic_load(&g_cache_flush_paused) || atomic_load(&g_local_paused)) {
        atomic_store(&g_cache_flush_running, false);
        return;
    }
    if (xTaskCreate(offline_cache_flush_task, "cache_flush",
                    OFFLINE_FLUSH_TASK_STACK, NULL, 4, NULL) != pdPASS) {
        atomic_store(&g_cache_flush_running, false);
        ESP_LOGE(TAG, "Failed to create offline cache flush task");
    }
}

bool mqtt_set_cache_flush_paused(bool paused)
{
    atomic_store(&g_cache_flush_paused, paused);
    return !atomic_load(&g_cache_flush_running);
}

bool mqtt_is_stuck(int64_t timeout_ms)
{
    if (atomic_load(&g_local_paused)) return false;
    if (atomic_load(&g_mqtt_connected)) return false;
    if (atomic_load(&g_broker_fallback_pending)) return true;
    if (g_disconnect_start_ms == 0) return false;
    /* 连续重启次数越多, 超时越长 (上限 10 分钟) */
    int64_t effective = timeout_ms * (1 + g_force_restart_count);
    if (effective > 600000) effective = 600000;
    int64_t now = esp_timer_get_time() / 1000;
    return (now - g_disconnect_start_ms) >= effective;
}

void mqtt_force_restart(void)
{
    if (atomic_load(&g_local_paused)) return;
    const bool broker_fallback =
        atomic_exchange(&g_broker_fallback_pending, false);
    g_force_restart_count++;
    ESP_LOGW(TAG, "Force restarting MQTT client (count=%d, broker_fallback=%d)",
             g_force_restart_count, broker_fallback);
    mqtt_disconnect();
    if (!mqtt_init(g_msg_handler_saved)) {
        ESP_LOGE(TAG, "MQTT client reinitialization failed");
    }
}
