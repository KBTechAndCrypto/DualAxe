#include "esp_log.h"
#include "esp_system.h"
#include "system.h"
#include "global_state.h"
#include <lwip/tcpip.h>
#include "stratum_v1_task.h"
#include "stratum_api.h"
#include "stratum_socket.h"
#include "protocol_coordinator.h"
#include "connect.h"
#include "work_queue.h"
#include <esp_sntp.h>
#include "esp_timer.h"
#include "esp_transport.h"
#include <stdbool.h>
#include <string.h>
#include "utils.h"
#include "coinbase_decoder.h"
#include <esp_heap_caps.h>
#include "esp_transport_ssl.h"
#include "freertos/task.h"
#include <errno.h>
#include "mining.h"

#define MAX_RETRY_ATTEMPTS 3
#define MAX_CRITICAL_RETRY_ATTEMPTS 5
#define MAX_EXTRANONCE_2_LEN 32

#define PORT CONFIG_STRATUM_PORT
#define STRATUM_URL CONFIG_STRATUM_URL
#define STRATUM_TLS CONFIG_STRATUM_TLS
#define STRATUM_CERT CONFIG_STRATUM_CERT

#define FALLBACK_PORT CONFIG_FALLBACK_STRATUM_PORT
#define FALLBACK_STRATUM_URL CONFIG_FALLBACK_STRATUM_URL
#define FALLBACK_STRATUM_TLS CONFIG_FALLBACK_STRATUM_TLS
#define FALLBACK_STRATUM_CERT CONFIG_FALLBACK_STRATUM_CERT

#define STRATUM_PW CONFIG_STRATUM_PW
#define FALLBACK_STRATUM_PW CONFIG_FALLBACK_STRATUM_PW
#define STRATUM_DIFFICULTY CONFIG_STRATUM_DIFFICULTY

#define TRANSPORT_TIMEOUT_MS 5000

#define BUFFER_SIZE 1024
#define MAX_ACTIVE_JOB_IDS 16

static const char *TAG = "stratum_v1_task";

static bool add_active_job_id(char **active_job_ids, int *count, const char *job_id)
{
    for (int i = 0; i < *count; i++) {
        if (active_job_ids[i] && strcmp(active_job_ids[i], job_id) == 0) {
            return false;
        }
    }
    if (*count < MAX_ACTIVE_JOB_IDS) {
        active_job_ids[*count] = strdup(job_id);
        if (active_job_ids[*count]) {
            (*count)++;
        }
    } else {
        free(active_job_ids[0]);
        for (int i = 1; i < MAX_ACTIVE_JOB_IDS; i++) {
            active_job_ids[i - 1] = active_job_ids[i];
        }
        active_job_ids[MAX_ACTIVE_JOB_IDS - 1] = strdup(job_id);
    }
    return true;
}

static void clear_active_job_ids(char **active_job_ids, int *count)
{
    for (int i = 0; i < *count; i++) {
        free(active_job_ids[i]);
        active_job_ids[i] = NULL;
    }
    *count = 0;
}

static StratumApiV1Message stratum_api_v1_message = {};

static int stratum_get_next_uid(GlobalState * GLOBAL_STATE)
{
    taskENTER_CRITICAL(&GLOBAL_STATE->stratum_mux);
    int uid = GLOBAL_STATE->send_uid++;
    taskEXIT_CRITICAL(&GLOBAL_STATE->stratum_mux);
    return uid;
}


static void stratum_v1_reset_uid(GlobalState *GLOBAL_STATE)
{
    ESP_LOGI(TAG, "Resetting stratum uid");
    taskENTER_CRITICAL(&GLOBAL_STATE->stratum_mux);
    GLOBAL_STATE->send_uid = 1;
    taskEXIT_CRITICAL(&GLOBAL_STATE->stratum_mux);
}

void stratum_v1_close_connection(GlobalState *GLOBAL_STATE)
{
    ESP_LOGE(TAG, "Shutting down socket and restarting...");
    taskENTER_CRITICAL(&GLOBAL_STATE->stratum_mux);
    esp_transport_handle_t transport = GLOBAL_STATE->transport;
    GLOBAL_STATE->transport = NULL;
    taskEXIT_CRITICAL(&GLOBAL_STATE->stratum_mux);

    if (transport != NULL) {
        esp_transport_close(transport);
    }
    SYSTEM_clean_jobs_queue(GLOBAL_STATE);
    vTaskDelay(1000 / portTICK_PERIOD_MS);
}

static void decode_mining_notification(GlobalState * GLOBAL_STATE, const mining_notify *mining_notification)
{
    mining_notification_result_t *result = heap_caps_malloc(sizeof(mining_notification_result_t), MALLOC_CAP_SPIRAM);
    if (!result) {
        ESP_LOGE(TAG, "Failed to allocate result in PSRAM");
        return;
    }
    memset(result, 0, sizeof(mining_notification_result_t));

    uint16_t pool_idx = GLOBAL_STATE->SYSTEM_MODULE.is_using_fallback ? GLOBAL_STATE->SYSTEM_MODULE.secondary_pool_index : GLOBAL_STATE->SYSTEM_MODULE.primary_pool_index;
    const char *user = GLOBAL_STATE->SYSTEM_MODULE.pools[pool_idx].user;
    bool decode_coinbase_tx = GLOBAL_STATE->SYSTEM_MODULE.pools[pool_idx].decode_coinbase_tx;

    if (coinbase_process_notification(mining_notification,
                                     GLOBAL_STATE->extranonce_str,
                                     GLOBAL_STATE->extranonce_2_len,
                                     user,
                                     decode_coinbase_tx,
                                     result) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to process mining notification");
        free(result);
        return;
    }

    // Update network difficulty
    GLOBAL_STATE->network_nonce_diff = (uint64_t) result->network_difficulty;
    suffixString(result->network_difficulty, GLOBAL_STATE->network_diff_string, DIFF_STRING_SIZE, 0);

    // Update block height
    if (result->block_height != GLOBAL_STATE->block_height) {
        ESP_LOGI(TAG, "Block height %d", result->block_height);
        GLOBAL_STATE->block_height = result->block_height;
    }

    // Update block signals (BIP-110, BIP-54, etc.)
    GLOBAL_STATE->block_signals_count = 0;
    if (result->bip54_signaling) {
        strncpy(GLOBAL_STATE->block_signals[GLOBAL_STATE->block_signals_count], "BIP-54", MAX_BLOCK_SIGNAL_LEN - 1);
        GLOBAL_STATE->block_signals[GLOBAL_STATE->block_signals_count][MAX_BLOCK_SIGNAL_LEN - 1] = '\0';
        GLOBAL_STATE->block_signals_count++;
        ESP_LOGI(TAG, "BIP-54 signaling detected");
    }
    if (result->bip110_signaling) {
        strncpy(GLOBAL_STATE->block_signals[GLOBAL_STATE->block_signals_count], "BIP-110", MAX_BLOCK_SIGNAL_LEN - 1);
        GLOBAL_STATE->block_signals[GLOBAL_STATE->block_signals_count][MAX_BLOCK_SIGNAL_LEN - 1] = '\0';
        GLOBAL_STATE->block_signals_count++;
        ESP_LOGI(TAG, "BIP-110 signaling detected");
    }

    // Update scriptsig
    if (result->scriptsig) {
        if (strcmp(result->scriptsig, GLOBAL_STATE->scriptsig) != 0) {
            ESP_LOGI(TAG, "Scriptsig: %s", result->scriptsig);
            strncpy(GLOBAL_STATE->scriptsig, result->scriptsig, sizeof(GLOBAL_STATE->scriptsig) - 1);
            GLOBAL_STATE->scriptsig[sizeof(GLOBAL_STATE->scriptsig) - 1] = '\0';
        }
        free(result->scriptsig);
    }

    // Update coinbase outputs
    // Safety guard: ensure output_count doesn't exceed array capacity
    if (result->output_count > MAX_COINBASE_TX_OUTPUTS) {
        result->output_count = MAX_COINBASE_TX_OUTPUTS;
    }

    GLOBAL_STATE->coinbase_value_total_satoshis = result->total_value_satoshis;
    ESP_LOGI(TAG, "Coinbase outputs: %d, total value: %llu%s", result->output_count, result->total_value_satoshis, result->decode_coinbase_tx ? " sats" : "");

    if (result->output_count != GLOBAL_STATE->coinbase_output_count ||
        memcmp(result->outputs, GLOBAL_STATE->coinbase_outputs, sizeof(coinbase_output_t) * result->output_count) != 0) {

        GLOBAL_STATE->coinbase_output_count = result->output_count;
        memcpy(GLOBAL_STATE->coinbase_outputs, result->outputs, sizeof(coinbase_output_t) * result->output_count);
        GLOBAL_STATE->coinbase_value_user_satoshis = result->user_value_satoshis;
        for (int i = 0; i < result->output_count; i++) {
            if (result->outputs[i].value_satoshis > 0) {
                if (result->outputs[i].is_user_output) {
                    ESP_LOGI(TAG, "  Output %d: %s (%llu sat) (Your payout address)", i, result->outputs[i].address, result->outputs[i].value_satoshis);
                } else {
                    ESP_LOGI(TAG, "  Output %d: %s (%llu sat)", i, result->outputs[i].address, result->outputs[i].value_satoshis);
                }
            } else {
                ESP_LOGI(TAG, "  Output %d: %s", i, result->outputs[i].address);
            }
        }
    }

    free(result);
}

void stratum_v1_task(void *pvParameters)
{
    GlobalState *GLOBAL_STATE = (GlobalState *)pvParameters;

    uint16_t pool_idx = GLOBAL_STATE->SYSTEM_MODULE.is_using_fallback ? GLOBAL_STATE->SYSTEM_MODULE.secondary_pool_index : GLOBAL_STATE->SYSTEM_MODULE.primary_pool_index;
    char *stratum_url = GLOBAL_STATE->SYSTEM_MODULE.pools[pool_idx].url;
    uint16_t port = GLOBAL_STATE->SYSTEM_MODULE.pools[pool_idx].port;

    // Set V1-specific free function for the work queue
    GLOBAL_STATE->stratum_queue.free_fn = (void (*)(void *))STRATUM_V1_free_mining_notify;

    STRATUM_V1_initialize_buffer();
    int retry_attempts = 0;
    int retry_critical_attempts = 0;

    char *active_job_ids[MAX_ACTIVE_JOB_IDS] = {0};
    int active_job_ids_count = 0;

    ESP_LOGI(TAG, "Opening connection to pool: %s:%d", stratum_url, port);
    while (1) {
        // Check if coordinator wants us to shut down
        if (protocol_coordinator_v1_should_shutdown()) {
            ESP_LOGI(TAG, "Coordinator requested shutdown, exiting");
            clear_active_job_ids(active_job_ids, &active_job_ids_count);
            protocol_coordinator_v1_exited();
            vTaskDelete(NULL);
        }

        if (!GLOBAL_STATE->ASIC_initalized) {
            vTaskDelay(1000 / portTICK_PERIOD_MS);
            continue;
        }

        if (!wifi_is_connected()) {
            ESP_LOGI(TAG, "WiFi disconnected, attempting to reconnect...");
            vTaskDelay(10000 / portTICK_PERIOD_MS);
            continue;
        }

        if (retry_attempts >= MAX_RETRY_ATTEMPTS)
        {
            // Notify the coordinator and exit. The coordinator owns the
            // "all pools unreachable" decision, pool swapping, and power-pause
            // recovery — see protocol_coordinator.c.
            ESP_LOGW(TAG, "Max V1 retry attempts reached (%d), notifying coordinator", retry_attempts);
            stratum_v1_close_connection(GLOBAL_STATE);
            clear_active_job_ids(active_job_ids, &active_job_ids_count);
            protocol_coordinator_notify_failure();
            vTaskDelete(NULL);
            return;
        }

        pool_idx = GLOBAL_STATE->SYSTEM_MODULE.is_using_fallback ? GLOBAL_STATE->SYSTEM_MODULE.secondary_pool_index : GLOBAL_STATE->SYSTEM_MODULE.primary_pool_index;
        stratum_url = GLOBAL_STATE->SYSTEM_MODULE.pools[pool_idx].url;
        port = GLOBAL_STATE->SYSTEM_MODULE.pools[pool_idx].port;

        clear_active_job_ids(active_job_ids, &active_job_ids_count);

        stratum_connection_info_t conn_info;
        if (stratum_socket_resolve(stratum_url, port, &conn_info) != ESP_OK) {
            ESP_LOGE(TAG, "Address resolution failed for %s", stratum_url);
            retry_attempts++;
            vTaskDelay(1000 / portTICK_PERIOD_MS);
            continue;
        }

        ESP_LOGI(TAG, "Connecting to: stratum+tcp://%s:%d (%s)", stratum_url, port, conn_info.host_ip);

        tls_mode tls = GLOBAL_STATE->SYSTEM_MODULE.pools[pool_idx].tls;
        char * cert = GLOBAL_STATE->SYSTEM_MODULE.pools[pool_idx].cert;
        retry_critical_attempts = 0;

        GLOBAL_STATE->transport = STRATUM_V1_transport_init(tls, cert);
        // Check if transport was initialized
        if (GLOBAL_STATE->transport == NULL) {
            ESP_LOGE(TAG, "Transport initialization failed.");
            if (++retry_critical_attempts > MAX_CRITICAL_RETRY_ATTEMPTS) {
                ESP_LOGE(TAG, "Max retry attempts reached, restarting...");
                esp_restart();
            }
            retry_attempts++;
            vTaskDelay(5000 / portTICK_PERIOD_MS);
            continue;
        }
        retry_critical_attempts = 0;

        // Use the already-resolved IP to avoid a second DNS lookup inside esp_transport_connect.
        // This prevents long DNS timeouts from blocking the lwIP stack and starving the HTTP server.
        if (tls != DISABLED) {
            esp_transport_ssl_set_common_name(GLOBAL_STATE->transport, stratum_url);
        }
        ESP_LOGI(TAG, "Transport initialized, connecting to %s:%d (%s)", stratum_url, port, conn_info.host_ip);
        esp_err_t ret = esp_transport_connect(GLOBAL_STATE->transport, conn_info.host_ip, port, TRANSPORT_TIMEOUT_MS);
        if (ret != ESP_OK) {
            retry_attempts++;
            ESP_LOGE(TAG, "Transport unable to connect to %s:%d (errno %d). Attempt: %d", stratum_url, port, ret, retry_attempts);
            // close the transport
            esp_transport_close(GLOBAL_STATE->transport);
            esp_transport_destroy(GLOBAL_STATE->transport);
            GLOBAL_STATE->transport = NULL;
            // instead of restarting, retry this every 5 seconds
            vTaskDelay(5000 / portTICK_PERIOD_MS);
            continue;
        }

        stratum_socket_set_options(GLOBAL_STATE->transport);

        const char *protocol = (conn_info.addr_family == AF_INET6) ? "IPv6" : "IPv4";
        const char *tls_status;

        switch (tls) {
            case DISABLED:     tls_status = ""; break;
            case BUNDLED_CRT:  tls_status = " (TLS)"; break;
            case CUSTOM_CRT:   tls_status = " (TLS Cert)"; break;
            default:           tls_status = ""; break;
        }

        snprintf(GLOBAL_STATE->SYSTEM_MODULE.pool_connection_info,
                 sizeof(GLOBAL_STATE->SYSTEM_MODULE.pool_connection_info),
                 "%s%s", protocol, tls_status);

        stratum_v1_reset_uid(GLOBAL_STATE);
        SYSTEM_clean_jobs_queue(GLOBAL_STATE);

        ///// Start Stratum Action
        // mining.configure - ID: 1
        STRATUM_V1_configure_version_rolling(GLOBAL_STATE->transport, stratum_get_next_uid(GLOBAL_STATE), &GLOBAL_STATE->version_mask);

        // mining.subscribe - ID: 2
        STRATUM_V1_subscribe(GLOBAL_STATE->transport, stratum_get_next_uid(GLOBAL_STATE), GLOBAL_STATE->DEVICE_CONFIG.family.asic.name);

        char *username = GLOBAL_STATE->SYSTEM_MODULE.pools[pool_idx].user;
        char *password = GLOBAL_STATE->SYSTEM_MODULE.pools[pool_idx].pass;

        int authorize_message_id = stratum_get_next_uid(GLOBAL_STATE);

        //mining.authorize - ID: 3
        STRATUM_V1_authorize(GLOBAL_STATE->transport, authorize_message_id, username, password);

        while (1) {
            // Check if coordinator wants us to shut down
            if (protocol_coordinator_v1_should_shutdown()) {
                ESP_LOGI(TAG, "Coordinator requested shutdown during recv loop, exiting");
                stratum_v1_close_connection(GLOBAL_STATE);
                clear_active_job_ids(active_job_ids, &active_job_ids_count);
                protocol_coordinator_v1_exited();
                vTaskDelete(NULL);
            }

            char *line = STRATUM_V1_receive_jsonrpc_line(GLOBAL_STATE->transport);
            if (!line) {
                ESP_LOGE(TAG, "Failed to receive JSON-RPC line, reconnecting...");
                retry_attempts++;
                stratum_v1_close_connection(GLOBAL_STATE);
                break;
            }

            if (!GLOBAL_STATE->ASIC_initalized) {
                free(line);
                ESP_LOGI(TAG, "Mining paused, disconnecting from pool");
                retry_attempts = 0;
                stratum_v1_close_connection(GLOBAL_STATE);
                break;
            }

            int64_t receive_time_us = esp_timer_get_time();

            bool reconnect_requested = false;
            if (!STRATUM_V1_parse(&stratum_api_v1_message, line)) {
                ESP_LOGE(TAG, "Failed to parse Stratum message, ignoring");
                STRATUM_V1_reset_message(&stratum_api_v1_message);
                free(line);
                continue;
            }
            free(line);

            switch (stratum_api_v1_message.method) {
                case METHOD_UNKNOWN:
                    // Should never happen
                    break;

                case MINING_NOTIFY:
                    {
                        mining_notify *notify = stratum_api_v1_message.mining_notification;
                        bool is_duplicate = false;
                        if (notify && notify->job_id) {
                            if (notify->clean_jobs) {
                                clear_active_job_ids(active_job_ids, &active_job_ids_count);
                            }
                            is_duplicate = !add_active_job_id(active_job_ids, &active_job_ids_count, notify->job_id);
                        }

                        if (is_duplicate) {
                            ESP_LOGW(TAG, "Ignoring duplicate notify for job %s", notify ? notify->job_id : "unknown");
                        } else {
                            GLOBAL_STATE->SYSTEM_MODULE.work_received++;
                            SYSTEM_notify_new_ntime(GLOBAL_STATE, stratum_api_v1_message.mining_notification->ntime);
                            if (stratum_api_v1_message.mining_notification->clean_jobs &&
                                (GLOBAL_STATE->stratum_queue.count > 0)) {
                                SYSTEM_clean_jobs_queue(GLOBAL_STATE);
                            }
                            if (GLOBAL_STATE->stratum_queue.count == QUEUE_SIZE) {
                                mining_notify *next_notify_json_str = (mining_notify *) queue_dequeue(&GLOBAL_STATE->stratum_queue);
                                STRATUM_V1_free_mining_notify(next_notify_json_str);
                            }
                            queue_enqueue(&GLOBAL_STATE->stratum_queue, stratum_api_v1_message.mining_notification);
                            decode_mining_notification(GLOBAL_STATE, stratum_api_v1_message.mining_notification);
                            stratum_api_v1_message.mining_notification = NULL;
                        }
                    }
                    break;

                case MINING_SET_DIFFICULTY:
                    ESP_LOGI(TAG, "Set pool difficulty: %.2f", stratum_api_v1_message.new_difficulty);
                    GLOBAL_STATE->pool_difficulty = stratum_api_v1_message.new_difficulty;
                    GLOBAL_STATE->new_set_mining_difficulty_msg = true;
                    break;

                case MINING_SET_VERSION_MASK:
                    ESP_LOGI(TAG, "Set version mask: %08lx", stratum_api_v1_message.version_mask);
                    GLOBAL_STATE->version_mask = stratum_api_v1_message.version_mask;
                    GLOBAL_STATE->new_stratum_version_rolling_msg = true;
                    break;

                case STRATUM_RESULT_CONFIGURE:
                    if (stratum_api_v1_message.response_success) {
                        ESP_LOGI(TAG, "Configure result accepted, version mask: %08lx", stratum_api_v1_message.version_mask);
                        GLOBAL_STATE->version_mask = stratum_api_v1_message.version_mask;
                        GLOBAL_STATE->new_stratum_version_rolling_msg = true;
                        protocol_coordinator_notify_success();
                    } else {
                        ESP_LOGE(TAG, "Configure result rejected: %s", stratum_api_v1_message.error_str);
                    }
                    break;

                case MINING_SET_EXTRANONCE:
                case STRATUM_RESULT_SUBSCRIBE:
                    // Validate extranonce_2_len to prevent buffer overflow
                    if (stratum_api_v1_message.extranonce_2_len > MAX_EXTRANONCE_2_LEN) {
                        ESP_LOGW(TAG, "Extranonce_2_len %d exceeds maximum %d, clamping to maximum",
                                 stratum_api_v1_message.extranonce_2_len, MAX_EXTRANONCE_2_LEN);
                        stratum_api_v1_message.extranonce_2_len = MAX_EXTRANONCE_2_LEN;
                    }
                    ESP_LOGI(TAG, "Set extranonce: %s, extranonce_2_len: %d", stratum_api_v1_message.extranonce_str, stratum_api_v1_message.extranonce_2_len);
                    {
                        char *old_extranonce_str = GLOBAL_STATE->extranonce_str;
                        GLOBAL_STATE->extranonce_str = stratum_api_v1_message.extranonce_str;
                        stratum_api_v1_message.extranonce_str = NULL;
                        GLOBAL_STATE->extranonce_2_len = stratum_api_v1_message.extranonce_2_len;
                        free(old_extranonce_str);
                        GLOBAL_STATE->reset_extranonce2 = true;
                    }
                    break;

                case MINING_PING:
                    STRATUM_V1_pong(GLOBAL_STATE->transport, stratum_api_v1_message.message_id);
                    break;

                case CLIENT_RECONNECT:
                    ESP_LOGE(TAG, "Pool requested client reconnect...");
                    stratum_v1_close_connection(GLOBAL_STATE);
                    reconnect_requested = true;
                    break;

                case CLIENT_SHOW_MESSAGE:
                    break;

                case CLIENT_GET_VERSION:
                    STRATUM_V1_send_version(GLOBAL_STATE->transport, stratum_api_v1_message.message_id);
                    break;
                case STRATUM_RESULT:
                    {
                        float response_time_ms = STRATUM_V1_get_response_time_ms(stratum_api_v1_message.message_id, receive_time_us);
                        if (response_time_ms >= 0) {
                            if (stratum_api_v1_message.response_success) {
                                ESP_LOGI(TAG, "message result accepted");
                                ESP_LOGI(TAG, "Stratum response time: %.1f ms", response_time_ms);
                                GLOBAL_STATE->SYSTEM_MODULE.response_time = response_time_ms;
                                SYSTEM_notify_accepted_share(GLOBAL_STATE);
                            } else {
                                ESP_LOGW(TAG, "message result rejected: %s", stratum_api_v1_message.error_str);
                                SYSTEM_notify_rejected_share(GLOBAL_STATE, stratum_api_v1_message.error_str);
                            }
                        } else {
                            // Reset retry attempts after successfully receiving data.
                            retry_attempts = 0;
                            // Tell the coordinator setup succeeded so it clears its
                            // failure counter and pools_unavailable.
                            protocol_coordinator_notify_success();
                            if (stratum_api_v1_message.response_success) {
                                ESP_LOGI(TAG, "setup message accepted");
                                if (stratum_api_v1_message.message_id == authorize_message_id) {
                                    uint16_t difficulty = GLOBAL_STATE->SYSTEM_MODULE.pools[pool_idx].difficulty;
                                    if (difficulty > 0) {
                                        STRATUM_V1_suggest_difficulty(GLOBAL_STATE->transport, stratum_get_next_uid(GLOBAL_STATE), difficulty);
                                    }
                                    bool extranonce_subscribe = GLOBAL_STATE->SYSTEM_MODULE.pools[pool_idx].extranonce_subscribe;
                                    if (extranonce_subscribe) {
                                        STRATUM_V1_extranonce_subscribe(GLOBAL_STATE->transport, stratum_get_next_uid(GLOBAL_STATE));
                                    }
                                }
                            } else {
                                ESP_LOGE(TAG, "setup message rejected: %s", stratum_api_v1_message.error_str);
                            }
                        }
                    }
                    break;
            }
            STRATUM_V1_reset_message(&stratum_api_v1_message);
            if (reconnect_requested) {
                break;
            }
        }
    }
    clear_active_job_ids(active_job_ids, &active_job_ids_count);
    vTaskDelete(NULL);
}

// ---------------------------------------------------------------------------
// Dual pool mode
//
// One task per pool (slot 0 = pool A, slot 1 = pool B), each with its own socket,
// receive buffer, session state and work queue (GlobalState.pool[slot]). There is no
// protocol coordinator and no fallback here: a pool that fails is retried forever and
// meanwhile the other pool receives all jobs (see create_jobs_task). Single pool mode
// does not use any of this code.
// ---------------------------------------------------------------------------

#define DUAL_RETRY_DELAY_MS 5000
#define DUAL_RECONNECT_DELAY_MS 1000

typedef struct {
    GlobalState *gs;
    int slot;
} dual_slot_arg_t;

static dual_slot_arg_t s_dual_args[MAX_POOL_SLOTS];

static int dual_next_uid(GlobalState *gs, int slot)
{
    taskENTER_CRITICAL(&gs->stratum_mux);
    int uid = gs->pool[slot].send_uid++;
    taskEXIT_CRITICAL(&gs->stratum_mux);
    return uid;
}

// All writes to a pool socket go through tx_lock, because the result task submits
// shares on the same socket while this task answers pings.
#define DUAL_TX(pc, call) ({ pthread_mutex_lock(&(pc)->tx_lock); int _r = (call); pthread_mutex_unlock(&(pc)->tx_lock); _r; })

static void dual_close_transport(GlobalState *gs, int slot)
{
    PoolConn *pc = &gs->pool[slot];

    pthread_mutex_lock(&pc->tx_lock);
    esp_transport_handle_t transport = pc->transport;
    pc->transport = NULL;
    if (transport != NULL) {
        esp_transport_close(transport);
        esp_transport_destroy(transport);
    }
    pthread_mutex_unlock(&pc->tx_lock);
}

// Decode block height, scriptsig and coinbase of a job and store them in the block info of
// this pool. Pool A is mirrored into the global block fields that the single pool screens
// and API fields read.
static void dual_decode_notification(GlobalState *gs, int slot, const mining_notify *notification)
{
    PoolConn *pc = &gs->pool[slot];
    const PoolConfig *pool = &gs->SYSTEM_MODULE.pools[pc->pool_index];

    mining_notification_result_t *result = heap_caps_malloc(sizeof(mining_notification_result_t), MALLOC_CAP_SPIRAM);
    if (!result) {
        ESP_LOGE(TAG, "[pool %c] Failed to allocate result in PSRAM", 'A' + slot);
        return;
    }
    memset(result, 0, sizeof(mining_notification_result_t));

    // extranonce_str is replaced by this task only, but keep the copy under the lock anyway
    pthread_mutex_lock(&gs->pool_lock);
    char *extranonce = strdup(pc->extranonce_str ? pc->extranonce_str : "");
    int extranonce_2_len = pc->extranonce_2_len;
    pthread_mutex_unlock(&gs->pool_lock);
    if (!extranonce) {
        free(result);
        return;
    }

    esp_err_t err = coinbase_process_notification(notification, extranonce, extranonce_2_len,
                                                  pool->user, pool->decode_coinbase_tx, result);
    free(extranonce);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "[pool %c] Failed to process mining notification", 'A' + slot);
        free(result);
        return;
    }

    if (result->output_count > MAX_COINBASE_TX_OUTPUTS) {
        result->output_count = MAX_COINBASE_TX_OUTPUTS;
    }

    pthread_mutex_lock(&gs->pool_lock);
    PoolBlockInfo *block = &pc->block;

    block->network_nonce_diff = (uint64_t) result->network_difficulty;
    suffixString(result->network_difficulty, block->network_diff_string, DIFF_STRING_SIZE, 0);

    if (result->block_height != block->height) {
        ESP_LOGI(TAG, "[pool %c] Block height %d", 'A' + slot, result->block_height);
        block->height = result->block_height;
    }

    block->block_signals_count = 0;
    if (result->bip54_signaling) {
        strlcpy(block->block_signals[block->block_signals_count++], "BIP-54", MAX_BLOCK_SIGNAL_LEN);
    }
    if (result->bip110_signaling) {
        strlcpy(block->block_signals[block->block_signals_count++], "BIP-110", MAX_BLOCK_SIGNAL_LEN);
    }

    if (result->scriptsig) {
        if (strcmp(result->scriptsig, block->scriptsig) != 0) {
            ESP_LOGI(TAG, "[pool %c] Scriptsig: %s", 'A' + slot, result->scriptsig);
            strlcpy(block->scriptsig, result->scriptsig, sizeof(block->scriptsig));
        }
        free(result->scriptsig);
    }

    block->coinbase_value_total_satoshis = result->total_value_satoshis;
    if (result->output_count != block->coinbase_output_count ||
        memcmp(result->outputs, block->coinbase_outputs, sizeof(coinbase_output_t) * result->output_count) != 0) {
        block->coinbase_output_count = result->output_count;
        memcpy(block->coinbase_outputs, result->outputs, sizeof(coinbase_output_t) * result->output_count);
        block->coinbase_value_user_satoshis = result->user_value_satoshis;
    }

    if (slot == 0) {
        gs->block_height = block->height;
        gs->network_nonce_diff = block->network_nonce_diff;
        strlcpy(gs->network_diff_string, block->network_diff_string, DIFF_STRING_SIZE);
        strlcpy(gs->scriptsig, block->scriptsig, sizeof(gs->scriptsig));
        gs->coinbase_value_total_satoshis = block->coinbase_value_total_satoshis;
        gs->coinbase_value_user_satoshis = block->coinbase_value_user_satoshis;
        gs->coinbase_output_count = block->coinbase_output_count;
        memcpy(gs->coinbase_outputs, block->coinbase_outputs, sizeof(coinbase_output_t) * block->coinbase_output_count);
        gs->block_signals_count = block->block_signals_count;
        memcpy(gs->block_signals, block->block_signals, sizeof(gs->block_signals));
    }
    pthread_mutex_unlock(&gs->pool_lock);

    free(result);
}

// One connection to one pool, from resolving the address until the connection ends.
// Returns true if the pool was authorized at some point (so the failure counter was reset).
static bool dual_serve_pool(GlobalState *gs, int slot, StratumApiV1Message *msg,
                            char **active_job_ids, int *active_job_ids_count)
{
    PoolConn *pc = &gs->pool[slot];
    const PoolConfig *pool = &gs->SYSTEM_MODULE.pools[pc->pool_index];
    const char pool_name = 'A' + slot;
    bool authorized = false;
    const char *end_reason = "Connection lost";

    // The pool strings can be replaced by a settings update at any time, work on copies
    char *url = strdup(pool->url ? pool->url : "");
    char *user = strdup(pool->user ? pool->user : "");
    char *pass = strdup(pool->pass ? pool->pass : "x");
    char *cert = pool->cert ? strdup(pool->cert) : NULL;
    const uint16_t port = pool->port;
    const tls_mode tls = pool->tls;
    const uint16_t suggested_difficulty = pool->difficulty;
    const bool extranonce_subscribe = pool->extranonce_subscribe;
    esp_transport_handle_t transport = NULL;

    if (!url || !user || !pass) {
        SYSTEM_pool_attempt_failed(gs, slot, "Out of memory");
        goto out;
    }

    clear_active_job_ids(active_job_ids, active_job_ids_count);

    stratum_connection_info_t conn_info;
    if (stratum_socket_resolve(url, port, &conn_info) != ESP_OK) {
        ESP_LOGE(TAG, "[pool %c] Address resolution failed for %s", pool_name, url);
        SYSTEM_pool_attempt_failed(gs, slot, "Pool unreachable");
        goto out;
    }

    ESP_LOGI(TAG, "[pool %c] Connecting to: stratum+tcp://%s:%d (%s)", pool_name, url, port, conn_info.host_ip);

    transport = STRATUM_V1_transport_init(tls, cert);
    if (transport == NULL) {
        ESP_LOGE(TAG, "[pool %c] Transport initialization failed", pool_name);
        SYSTEM_pool_attempt_failed(gs, slot, "Transport init failed");
        goto out;
    }
    if (tls != DISABLED) {
        esp_transport_ssl_set_common_name(transport, url);
    }
    if (esp_transport_connect(transport, conn_info.host_ip, port, TRANSPORT_TIMEOUT_MS) != ESP_OK) {
        ESP_LOGE(TAG, "[pool %c] Unable to connect to %s:%d", pool_name, url, port);
        esp_transport_close(transport);
        esp_transport_destroy(transport);
        transport = NULL;
        SYSTEM_pool_attempt_failed(gs, slot, "Pool unreachable");
        goto out;
    }
    stratum_socket_set_options(transport);

    // From here on the result task may submit shares on this socket
    SYSTEM_pool_session_reset(gs, slot);
    taskENTER_CRITICAL(&gs->stratum_mux);
    pc->send_uid = 1;
    taskEXIT_CRITICAL(&gs->stratum_mux);
    pthread_mutex_lock(&pc->tx_lock);
    pc->transport = transport;
    pthread_mutex_unlock(&pc->tx_lock);

    {
        const char *tls_status = (tls == BUNDLED_CRT) ? " (TLS)" : (tls == CUSTOM_CRT) ? " (TLS Cert)" : "";
        const char *protocol = (conn_info.addr_family == AF_INET6) ? "IPv6" : "IPv4";
        pthread_mutex_lock(&gs->pool_lock);
        snprintf(pc->connection_info, sizeof(pc->connection_info), "%s%s", protocol, tls_status);
        if (slot == 0) {
            strlcpy(gs->SYSTEM_MODULE.pool_connection_info, pc->connection_info, sizeof(gs->SYSTEM_MODULE.pool_connection_info));
        }
        pthread_mutex_unlock(&gs->pool_lock);
    }

    // mining.configure, mining.subscribe, mining.authorize
    DUAL_TX(pc, STRATUM_V1_configure_version_rolling(transport, dual_next_uid(gs, slot), &pc->version_mask));
    DUAL_TX(pc, STRATUM_V1_subscribe(transport, dual_next_uid(gs, slot), gs->DEVICE_CONFIG.family.asic.name));
    const int authorize_message_id = dual_next_uid(gs, slot);
    DUAL_TX(pc, STRATUM_V1_authorize(transport, authorize_message_id, user, pass));

    while (1) {
        char *line = STRATUM_V1_receive_jsonrpc_line_slot(slot, transport);
        if (!line) {
            ESP_LOGE(TAG, "[pool %c] Failed to receive JSON-RPC line, reconnecting...", pool_name);
            end_reason = "Connection lost";
            break;
        }

        if (!gs->ASIC_initalized && !gs->SYSTEM_MODULE.pools_unavailable) {
            free(line);
            ESP_LOGI(TAG, "[pool %c] Mining paused, disconnecting from pool", pool_name);
            end_reason = "Mining paused";
            break;
        }

        int64_t receive_time_us = esp_timer_get_time();
        bool leave = false;

        if (!STRATUM_V1_parse(msg, line)) {
            ESP_LOGE(TAG, "[pool %c] Failed to parse Stratum message, ignoring", pool_name);
            STRATUM_V1_reset_message(msg);
            free(line);
            continue;
        }
        free(line);

        switch (msg->method) {
            case METHOD_UNKNOWN:
                break;

            case MINING_NOTIFY:
            {
                mining_notify *notify = msg->mining_notification;
                if (!notify) {
                    break;
                }
                bool is_duplicate = false;
                if (notify->job_id) {
                    if (notify->clean_jobs) {
                        clear_active_job_ids(active_job_ids, active_job_ids_count);
                    }
                    is_duplicate = !add_active_job_id(active_job_ids, active_job_ids_count, notify->job_id);
                }

                if (is_duplicate) {
                    ESP_LOGW(TAG, "[pool %c] Ignoring duplicate notify for job %s", pool_name, notify->job_id);
                    break;
                }

                pthread_mutex_lock(&gs->pool_lock);
                gs->SYSTEM_MODULE.work_received++;
                pthread_mutex_unlock(&gs->pool_lock);
                SYSTEM_notify_new_ntime(gs, notify->ntime);

                // Decode first: once queued, create_jobs_task may consume and free the notification
                dual_decode_notification(gs, slot, notify);

                // clean_jobs only affects the jobs of THIS pool
                if (notify->clean_jobs) {
                    SYSTEM_pool_clean_jobs(gs, slot);
                }
                if (pc->queue.count == QUEUE_SIZE) {
                    mining_notify *oldest = (mining_notify *) queue_dequeue(&pc->queue);
                    STRATUM_V1_free_mining_notify(oldest);
                }
                queue_enqueue(&pc->queue, notify);
                msg->mining_notification = NULL;

                pthread_mutex_lock(&gs->pool_lock);
                pc->has_work = true;
                pthread_mutex_unlock(&gs->pool_lock);
                if (gs->create_jobs_task_handle) {
                    xTaskNotifyGive(gs->create_jobs_task_handle);
                }
            }
            break;

            case MINING_SET_DIFFICULTY:
                ESP_LOGI(TAG, "[pool %c] Set pool difficulty: %.2f", pool_name, msg->new_difficulty);
                pthread_mutex_lock(&gs->pool_lock);
                pc->pool_difficulty = msg->new_difficulty;
                pc->new_difficulty_msg = true;
                if (slot == 0) {
                    gs->pool_difficulty = msg->new_difficulty;
                }
                pthread_mutex_unlock(&gs->pool_lock);
                break;

            case MINING_SET_VERSION_MASK:
            case STRATUM_RESULT_CONFIGURE:
                if (msg->method == STRATUM_RESULT_CONFIGURE && !msg->response_success) {
                    ESP_LOGE(TAG, "[pool %c] Configure result rejected: %s", pool_name, msg->error_str ? msg->error_str : "unknown");
                    break;
                }
                ESP_LOGI(TAG, "[pool %c] Version mask: %08lx", pool_name, msg->version_mask);
                pthread_mutex_lock(&gs->pool_lock);
                pc->version_mask = msg->version_mask;
                pc->version_rolling_ok = (msg->version_mask != 0);
                pthread_mutex_unlock(&gs->pool_lock);
                break;

            case MINING_SET_EXTRANONCE:
            case STRATUM_RESULT_SUBSCRIBE:
                if (msg->extranonce_2_len > MAX_EXTRANONCE_2_LEN) {
                    ESP_LOGW(TAG, "[pool %c] Extranonce_2_len %d exceeds maximum %d, clamping", pool_name,
                             msg->extranonce_2_len, MAX_EXTRANONCE_2_LEN);
                    msg->extranonce_2_len = MAX_EXTRANONCE_2_LEN;
                }
                ESP_LOGI(TAG, "[pool %c] Set extranonce: %s, extranonce_2_len: %d", pool_name,
                         msg->extranonce_str ? msg->extranonce_str : "(none)", msg->extranonce_2_len);
                pthread_mutex_lock(&gs->pool_lock);
                free(pc->extranonce_str);
                pc->extranonce_str = msg->extranonce_str;
                msg->extranonce_str = NULL;
                pc->extranonce_2_len = msg->extranonce_2_len;
                pc->reset_extranonce2 = true;
                pthread_mutex_unlock(&gs->pool_lock);
                break;

            case MINING_PING:
                DUAL_TX(pc, STRATUM_V1_pong(transport, msg->message_id));
                break;

            case CLIENT_RECONNECT:
                ESP_LOGE(TAG, "[pool %c] Pool requested client reconnect...", pool_name);
                end_reason = "Pool requested reconnect";
                leave = true;
                break;

            case CLIENT_SHOW_MESSAGE:
                break;

            case CLIENT_GET_VERSION:
                DUAL_TX(pc, STRATUM_V1_send_version(transport, msg->message_id));
                break;

            case STRATUM_RESULT:
            {
                float response_time_ms = STRATUM_V1_get_response_time_ms_slot(slot, msg->message_id, receive_time_us);
                if (response_time_ms >= 0) {
                    // answer to one of our shares
                    if (msg->response_success) {
                        ESP_LOGI(TAG, "[pool %c] share accepted (%.1f ms)", pool_name, response_time_ms);
                        SYSTEM_pool_share_resolved(gs, slot, true, response_time_ms, NULL);
                    } else {
                        ESP_LOGW(TAG, "[pool %c] share rejected: %s", pool_name, msg->error_str ? msg->error_str : "unknown");
                        SYSTEM_pool_share_resolved(gs, slot, false, response_time_ms, msg->error_str);
                    }
                } else if (msg->response_success) {
                    ESP_LOGI(TAG, "[pool %c] setup message accepted", pool_name);
                    if (msg->message_id == authorize_message_id) {
                        authorized = true;
                        SYSTEM_pool_connected(gs, slot);
                        if (suggested_difficulty > 0) {
                            DUAL_TX(pc, STRATUM_V1_suggest_difficulty(transport, dual_next_uid(gs, slot), suggested_difficulty));
                        }
                        if (extranonce_subscribe) {
                            DUAL_TX(pc, STRATUM_V1_extranonce_subscribe(transport, dual_next_uid(gs, slot)));
                        }
                    }
                } else {
                    ESP_LOGE(TAG, "[pool %c] setup message rejected: %s", pool_name, msg->error_str ? msg->error_str : "unknown");
                    if (msg->message_id == authorize_message_id) {
                        // wrong user: no point in staying connected, report it and retry later
                        end_reason = "Authorize rejected";
                        leave = true;
                    }
                }
            }
            break;
        }

        STRATUM_V1_reset_message(msg);
        if (leave) {
            break;
        }
    }

    STRATUM_V1_reset_message(msg);
    dual_close_transport(gs, slot);
    transport = NULL;
    if (authorized) {
        SYSTEM_pool_disconnected(gs, slot, end_reason);
    } else {
        SYSTEM_pool_attempt_failed(gs, slot, end_reason);
    }

out:
    if (transport != NULL) {
        // connect failed before the transport was handed to the pool slot
        esp_transport_close(transport);
        esp_transport_destroy(transport);
    }
    free(url);
    free(user);
    free(pass);
    free(cert);
    return authorized;
}

static void stratum_v1_dual_slot_task(void *pvParameters)
{
    dual_slot_arg_t *arg = (dual_slot_arg_t *)pvParameters;
    GlobalState *gs = arg->gs;
    const int slot = arg->slot;

    StratumApiV1Message msg = {0};
    char *active_job_ids[MAX_ACTIVE_JOB_IDS] = {0};
    int active_job_ids_count = 0;

    STRATUM_V1_initialize_buffer_slot(slot);
    ESP_LOGI(TAG, "[pool %c] Dual pool connection task started (pool #%u)", 'A' + slot, gs->pool[slot].pool_index);

    while (1) {
        if (!wifi_is_connected()) {
            ESP_LOGI(TAG, "[pool %c] WiFi disconnected, waiting...", 'A' + slot);
            vTaskDelay(10000 / portTICK_PERIOD_MS);
            continue;
        }

        // While both pools are down the ASIC is powered off; keep probing anyway, a
        // reconnect is what brings the power back (pools_unavailable is cleared on connect).
        if (!gs->ASIC_initalized && !gs->SYSTEM_MODULE.pools_unavailable) {
            vTaskDelay(1000 / portTICK_PERIOD_MS);
            continue;
        }

        bool authorized = dual_serve_pool(gs, slot, &msg, active_job_ids, &active_job_ids_count);
        vTaskDelay((authorized ? DUAL_RECONNECT_DELAY_MS : DUAL_RETRY_DELAY_MS) / portTICK_PERIOD_MS);
    }
}

void stratum_v1_dual_start(GlobalState *gs)
{
    for (int slot = 0; slot < MAX_POOL_SLOTS; slot++) {
        s_dual_args[slot].gs = gs;
        s_dual_args[slot].slot = slot;
        char name[16];
        snprintf(name, sizeof(name), "stratum v1 %c", 'A' + slot);
        if (xTaskCreateWithCaps(stratum_v1_dual_slot_task, name, 8192, &s_dual_args[slot], 5, NULL, MALLOC_CAP_SPIRAM) != pdPASS) {
            ESP_LOGE(TAG, "Failed to create dual pool task for pool %c", 'A' + slot);
        }
    }
}

bool stratum_v1_dual_submit_share(GlobalState *gs, const struct bm_job *job,
                                  uint32_t nonce, uint32_t version_bits, uint64_t asic_result_time_us)
{
    const int slot = job->pool_id;
    if (slot < 0 || slot >= MAX_POOL_SLOTS) {
        return false;
    }
    PoolConn *pc = &gs->pool[slot];
    const PoolConfig *pool = &gs->SYSTEM_MODULE.pools[pc->pool_index];

    pthread_mutex_lock(&pc->tx_lock);
    if (pc->transport == NULL || !pc->connected) {
        pthread_mutex_unlock(&pc->tx_lock);
        ESP_LOGW(TAG, "[pool %c] No connection, dropping share (job %s)", 'A' + slot, job->jobid);
        return false;
    }

    taskENTER_CRITICAL(&gs->stratum_mux);
    int uid = pc->send_uid++;
    taskEXIT_CRITICAL(&gs->stratum_mux);

    uint64_t sent_time_us = 0;
    int ret = STRATUM_V1_submit_share_slot(slot, pc->transport, uid, pool->user ? pool->user : "",
                                           job->jobid, job->extranonce2, job->ntime, nonce,
                                           version_bits, &sent_time_us);
    pthread_mutex_unlock(&pc->tx_lock);

    if (ret < 0) {
        // the slot task notices the broken connection on its next read and reconnects
        ESP_LOGW(TAG, "[pool %c] Unable to write share to socket (ret: %d, errno %d: %s)", 'A' + slot, ret, errno, strerror(errno));
        return false;
    }

    SYSTEM_pool_note_share_submitted(gs, slot);
    float process_time = (sent_time_us - asic_result_time_us) / 1000.0f;
    gs->SYSTEM_MODULE.process_time = process_time;
    ESP_LOGI(TAG, "[pool %c] Processing time: %0.1f ms", 'A' + slot, process_time);
    return true;
}
